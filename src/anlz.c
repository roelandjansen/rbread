/*
 * anlz.c — Pioneer rekordbox ANLZ analysis file parser (.DAT / .EXT)
 *
 * Provides beat grids, cue points, and waveform data from per-track
 * analysis files stored in PIONEER/USBANLZ/ on the USB media.
 */

#include "anlz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <wchar.h>
#include <locale.h>
#include <iconv.h>

//
// Internal helpers
//

static uint16_t u16le(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t u32le(const uint8_t *p)
{
	return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

/*
 * Decode a UTF-16LE string of [len_bytes] bytes into a newly
 * allocated UTF-8 string. Caller must free(). Returns NULL on error.
 */
static char *decode_utf16le(const uint8_t *src, uint16_t len_bytes)
{
	size_t  outlen = (size_t)len_bytes * 3 + 1;
	char   *out    = malloc(outlen);
	char   *outp   = out;
	size_t  inlen  = len_bytes;

	if (!out)
		return NULL;

	iconv_t cd = iconv_open("UTF-8", "UTF-16LE");

	if (cd == (iconv_t)-1) {
		free(out);
		return NULL;
	}

	iconv(cd, (char **)&src, &inlen, &outp, &outlen);
	iconv_close(cd);
	*outp = '\0';
	return out;
}

//
// Section walker
//

typedef int (*section_cb_t)(const uint8_t *hdr, const uint8_t *body,
                             uint32_t body_len, void *userdata);

static void walk_sections(const uint8_t *data, size_t data_len,
                           section_cb_t cb, void *userdata)
{
	const anlz_file_header_t *fhdr = (const anlz_file_header_t *)data;
	size_t pos = fhdr->len_header;

	while (pos + sizeof(anlz_section_header_t) <= data_len) {
		const anlz_section_header_t *shdr =
			(const anlz_section_header_t *)(data + pos);
		uint32_t len_tag    = u32le((const uint8_t *)&shdr->len_tag);
		uint32_t len_header = u32le((const uint8_t *)&shdr->len_header);

		if (len_tag < len_header || pos + len_tag > data_len)
			break;

		const uint8_t *body     = data + pos + len_header;
		uint32_t       body_len = len_tag - len_header;

		if (cb((const uint8_t *)shdr, body, body_len, userdata))
			break;

		pos += len_tag;
	}
}

//
// Section callbacks
//

typedef struct {
	anlz_file_t *anlz;
} parse_ctx_t;

static int cb_section(const uint8_t *hdr, const uint8_t *body,
                       uint32_t body_len, void *userdata)
{
	anlz_file_t *anlz = ((parse_ctx_t *)userdata)->anlz;
	const char  *tag  = (const char *)hdr;  /* first 4 bytes */

	/* Beat grid */
	if (memcmp(tag, ANLZ_TAG_BEAT_GRID, 4) == 0 && body_len >= 16) {
		const anlz_beat_grid_body_t *bg = (const anlz_beat_grid_body_t *)body;
		uint32_t num = u32le((const uint8_t *)&bg->num_beats);
		size_t   avail = (body_len - sizeof(anlz_beat_grid_body_t))
		                 / sizeof(anlz_beat_t);

		if (num > avail)
			num = (uint32_t)avail;

		anlz->beats     = malloc(num * sizeof(anlz_beat_t));
		anlz->num_beats = 0;

		if (!anlz->beats)
			return 0;

		const anlz_beat_t *src =
			(const anlz_beat_t *)(body + sizeof(anlz_beat_grid_body_t));

		for (uint32_t i = 0; i < num; i++) {
			anlz->beats[i].beat_within_bar = u16le((const uint8_t *)&src[i].beat_within_bar);
			anlz->beats[i].tempo_bpm100    = u16le((const uint8_t *)&src[i].tempo_bpm100);
			anlz->beats[i].time_ms         = u32le((const uint8_t *)&src[i].time_ms);
			anlz->num_beats++;
		}

		return 0;
	}

	/* Track file path */
	if (memcmp(tag, ANLZ_TAG_PATH, 4) == 0 && body_len > 4) {
		/* body: 4-byte unknown, then UTF-16LE path */
		uint16_t len_bytes = (uint16_t)((body_len - 4) & ~1u);
		free(anlz->track_path);
		anlz->track_path = decode_utf16le(body + 4, len_bytes);
		return 0;
	}

	/* Cue list v1 */
	if (memcmp(tag, ANLZ_TAG_CUE_LIST, 4) == 0 && body_len >= 4) {
		uint32_t num_cues = u32le(body);
		size_t   off      = 4;

		for (uint32_t i = 0; i < num_cues && off + 4 <= body_len; i++) {
			const anlz_cue_entry_t *ce =
				(const anlz_cue_entry_t *)(body + off);

			if (memcmp(ce->tag, "PCPT", 4) != 0)
				break;

			uint32_t entry_len = u32le((const uint8_t *)&ce->len_entry);

			anlz->cues = realloc(anlz->cues,
			                     (anlz->num_cues + 1) * sizeof(anlz_cue_t));

			if (!anlz->cues)
				break;

			anlz_cue_t *c = &anlz->cues[anlz->num_cues++];
			memset(c, 0, sizeof *c);
			c->hot_cue      = ce->hot_cue;
			c->type         = ce->type;
			c->time_ms      = u32le((const uint8_t *)&ce->time_ms);
			c->loop_time_ms = u32le((const uint8_t *)&ce->loop_time_ms);
			c->comment      = NULL;

			off += entry_len;
		}

		return 0;
	}

	/* Cue list v2 (extended, Nexus 2+) */
	if (memcmp(tag, ANLZ_TAG_CUE_LIST_EXT, 4) == 0 && body_len >= 4) {
		uint32_t num_cues = u32le(body);
		size_t   off      = 4;

		for (uint32_t i = 0; i < num_cues && off + 4 <= body_len; i++) {
			const anlz_cue_entry_ext_t *ce =
				(const anlz_cue_entry_ext_t *)(body + off);

			if (memcmp(ce->tag, "PCP2", 4) != 0)
				break;

			uint32_t entry_len = u32le((const uint8_t *)&ce->len_entry);

			anlz->cues = realloc(anlz->cues,
			                     (anlz->num_cues + 1) * sizeof(anlz_cue_t));

			if (!anlz->cues)
				break;

			anlz_cue_t *c = &anlz->cues[anlz->num_cues++];
			memset(c, 0, sizeof *c);
			c->hot_cue      = ce->hot_cue;
			c->type         = ce->type;
			c->time_ms      = u32le((const uint8_t *)&ce->time_ms);
			c->loop_time_ms = u32le((const uint8_t *)&ce->loop_time_ms);
			c->color_r      = ce->color_r;
			c->color_g      = ce->color_g;
			c->color_b      = ce->color_b;

			uint16_t len_comment = u16le((const uint8_t *)&ce->len_comment);

			if (len_comment > 0 && off + sizeof(*ce) + len_comment <= body_len) {
				c->comment = decode_utf16le(
					(const uint8_t *)ce + sizeof(*ce),
					len_comment);
			}

			off += entry_len;
		}

		return 0;
	}

	/* Monochrome waveform preview (legacy players, 400 bytes) */
	if (memcmp(tag, ANLZ_TAG_WAVEFORM_SMALL, 4) == 0
	    && body_len >= ANLZ_WAVEFORM_PREVIEW_COLS + 4) {
		anlz->waveform_preview = malloc(sizeof(anlz_waveform_preview_t));

		if (anlz->waveform_preview)
			memcpy(anlz->waveform_preview->cols, body + 4,
			       ANLZ_WAVEFORM_PREVIEW_COLS);

		return 0;
	}

	return 0;
}

//
// Public API implementation
//

anlz_file_t *anlz_open(const char *path)
{
	FILE *f = fopen(path, "rb");

	if (!f) {
		fwprintf(stderr, L"anlz_open: cannot open '%s': %s\n",
		         path, strerror(errno));
		return NULL;
	}

	fseek(f, 0, SEEK_END);
	long flen = ftell(f);
	rewind(f);

	if (flen < (long)sizeof(anlz_file_header_t)) {
		fwprintf(stderr, L"anlz_open: file too small\n");
		fclose(f);
		return NULL;
	}

	anlz_file_t *anlz = calloc(1, sizeof *anlz);

	if (!anlz) {
		fclose(f);
		return NULL;
	}

	anlz->data     = malloc(flen);
	anlz->data_len = flen;

	if (!anlz->data) {
		free(anlz);
		fclose(f);
		return NULL;
	}

	if ((long)fread(anlz->data, 1, flen, f) != flen) {
		fwprintf(stderr, L"anlz_open: short read\n");
		free(anlz->data);
		free(anlz);
		fclose(f);
		return NULL;
	}

	fclose(f);

	if (memcmp(anlz->data, ANLZ_FILE_MAGIC, 4) != 0) {
		fwprintf(stderr, L"anlz_open: bad magic in '%s'\n", path);
		free(anlz->data);
		free(anlz);
		return NULL;
	}

	parse_ctx_t ctx = { anlz };
	walk_sections(anlz->data, anlz->data_len, cb_section, &ctx);

	return anlz;
}

void anlz_free(anlz_file_t *anlz)
{
	if (!anlz)
		return;

	for (uint32_t i = 0; i < anlz->num_cues; i++)
		free(anlz->cues[i].comment);

	free(anlz->beats);
	free(anlz->cues);
	free(anlz->track_path);
	free(anlz->waveform_preview);
	free(anlz->data);
	free(anlz);
}

const anlz_beat_t *anlz_beat_at(const anlz_file_t *anlz, uint32_t time_ms)
{
	if (!anlz || anlz->num_beats == 0)
		return NULL;

	/* Binary search for closest beat */
	uint32_t lo = 0;
	uint32_t hi = anlz->num_beats - 1;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;

		if (anlz->beats[mid].time_ms < time_ms)
			lo = mid + 1;
		else
			hi = mid;
	}

	return &anlz->beats[lo];
}

float anlz_bpm_at(const anlz_file_t *anlz, uint32_t time_ms)
{
	const anlz_beat_t *b = anlz_beat_at(anlz, time_ms);

	if (!b)
		return 0.0f;

	return (float)b->tempo_bpm100 / 100.0f;
}
