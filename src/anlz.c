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
#include <strings.h>
#include <errno.h>
#include <wchar.h>
#include <locale.h>
#include <iconv.h>
#include <unistd.h>

//
// Internal helpers
//

static uint16_t u16be(const uint8_t *p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t u32be(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/*
 * Decode a UTF-16 string of [len_bytes] bytes in the given iconv source
 * encoding ("UTF-16LE" or "UTF-16BE") into a newly allocated UTF-8
 * string. Caller must free(). Returns NULL on error.
 */
static char *decode_utf16(const uint8_t *src, uint16_t len_bytes,
                          const char *from_enc)
{
	size_t  outlen = (size_t)len_bytes * 3 + 1;
	char   *out    = malloc(outlen);
	char   *outp   = out;
	size_t  inlen  = len_bytes;

	if (!out)
		return NULL;

	iconv_t cd = iconv_open("UTF-8", from_enc);

	if (cd == (iconv_t)-1) {
		free(out);
		return NULL;
	}

	iconv(cd, (char **)&src, &inlen, &outp, &outlen);
	iconv_close(cd);
	*outp = '\0';
	return out;
}

static char *decode_utf16be(const uint8_t *src, uint16_t len_bytes)
{
	return decode_utf16(src, len_bytes, "UTF-16BE");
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
	size_t pos = u32be((const uint8_t *)&fhdr->len_header);

	while (pos + sizeof(anlz_section_header_t) <= data_len) {
		const anlz_section_header_t *shdr =
			(const anlz_section_header_t *)(data + pos);
		uint32_t len_tag    = u32be((const uint8_t *)&shdr->len_tag);
		uint32_t len_header = u32be((const uint8_t *)&shdr->len_header);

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
	if (memcmp(tag, ANLZ_TAG_BEAT_GRID, 4) == 0 && body_len >= 8) {
		uint32_t num = (uint32_t)(body_len / sizeof(anlz_beat_t));

		anlz->beats     = malloc(num * sizeof(anlz_beat_t));
		anlz->num_beats = 0;

		if (!anlz->beats)
			return 0;

		const anlz_beat_t *src = (const anlz_beat_t *)body;

		for (uint32_t i = 0; i < num; i++) {
			anlz->beats[i].beat_within_bar = u16be((const uint8_t *)&src[i].beat_within_bar);
			anlz->beats[i].tempo_bpm100    = u16be((const uint8_t *)&src[i].tempo_bpm100);
			anlz->beats[i].time_ms         = u32be((const uint8_t *)&src[i].time_ms);
			anlz->num_beats++;
		}

		return 0;
	}

	/* Track file path: len_path lives inside the section header (already
	 * skipped via len_header), so body itself is the UTF-16BE path text. */
	if (memcmp(tag, ANLZ_TAG_PATH, 4) == 0 && body_len > 0) {
		uint16_t len_bytes = (uint16_t)(body_len & ~1u);
		free(anlz->track_path);
		anlz->track_path = decode_utf16be(body, len_bytes);
		return 0;
	}

	/* Cue list v1 */
	if (memcmp(tag, ANLZ_TAG_CUE_LIST, 4) == 0 && body_len >= 4) {
		size_t off = 0;

		while (off + sizeof(anlz_cue_entry_t) <= body_len) {
			const anlz_cue_entry_t *ce =
				(const anlz_cue_entry_t *)(body + off);

			if (memcmp(ce->tag, "PCPT", 4) != 0)
				break;

			uint32_t entry_len = u32be((const uint8_t *)&ce->len_entry);

			if (entry_len < sizeof(anlz_cue_entry_t) || off + entry_len > body_len)
				break;

			anlz->cues = realloc(anlz->cues,
			                     (anlz->num_cues + 1) * sizeof(anlz_cue_t));

			if (!anlz->cues)
				break;

			uint32_t hot_cue = u32be((const uint8_t *)&ce->hot_cue);
			uint8_t  is_loop = (ce->type == 2) ? 1 : 0;

			anlz_cue_t *c = &anlz->cues[anlz->num_cues++];
			memset(c, 0, sizeof *c);
			c->hot_cue      = (uint8_t)hot_cue;
			c->type         = hot_cue ? ANLZ_CUE_HOT : ANLZ_CUE_MEMORY;
			c->is_loop      = is_loop;
			c->time_ms      = u32be((const uint8_t *)&ce->time_ms);
			c->loop_time_ms = is_loop ? u32be((const uint8_t *)&ce->loop_time_ms) : 0;
			c->comment      = NULL;

			off += entry_len;
		}

		return 0;
	}

	/* Cue list v2 (extended, Nexus 2+) */
	if (memcmp(tag, ANLZ_TAG_CUE_LIST_EXT, 4) == 0 && body_len >= 4) {
		size_t off = 0;

		/* fixed part up to and including len_comment, before the
		 * variable-length comment text and trailing color bytes */
		const size_t FIXED_LEN = offsetof(anlz_cue_entry_ext_t, len_comment)
		                        + sizeof(((anlz_cue_entry_ext_t *)0)->len_comment);

		while (off + FIXED_LEN <= body_len) {
			const anlz_cue_entry_ext_t *ce =
				(const anlz_cue_entry_ext_t *)(body + off);

			if (memcmp(ce->tag, "PCP2", 4) != 0)
				break;

			uint32_t entry_len = u32be((const uint8_t *)&ce->len_entry);

			if (entry_len < FIXED_LEN || off + entry_len > body_len)
				break;

			anlz->cues = realloc(anlz->cues,
			                     (anlz->num_cues + 1) * sizeof(anlz_cue_t));

			if (!anlz->cues)
				break;

			uint32_t hot_cue     = u32be((const uint8_t *)&ce->hot_cue);
			uint8_t  is_loop     = (ce->type == 2) ? 1 : 0;
			uint32_t len_comment = u32be((const uint8_t *)&ce->len_comment);

			anlz_cue_t *c = &anlz->cues[anlz->num_cues++];
			memset(c, 0, sizeof *c);
			c->hot_cue      = (uint8_t)hot_cue;
			c->type         = hot_cue ? ANLZ_CUE_HOT : ANLZ_CUE_MEMORY;
			c->is_loop      = is_loop;
			c->time_ms      = u32be((const uint8_t *)&ce->time_ms);
			c->loop_time_ms = is_loop ? u32be((const uint8_t *)&ce->loop_time_ms) : 0;
			c->color_id     = ce->color_id;

			/* comment text starts right after the fixed header;
			 * the four color bytes (code, r, g, b) follow it */
			size_t comment_off = off + FIXED_LEN;

			if (len_comment > 0 &&
			    comment_off + len_comment <= body_len) {
				c->comment = decode_utf16be(body + comment_off,
				                            (uint16_t)len_comment);
			}

			size_t color_off = comment_off + len_comment;

			if (color_off + 4 <= body_len && color_off + 4 <= off + entry_len) {
				const uint8_t *col = body + color_off;
				/* col[0] = color_code (palette index), unused here */
				c->color_r = col[1];
				c->color_g = col[2];
				c->color_b = col[3];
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

//
// Writing — cue list section builders
//

static void put_u16be(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void put_u32be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/*
 * Encode a UTF-8 comment as UTF-16BE with a trailing NUL. *out receives a
 * malloc'd buffer and *out_len its byte length (including the NUL); for
 * an empty/NULL comment *out is NULL and *out_len is 0. Returns 0 on
 * success, -1 on error.
 */
static int encode_utf16be(const char *utf8, uint8_t **out, uint32_t *out_len)
{
	*out     = NULL;
	*out_len = 0;

	if (!utf8 || !utf8[0])
		return 0;

	size_t  inlen  = strlen(utf8);
	size_t  cap    = inlen * 4 + 2;   /* generous upper bound + NUL */
	char   *buf    = malloc(cap);

	if (!buf)
		return -1;

	iconv_t cd = iconv_open("UTF-16BE", "UTF-8");

	if (cd == (iconv_t)-1) {
		free(buf);
		return -1;
	}

	char   *inp     = (char *)utf8;
	char   *outp    = buf;
	size_t  outleft = cap;

	if (iconv(cd, &inp, &inlen, &outp, &outleft) == (size_t)-1 || outleft < 2) {
		iconv_close(cd);
		free(buf);
		return -1;
	}

	iconv_close(cd);

	outp[0] = 0;
	outp[1] = 0;
	outp += 2;

	*out     = (uint8_t *)buf;
	*out_len = (uint32_t)(outp - buf);
	return 0;
}

/*
 * Build a fresh PCOB (v1 cue list) section holding NUM entries, all of
 * the same SECTION_TYPE (0 = memory points, 1 = hot cues). Returns a
 * malloc'd buffer via return value and its length via *out_len, or NULL
 * on allocation failure.
 */
static uint8_t *build_pcob_section(const anlz_cue_t *cues, uint32_t num,
                                   uint8_t section_type, uint32_t *out_len)
{
	uint32_t body_len = num * (uint32_t)sizeof(anlz_cue_entry_t);
	uint32_t total    = ANLZ_CUE_LIST_HDR_LEN + body_len;
	uint8_t *buf       = calloc(1, total);

	if (!buf)
		return NULL;

	memcpy(buf, "PCOB", 4);
	put_u32be(buf + 0x04, ANLZ_CUE_LIST_HDR_LEN);
	put_u32be(buf + 0x08, total);
	put_u32be(buf + 0x0c, section_type);
	put_u16be(buf + 0x12, (uint16_t)num);
	/* buf+0x10..0x11 (unk) and buf+0x14..0x17 (memory_count) left at 0 */

	uint8_t *p = buf + ANLZ_CUE_LIST_HDR_LEN;

	for (uint32_t i = 0; i < num; i++) {
		const anlz_cue_t *c = &cues[i];

		memcpy(p, "PCPT", 4);
		put_u32be(p + 0x04, 0x1c);
		put_u32be(p + 0x08, 0x38);
		put_u32be(p + 0x0c, c->hot_cue);
		put_u32be(p + 0x10, 0);                  /* status: not an active loop */
		put_u32be(p + 0x14, 0x00100000);         /* unknown, observed constant */
		put_u16be(p + 0x18, i == 0 ? 0xffff : (uint16_t)(i - 1));
		put_u16be(p + 0x1a, i == num - 1 ? 0xffff : (uint16_t)(i + 1));
		p[0x1c] = c->is_loop ? 2 : 1;
		p[0x1d] = 0x00;
		p[0x1e] = 0x03;
		p[0x1f] = 0xe8;                          /* unknown, observed constant */
		put_u32be(p + 0x20, c->time_ms);
		put_u32be(p + 0x24, c->is_loop ? c->loop_time_ms : 0);
		/* p+0x28..0x37 (unknown) left at 0 */

		p += 0x38;
	}

	*out_len = total;
	return buf;
}

/*
 * Build a fresh PCO2 (v2/extended cue list) section holding NUM entries,
 * all of the same SECTION_TYPE (0 = memory points, 1 = hot cues).
 * Returns a malloc'd buffer via return value and its length via
 * *out_len, or NULL on error.
 */
static uint8_t *build_pco2_section(const anlz_cue_t *cues, uint32_t num,
                                   uint8_t section_type, uint32_t *out_len)
{
	const uint32_t FIXED_LEN = 0x2c;  /* header through len_comment */

	uint8_t  **comments     = calloc(num ? num : 1, sizeof(uint8_t *));
	uint32_t  *comment_lens = calloc(num ? num : 1, sizeof(uint32_t));
	uint32_t  *entry_lens   = calloc(num ? num : 1, sizeof(uint32_t));
	uint32_t   body_len     = 0;

	if (!comments || !comment_lens || !entry_lens) {
		free(comments);
		free(comment_lens);
		free(entry_lens);
		return NULL;
	}

	for (uint32_t i = 0; i < num; i++) {
		if (encode_utf16be(cues[i].comment, &comments[i], &comment_lens[i]) != 0) {
			for (uint32_t j = 0; j < i; j++)
				free(comments[j]);
			free(comments);
			free(comment_lens);
			free(entry_lens);
			return NULL;
		}
		entry_lens[i] = FIXED_LEN + comment_lens[i] + 4;   /* +4 color bytes */
		body_len     += entry_lens[i];
	}

	uint32_t total = ANLZ_CUE_LIST_EXT_HDR_LEN + body_len;
	uint8_t *buf   = calloc(1, total);

	if (!buf) {
		for (uint32_t j = 0; j < num; j++)
			free(comments[j]);
		free(comments);
		free(comment_lens);
		free(entry_lens);
		return NULL;
	}

	memcpy(buf, "PCO2", 4);
	put_u32be(buf + 0x04, ANLZ_CUE_LIST_EXT_HDR_LEN);
	put_u32be(buf + 0x08, total);
	put_u32be(buf + 0x0c, section_type);
	put_u16be(buf + 0x10, (uint16_t)num);
	/* buf+0x12..0x13 (unk) left at 0 */

	uint8_t *p = buf + ANLZ_CUE_LIST_EXT_HDR_LEN;

	for (uint32_t i = 0; i < num; i++) {
		const anlz_cue_t *c = &cues[i];

		memcpy(p, "PCP2", 4);
		put_u32be(p + 0x04, 0x10);
		put_u32be(p + 0x08, entry_lens[i]);
		put_u32be(p + 0x0c, c->hot_cue);
		p[0x10] = c->is_loop ? 2 : 1;
		p[0x11] = 0x00;
		p[0x12] = 0x03;
		p[0x13] = 0xe8;                          /* unknown, observed constant */
		put_u32be(p + 0x14, c->time_ms);
		put_u32be(p + 0x18, c->is_loop ? c->loop_time_ms : 0);
		p[0x1c] = c->color_id;
		p[0x1d] = 0x01;                          /* unknown, observed constant */
		/* p+0x1e..0x23 (unknown) left at 0 */
		put_u16be(p + 0x24, 0);                  /* loop_numerator: not quantized */
		put_u16be(p + 0x26, 0);                  /* loop_denominator */
		put_u32be(p + 0x28, comment_lens[i]);

		uint8_t *q = p + FIXED_LEN;

		if (comment_lens[i] > 0) {
			memcpy(q, comments[i], comment_lens[i]);
			q += comment_lens[i];
		}

		q[0] = 0;                                /* color_code (palette index) */
		q[1] = c->color_r;
		q[2] = c->color_g;
		q[3] = c->color_b;

		p += entry_lens[i];
	}

	for (uint32_t j = 0; j < num; j++)
		free(comments[j]);
	free(comments);
	free(comment_lens);
	free(entry_lens);

	*out_len = total;
	return buf;
}

//
// Writing — file splice and self-verification
//

typedef struct {
	size_t start;
	size_t end;      /* exclusive */
} byte_range_t;

typedef struct {
	const uint8_t *data;
	byte_range_t   pcob[2];
	int            num_pcob;
	byte_range_t   pco2[2];
	int            num_pco2;
} scan_ctx_t;

static int cb_scan_cues(const uint8_t *hdr, const uint8_t *body,
                        uint32_t body_len, void *userdata)
{
	(void)body;
	(void)body_len;

	scan_ctx_t *ctx     = (scan_ctx_t *)userdata;
	uint32_t    len_tag = u32be(hdr + 8);
	size_t      start   = (size_t)(hdr - ctx->data);
	byte_range_t range   = { start, start + len_tag };

	if (memcmp(hdr, ANLZ_TAG_CUE_LIST, 4) == 0 && ctx->num_pcob < 2)
		ctx->pcob[ctx->num_pcob++] = range;

	if (memcmp(hdr, ANLZ_TAG_CUE_LIST_EXT, 4) == 0 && ctx->num_pco2 < 2)
		ctx->pco2[ctx->num_pco2++] = range;

	return 0;
}

/*
 * Compare the cues found by re-parsing a freshly built buffer against the
 * cues that were meant to be written, as a multiset (build order groups
 * memory cues before hot cues, so position alone can't be compared).
 * Returns 1 if every expected cue has a matching parsed cue, 0 otherwise.
 */
static int cues_round_trip_ok(const anlz_cue_t *expected, uint32_t num_expected,
                              const anlz_cue_t *got, uint32_t num_got,
                              int use_ext)
{
	if (num_expected != num_got)
		return 0;

	uint8_t *used = calloc(num_got ? num_got : 1, 1);
	if (!used)
		return 0;

	int ok = 1;

	for (uint32_t i = 0; i < num_expected && ok; i++) {
		const anlz_cue_t *e = &expected[i];
		int found = 0;

		for (uint32_t j = 0; j < num_got; j++) {
			if (used[j])
				continue;

			const anlz_cue_t *g = &got[j];

			if (g->hot_cue != e->hot_cue || g->time_ms != e->time_ms ||
			    g->is_loop != e->is_loop)
				continue;

			if (e->is_loop && g->loop_time_ms != e->loop_time_ms)
				continue;

			/*
			 * The legacy v1 (PCOB) entry format has no fields for
			 * color or comment text at all, so those are only
			 * expected to survive a round trip through v2 (PCO2).
			 */
			if (use_ext) {
				if (g->color_id != e->color_id || g->color_r != e->color_r ||
				    g->color_g != e->color_g || g->color_b != e->color_b)
					continue;

				const char *ec = e->comment ? e->comment : "";
				const char *gc = g->comment ? g->comment : "";

				if (strcmp(ec, gc) != 0)
					continue;
			}

			used[j] = 1;
			found   = 1;
			break;
		}

		if (!found)
			ok = 0;
	}

	free(used);
	return ok;
}

int anlz_write_cues(const char *path, const anlz_cue_t *cues, uint32_t num_cues)
{
	//
	// 1. Read the whole file into memory.
	//

	FILE *f = fopen(path, "rb");

	if (!f) {
		fwprintf(stderr, L"anlz_write_cues: cannot open '%s': %s\n",
		         path, strerror(errno));
		return -1;
	}

	fseek(f, 0, SEEK_END);
	long flen = ftell(f);
	rewind(f);

	if (flen < (long)sizeof(anlz_file_header_t)) {
		fwprintf(stderr, L"anlz_write_cues: file too small\n");
		fclose(f);
		return -1;
	}

	uint8_t *orig = malloc((size_t)flen);

	if (!orig || (long)fread(orig, 1, flen, f) != flen) {
		fwprintf(stderr, L"anlz_write_cues: short read on '%s'\n", path);
		free(orig);
		fclose(f);
		return -1;
	}

	fclose(f);

	if (memcmp(orig, ANLZ_FILE_MAGIC, 4) != 0) {
		fwprintf(stderr, L"anlz_write_cues: bad magic in '%s'\n", path);
		free(orig);
		return -1;
	}

	//
	// 2. Find existing cue-list sections, and decide v1 (PCOB) vs
	//    v2 (PCO2) based on what the file already has, falling back to
	//    the file extension if it has neither.
	//

	scan_ctx_t scan = { .data = orig };
	walk_sections(orig, (size_t)flen, cb_scan_cues, &scan);

	int use_ext;   /* 1 = PCO2, 0 = PCOB */

	if (scan.num_pco2 > 0) {
		use_ext = 1;
	} else if (scan.num_pcob > 0) {
		use_ext = 0;
	} else {
		size_t plen = strlen(path);
		use_ext = (plen >= 4 &&
		          (strcasecmp(path + plen - 4, ".EXT") == 0 ||
		           strcasecmp(path + plen - 4, ".2EX") == 0)) ? 1 : 0;
	}

	//
	// 3. Split the incoming cues into memory points and hot cues; the
	//    on-disk format requires them in separate same-type sections.
	//

	anlz_cue_t *mem_cues = malloc((num_cues ? num_cues : 1) * sizeof(anlz_cue_t));
	anlz_cue_t *hot_cues = malloc((num_cues ? num_cues : 1) * sizeof(anlz_cue_t));
	uint32_t    num_mem  = 0;
	uint32_t    num_hot  = 0;

	if (!mem_cues || !hot_cues) {
		free(orig);
		free(mem_cues);
		free(hot_cues);
		return -1;
	}

	for (uint32_t i = 0; i < num_cues; i++) {
		if (cues[i].hot_cue == 0)
			mem_cues[num_mem++] = cues[i];
		else
			hot_cues[num_hot++] = cues[i];
	}

	//
	// 4. Build the fresh section(s).
	//

	uint8_t *sec_mem = NULL, *sec_hot = NULL;
	uint32_t len_mem = 0, len_hot = 0;
	int      build_failed = 0;

	if (num_mem > 0) {
		sec_mem = use_ext ? build_pco2_section(mem_cues, num_mem, 0, &len_mem)
		                  : build_pcob_section(mem_cues, num_mem, 0, &len_mem);
		if (!sec_mem)
			build_failed = 1;
	}

	if (!build_failed && num_hot > 0) {
		sec_hot = use_ext ? build_pco2_section(hot_cues, num_hot, 1, &len_hot)
		                  : build_pcob_section(hot_cues, num_hot, 1, &len_hot);
		if (!sec_hot)
			build_failed = 1;
	}

	if (build_failed) {
		fwprintf(stderr, L"anlz_write_cues: failed to build cue section(s)\n");
		free(orig);
		free(mem_cues);
		free(hot_cues);
		free(sec_mem);
		free(sec_hot);
		return -1;
	}

	//
	// 5. Splice: replace every existing section of the chosen tag with
	//    the fresh one(s), inserted at the position of the first one
	//    found. If none existed, insert right after the file header.
	//

	byte_range_t ranges[2];
	int          num_ranges;

	if (use_ext ? scan.num_pco2 > 0 : scan.num_pcob > 0) {
		memcpy(ranges, use_ext ? scan.pco2 : scan.pcob, sizeof(ranges));
		num_ranges = use_ext ? scan.num_pco2 : scan.num_pcob;
	} else {
		size_t insert_at = u32be(orig + 4);   /* file header len_header */
		ranges[0].start = ranges[0].end = insert_at;
		num_ranges = 1;
	}

	size_t removed = 0;
	for (int i = 0; i < num_ranges; i++)
		removed += ranges[i].end - ranges[i].start;

	size_t   new_len = (size_t)flen - removed + len_mem + len_hot;
	uint8_t *out     = malloc(new_len);

	if (!out) {
		free(orig);
		free(mem_cues);
		free(hot_cues);
		free(sec_mem);
		free(sec_hot);
		return -1;
	}

	size_t outpos = 0, cursor = 0;

	for (int i = 0; i < num_ranges; i++) {
		memcpy(out + outpos, orig + cursor, ranges[i].start - cursor);
		outpos += ranges[i].start - cursor;

		if (i == 0) {
			if (sec_mem) { memcpy(out + outpos, sec_mem, len_mem); outpos += len_mem; }
			if (sec_hot) { memcpy(out + outpos, sec_hot, len_hot); outpos += len_hot; }
		}

		cursor = ranges[i].end;
	}

	memcpy(out + outpos, orig + cursor, (size_t)flen - cursor);
	outpos += (size_t)flen - cursor;

	put_u32be(out + 8, (uint32_t)new_len);   /* patch len_file */

	free(sec_mem);
	free(sec_hot);
	free(orig);

	//
	// 6. Self-verify before touching disk: re-parse the rebuilt buffer
	//    and confirm it yields exactly the cues we intended to write.
	//

	anlz_file_t check = { 0 };
	parse_ctx_t check_ctx = { &check };
	walk_sections(out, outpos, cb_section, &check_ctx);

	int ok = cues_round_trip_ok(cues, num_cues, check.cues, check.num_cues, use_ext);

	for (uint32_t i = 0; i < check.num_cues; i++)
		free(check.cues[i].comment);
	free(check.cues);
	free(check.beats);
	free(check.track_path);
	free(check.waveform_preview);

	free(mem_cues);
	free(hot_cues);

	if (!ok) {
		fwprintf(stderr,
		        L"anlz_write_cues: self-check failed for '%s', nothing written\n",
		        path);
		free(out);
		return -1;
	}

	//
	// 7. Back up the original, write the new file to a temp path, and
	//    atomically rename it into place.
	//

	char bak_path[4096], tmp_path[4096];

	if (snprintf(bak_path, sizeof bak_path, "%s.bak", path) >= (int)sizeof bak_path ||
	    snprintf(tmp_path, sizeof tmp_path, "%s.tmp", path) >= (int)sizeof tmp_path) {
		fwprintf(stderr, L"anlz_write_cues: path too long\n");
		free(out);
		return -1;
	}

	FILE *tf = fopen(tmp_path, "wb");

	if (!tf) {
		fwprintf(stderr, L"anlz_write_cues: cannot create '%s': %s\n",
		         tmp_path, strerror(errno));
		free(out);
		return -1;
	}

	size_t written = fwrite(out, 1, outpos, tf);
	int    wok      = (written == outpos) && (fflush(tf) == 0);
	fclose(tf);
	free(out);

	if (!wok) {
		fwprintf(stderr, L"anlz_write_cues: write error on '%s'\n", tmp_path);
		unlink(tmp_path);
		return -1;
	}

	if (rename(path, bak_path) != 0) {
		fwprintf(stderr, L"anlz_write_cues: cannot back up '%s': %s\n",
		         path, strerror(errno));
		unlink(tmp_path);
		return -1;
	}

	if (rename(tmp_path, path) != 0) {
		fwprintf(stderr, L"anlz_write_cues: cannot install '%s': %s\n",
		         path, strerror(errno));
		rename(bak_path, path);   /* best-effort restore */
		return -1;
	}

	return 0;
}
