/*
 * rbxread.c — read-only Pioneer rekordbox USB library inspector
 *
 * Takes the root of a rekordbox USB export and auto-discovers the
 * PIONEER/rekordbox/export.pdb database and PIONEER/USBANLZ/ analysis files.
 *
 * Usage:
 *   rbxread <usb-root>                       dump library summary
 *   rbxread <usb-root> tracks                list all tracks with cues/BPM
 *   rbxread <usb-root> playlists             list all playlists
 *   rbxread <usb-root> playlist <name|id>    show playlist contents
 *   rbxread <usb-root> track <id>            show track details + ANLZ
 *   rbxread <usb-root> history               list history playlists
 *   rbxread <usb-root> search <term>         search tracks by title/artist
 *   rbxread <usb-root> play <id>             play track with mplayer
 *   rbxread <usb-root> export <name|id>      copy playlist tracks (prefixed)
 *   rbxread <usb-root> export-tracks         copy all tracks (unprefixed)
 *   rbxread <usb-root> export-playlists      copy every playlist (prefixed)
 *   rbxread <usb-root> export-track <id> [<id-end>]  copy one track / id range
 *   rbxread <usb-root> export-cues            write all cues to cues.csv
 *   rbxread <usb-root> import-cues <file>     write cues.csv back into ANLZ
 *
 * Debug mode (raw inspection):
 *   rbxread --debug pdb <path>               dump raw PDB file
 *   rbxread --debug anlz <path>              dump raw ANLZ file
 *
 * Example:
 *   rbxread /run/media/roeland/MIXXX/
 *   rbxread /run/media/roeland/MIXXX/ track 42
 *   rbxread /run/media/roeland/MIXXX/ play 42
 */

#define _GNU_SOURCE  /* strcasestr */

#include "pdb.h"
#include "anlz.h"
#include "setting.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>

//
// Path construction
//

#define PATH_MAX_LEN  8192

typedef struct {
	char root[PATH_MAX_LEN];
	char pdb_path[PATH_MAX_LEN];
	char anlz_root[PATH_MAX_LEN];
	char setting_root[PATH_MAX_LEN];   /* PIONEER/ dir containing *SETTING.DAT */
} rbx_paths_t;

static int path_exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

static int discover_paths(const char *root, rbx_paths_t *paths)
{
	size_t rootlen = strlen(root);

	/* longest suffix is "/Contents/Pioneer/rekordbox/export.pdb" = 38 chars */
	if (rootlen == 0 || rootlen > PATH_MAX_LEN - 64)
		return -1;

	memcpy(paths->root, root, rootlen + 1);

	/* strip trailing slash */
	if (paths->root[rootlen - 1] == '/')
		paths->root[--rootlen] = '\0';

	/* try common PDB locations */
	const char *pdb_candidates[] = {
		"/PIONEER/rekordbox/export.pdb",
		"/Contents/Pioneer/rekordbox/export.pdb",
		"/PIONEER/USBEXPORT/export.pdb",
		NULL
	};

	paths->pdb_path[0] = '\0';
	for (const char **p = pdb_candidates; *p; p++) {
		size_t slen = strlen(*p);
		memcpy(paths->pdb_path, paths->root, rootlen);
		memcpy(paths->pdb_path + rootlen, *p, slen + 1);
		if (path_exists(paths->pdb_path))
			break;
		paths->pdb_path[0] = '\0';
	}

	if (paths->pdb_path[0] == '\0') {
		fprintf(stderr, "error: cannot find export.pdb under '%s'\n", root);
		fprintf(stderr, "       expected: PIONEER/rekordbox/export.pdb\n");
		return -1;
	}

	/* derive ANLZ root from PDB location */
	const char *anlz_candidates[] = {
		"/PIONEER/USBANLZ",
		"/Contents/Pioneer/USBANLZ",
		NULL
	};

	paths->anlz_root[0] = '\0';
	for (const char **p = anlz_candidates; *p; p++) {
		size_t slen = strlen(*p);
		memcpy(paths->anlz_root, paths->root, rootlen);
		memcpy(paths->anlz_root + rootlen, *p, slen + 1);
		if (path_exists(paths->anlz_root))
			break;
		paths->anlz_root[0] = '\0';
	}

	/* derive setting file root (directory containing *SETTING.DAT) */
	const char *setting_candidates[] = {
		"/PIONEER",
		"/Contents/Pioneer",
		NULL
	};

	paths->setting_root[0] = '\0';
	for (const char **p = setting_candidates; *p; p++) {
		char   probe[PATH_MAX_LEN];
		size_t slen = strlen(*p);

		if (rootlen + slen + 1 > sizeof probe)
			continue;

		memcpy(probe, paths->root, rootlen);
		memcpy(probe + rootlen, *p, slen + 1);

		if (path_exists(probe)) {
			memcpy(paths->setting_root, probe,
			       rootlen + slen + 1);
			break;
		}
	}

	return 0;
}

/*
 * Convert an analyze_path from the database (e.g., "/PIONEER/USBANLZ/P016/...")
 * to a full filesystem path under the USB root.
 */
static void build_anlz_path(const rbx_paths_t *paths, const char *analyze_path,
                            char *out, size_t outlen)
{
	out[0] = '\0';

	if (!analyze_path || analyze_path[0] == '\0')
		return;

	snprintf(out, outlen, "%s%s", paths->root, analyze_path);

	/* also try with .DAT and .EXT if file doesn't exist */
	if (!path_exists(out)) {
		size_t len = strlen(out);
		if (len + 4 < outlen) {
			strcpy(out + len, ".DAT");
			if (!path_exists(out))
				out[len] = '\0';
		}
	}
}

//
// Derive the sibling ".EXT" path for a ".DAT" analysis path (or any
// path with an extension). Returns 0 on success, -1 if OUT is too
// small or DAT_PATH has no extension.
//

static int build_ext_path(const char *dat_path, char *out, size_t outlen)
{
	if (snprintf(out, outlen, "%s", dat_path) >= (int)outlen)
		return -1;

	char *dot = strrchr(out, '.');

	if (!dot || (size_t)(dot - out) + 5 > outlen)
		return -1;

	memcpy(dot, ".EXT", 5);
	return 0;
}

//
// CSV helpers (RFC 4180-ish: fields always quoted, internal quotes
// doubled). Used by export-cues / import-cues, which round-trip
// free-text cue comments that may contain commas or quotes.
//

static void csv_write_field(FILE *out, const char *s)
{
	fputc('"', out);
	for (const char *p = s ? s : ""; *p; p++) {
		if (*p == '"')
			fputc('"', out);
		fputc(*p, out);
	}
	fputc('"', out);
}

//
// Split one CSV line (already read, trailing newline stripped) into up
// to MAX_FIELDS fields, unquoting/unescaping in place. Returns the
// number of fields found, or -1 on a malformed (unterminated quote)
// line. LINE is modified; FIELDS[i] point back into it.
//

static int csv_parse_line(char *line, char **fields, int max_fields)
{
	int    nfields = 0;
	char  *p        = line;

	while (nfields < max_fields) {
		fields[nfields] = p;

		if (*p == '"') {
			char *w = p;   /* write cursor, unescaping in place */
			p++;
			for (;;) {
				if (*p == '\0')
					return -1;   /* unterminated quote */
				if (*p == '"') {
					if (p[1] == '"') {
						*w++ = '"';
						p    += 2;
						continue;
					}
					p++;   /* closing quote */
					break;
				}
				*w++ = *p++;
			}
			*w = '\0';
		} else {
			while (*p && *p != ',')
				p++;
		}

		nfields++;

		if (*p == ',') {
			*p = '\0';
			p++;
			continue;
		}

		break;
	}

	return nfields;
}

//
// Display helpers
//

static void print_bar(void)
{
	printf("---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------\n");
}

/*
 * Count the display columns and byte length of a UTF-8 string up to
 * max_cols display columns.  A UTF-8 codepoint is one column regardless
 * of its byte length.  *out_bytes receives the number of bytes that
 * correspond to those columns; caller must pass a valid pointer.
 *
 * Strategy: a UTF-8 leading byte is anything that is NOT a continuation
 * byte (0x80–0xBF).  Counting leading bytes gives the codepoint count.
 * We walk byte-by-byte and skip continuation bytes without incrementing
 * the column counter.
 */
static int utf8_col_width(const char *s, int max_cols, int *out_bytes)
{
	int cols  = 0;
	int bytes = 0;

	while (*s) {
		unsigned char c = (unsigned char)*s;

		/* Continuation byte — part of a multi-byte sequence, skip */
		if ((c & 0xC0) == 0x80) {
			bytes++;
			s++;
			continue;
		}

		/* Leading byte or ASCII — counts as one display column */
		if (cols >= max_cols)
			break;

		cols++;
		bytes++;
		s++;
	}

	*out_bytes = bytes;
	return cols;
}

/*
 * Print a UTF-8 string left-aligned in a field of exactly width display
 * columns, truncating if longer, padding with spaces if shorter.
 */
static void print_utf8_col(const char *s, int width)
{
	if (!s)
		s = "";

	int byte_len;
	int cols = utf8_col_width(s, width, &byte_len);

	fwrite(s, 1, (size_t)byte_len, stdout);

	for (int i = cols; i < width; i++)
		putchar(' ');
}

/*
 * Format a sample rate in Hz as a compact kHz string: 44100 -> "44.1",
 * 48000 -> "48", 88200 -> "88.2", 96000 -> "96".  Falls back to the raw
 * Hz value for any rate that doesn't divide evenly to a round kHz figure.
 */
static void fmt_sample_rate(uint32_t hz, char *buf, size_t bufsz)
{
	if (hz == 0) {
		buf[0] = '\0';
		return;
	}

	uint32_t khz     = hz / 1000;
	uint32_t remainder = hz % 1000;

	if (remainder == 0) {
		snprintf(buf, bufsz, "%u", khz);
	} else if (remainder % 100 == 0) {
		snprintf(buf, bufsz, "%u.%u", khz, remainder / 100);
	} else {
		snprintf(buf, bufsz, "%uHz", hz);
	}
}

static void print_track_oneline(const pdb_db_t *db, const pdb_track_t *t)
{
	const pdb_artist_t *artist = pdb_find_artist(db, t->artist_id);
	const pdb_album_t  *album  = pdb_find_album(db, t->album_id);
	const pdb_genre_t  *genre  = pdb_find_genre(db, t->genre_id);
	const pdb_label_t  *label  = pdb_find_label(db, t->label_id);
	const pdb_key_t    *key    = pdb_find_key(db, t->key_id);

	char sr[16];
	fmt_sample_rate(t->sample_rate, sr, sizeof sr);

	printf("  %5u | ", t->id);
	print_utf8_col(t->title ? t->title : "(no title)",            40);
	printf(" | ");
	print_utf8_col(artist && artist->name ? artist->name : "",    25);
	printf(" | ");
	print_utf8_col(album && album->name ? album->name : "",       20);
	printf(" | ");
	print_utf8_col(genre && genre->name ? genre->name : "",       15);
	printf(" | %3u:%02u | %6.2f | ",
	       t->duration_sec / 60, t->duration_sec % 60,
	       (float)t->bpm / 100.0f);
	print_utf8_col(label && label->name ? label->name : "",       15);
	printf(" | %4u | ", t->year);
	print_utf8_col(key && key->name ? key->name : "",              5);
	printf(" | %-4s\n", sr);
}

static void print_track_csv(const pdb_db_t *db, const pdb_track_t *t)
{
	const pdb_artist_t *artist = pdb_find_artist(db, t->artist_id);
	const pdb_album_t  *album  = pdb_find_album(db, t->album_id);
	const pdb_genre_t  *genre  = pdb_find_genre(db, t->genre_id);
	const pdb_label_t  *label  = pdb_find_label(db, t->label_id);
	const pdb_key_t    *key    = pdb_find_key(db, t->key_id);

	/* Escape CSV fields: replace " with "" */
	#define CSV_STR(s) ((s) ? (s) : "")

	printf("%u,", t->id);
	printf("\"%s\",", CSV_STR(t->title));
	printf("\"%s\",", artist && artist->name ? artist->name : "");
	printf("\"%s\",", album && album->name ? album->name : "");
	printf("\"%s\",", genre && genre->name ? genre->name : "");
	printf("\"%s\",", label && label->name ? label->name : "");
	printf("\"%s\",", key && key->name ? key->name : "");
	printf("%u:%02u,", t->duration_sec / 60, t->duration_sec % 60);
	printf("%.2f,", (float)t->bpm / 100.0f);
	printf("%u,", t->year);
	printf("%u,", t->rating);
	printf("%u,", t->bit_rate);
	printf("%u,", t->sample_rate);
	printf("\"%s\",", CSV_STR(t->comment));
	printf("\"%s\"\n", CSV_STR(t->file_path));

	#undef CSV_STR
}

static void print_track_header(void)
{
	printf("     ID | %-40s | %-25s | %-20s | %-15s |  Time  |    BPM | %-15s | Year | %-5s | kHz\n",
	       "Title", "Artist", "Album", "Genre", "Label", "Key");
	print_bar();
}

static void print_playlist_header(void)
{
	printf("  Seq |  ID   | %-40s | %-25s | %-20s | %-15s |  Time  |    BPM | %-15s | Year | %-5s | kHz\n",
	       "Title", "Artist", "Album", "Genre", "Label", "Key");
	print_bar();
}

static void print_playlist_track_oneline(const pdb_db_t *db, const pdb_track_t *t, uint32_t seq)
{
	const pdb_artist_t *artist = pdb_find_artist(db, t->artist_id);
	const pdb_album_t  *album  = pdb_find_album(db, t->album_id);
	const pdb_genre_t  *genre  = pdb_find_genre(db, t->genre_id);
	const pdb_label_t  *label  = pdb_find_label(db, t->label_id);
	const pdb_key_t    *key    = pdb_find_key(db, t->key_id);

	char sr[16];
	fmt_sample_rate(t->sample_rate, sr, sizeof sr);

	printf("  %3u | %5u | ", seq, t->id);
	print_utf8_col(t->title ? t->title : "(no title)",            40);
	printf(" | ");
	print_utf8_col(artist && artist->name ? artist->name : "",    25);
	printf(" | ");
	print_utf8_col(album && album->name ? album->name : "",       20);
	printf(" | ");
	print_utf8_col(genre && genre->name ? genre->name : "",       15);
	printf(" | %3u:%02u | %6.2f | ",
	       t->duration_sec / 60, t->duration_sec % 60,
	       (float)t->bpm / 100.0f);
	print_utf8_col(label && label->name ? label->name : "",       15);
	printf(" | %4u | ", t->year);
	print_utf8_col(key && key->name ? key->name : "",              5);
	printf(" | %-4s\n", sr);
}

//
// Subcommand: summary
//

static void cmd_summary(const pdb_db_t *db, const rbx_paths_t *paths)
{
	printf("rekordbox library: %s\n", paths->root);
	print_bar();
	printf("  Database         : %s\n", paths->pdb_path);
	printf("  Analysis files   : %s\n",
	       paths->anlz_root[0] ? paths->anlz_root : "(not found)");
	printf("  Settings         : %s\n",
	       paths->setting_root[0] ? paths->setting_root : "(not found)");
	print_bar();
	printf("  Tracks           : %zu\n", db->num_tracks);
	printf("  Artists          : %zu\n", db->num_artists);
	printf("  Albums           : %zu\n", db->num_albums);
	printf("  Genres           : %zu\n", db->num_genres);
	printf("  Labels           : %zu\n", db->num_labels);
	printf("  Keys             : %zu\n", db->num_keys);
	printf("  Artworks         : %zu\n", db->num_artworks);
	printf("  Playlists        : %zu\n", db->num_playlist_nodes);
	printf("  Playlist entries : %zu\n", db->num_playlist_entries);
	printf("  History entries  : %zu\n", db->num_history_entries);
	print_bar();
}

//
// Subcommand: tracks
//

static int cmp_track_id(const void *a, const void *b)
{
	const pdb_track_t *ta = (const pdb_track_t *)a;
	const pdb_track_t *tb = (const pdb_track_t *)b;

	if (ta->id < tb->id) return -1;
	if (ta->id > tb->id) return  1;
	return 0;
}

/*
 * Return a sorted (by track ID) copy of the track array.
 * Caller must free() the returned pointer.
 * Returns NULL on allocation failure.
 */
static pdb_track_t *sorted_tracks(const pdb_db_t *db)
{
	if (db->num_tracks == 0)
		return NULL;

	pdb_track_t *copy = malloc(db->num_tracks * sizeof *copy);
	if (!copy)
		return NULL;

	memcpy(copy, db->tracks, db->num_tracks * sizeof *copy);
	qsort(copy, db->num_tracks, sizeof *copy, cmp_track_id);
	return copy;
}

static void cmd_tracks(const pdb_db_t *db)
{
	printf("All tracks (%zu)\n", db->num_tracks);
	print_bar();
	print_track_header();

	pdb_track_t *sorted = sorted_tracks(db);
	if (!sorted) {
		fprintf(stderr, "error: out of memory\n");
		return;
	}

	for (size_t i = 0; i < db->num_tracks; i++)
		print_track_oneline(db, &sorted[i]);

	free(sorted);
	print_bar();
}

static void cmd_tracks_csv(const pdb_db_t *db)
{
	printf("ID,Title,Artist,Album,Genre,Label,Key,Duration,BPM,Year,Rating,Bitrate,SampleRate,Comment,FilePath\n");

	pdb_track_t *sorted = sorted_tracks(db);
	if (!sorted) {
		fprintf(stderr, "error: out of memory\n");
		return;
	}

	for (size_t i = 0; i < db->num_tracks; i++)
		print_track_csv(db, &sorted[i]);

	free(sorted);
}

//
// Subcommand: playlists
//

static void cmd_playlists(const pdb_db_t *db)
{
	printf("Playlists (%zu nodes)\n", db->num_playlist_nodes);
	print_bar();

	for (size_t i = 0; i < db->num_playlist_nodes; i++) {
		const pdb_playlist_node_t *node = &db->playlist_nodes[i];
		const char *type = node->is_folder ? "[folder]" : "[list]  ";
		printf("  %s %5u | parent %-5u | %s\n",
		       type, node->id, node->parent_id,
		       node->name ? node->name : "(unnamed)");
	}

	print_bar();
}

//
// Subcommand: single track with ANLZ
//

static int cmp_cue_time(const void *a, const void *b)
{
	const anlz_cue_t *ca = (const anlz_cue_t *)a;
	const anlz_cue_t *cb = (const anlz_cue_t *)b;
	if (ca->time_ms < cb->time_ms) return -1;
	if (ca->time_ms > cb->time_ms) return  1;
	return 0;
}

static void cmd_track(const pdb_db_t *db, const rbx_paths_t *paths, uint32_t id)
{
	const pdb_track_t *t = pdb_find_track(db, id);

	if (!t) {
		fprintf(stderr, "track %u not found\n", id);
		return;
	}

	const pdb_artist_t  *artist = pdb_find_artist(db, t->artist_id);
	const pdb_album_t   *album  = pdb_find_album(db, t->album_id);
	const pdb_genre_t   *genre  = pdb_find_genre(db, t->genre_id);
	const pdb_label_t   *label  = pdb_find_label(db, t->label_id);
	const pdb_key_t     *key    = pdb_find_key(db, t->key_id);
	const pdb_artwork_t *art    = pdb_find_artwork(db, t->artwork_id);

	print_bar();
	printf("Track %u\n", t->id);
	print_bar();
	printf("  Title         : %s\n", t->title ? t->title : "");
	printf("  Artist        : %s\n", artist && artist->name ? artist->name : "");
	printf("  Album         : %s\n", album && album->name ? album->name : "");
	printf("  Genre         : %s\n", genre && genre->name ? genre->name : "");
	printf("  Label         : %s\n", label && label->name ? label->name : "");
	printf("  Key           : %s\n", key && key->name ? key->name : "");
	printf("  Comment       : %s\n", t->comment ? t->comment : "");
	printf("  Duration      : %u:%02u\n",
	       t->duration_sec / 60, t->duration_sec % 60);
	printf("  BPM           : %.2f\n", (float)t->bpm / 100.0f);
	printf("  Sample rate   : %u Hz\n", t->sample_rate);
	printf("  Bit rate      : %u kbps\n", t->bit_rate);
	printf("  Format        : %s\n", pdb_file_type_str(t->file_type));
	printf("  Year          : %u\n", t->year);
	printf("  Rating        : %u/5\n", t->rating);
	printf("  File path     : %s\n", t->file_path ? t->file_path : "");
	printf("  Analyze path  : %s\n", t->analyze_path ? t->analyze_path : "");
	if (art && art->path)
		printf("  Artwork       : %s\n", art->path);

	/* load ANLZ if available */
	if (t->analyze_path && t->analyze_path[0]) {
		char anlz_path[PATH_MAX_LEN];
		build_anlz_path(paths, t->analyze_path, anlz_path, sizeof anlz_path);

		anlz_file_t *anlz = anlz_open(anlz_path);

		if (anlz) {
			/*
			 * .EXT (v2/extended), when present and non-empty, carries
			 * the same cues as .DAT plus color/comment — it's a
			 * superset, not an addition. Prefer it wholesale rather
			 * than appending, or every cue would be double-counted.
			 */
			char ext_path[PATH_MAX_LEN];
			if (build_ext_path(anlz_path, ext_path, sizeof ext_path) == 0) {
				anlz_file_t *ext = anlz_open(ext_path);
				if (ext && ext->num_cues > 0) {
					for (uint32_t i = 0; i < anlz->num_cues; i++)
						free(anlz->cues[i].comment);
					free(anlz->cues);
					anlz->cues     = ext->cues;
					anlz->num_cues = ext->num_cues;
					/* ownership of cues/comments moves to anlz;
					 * clear EXT's copies so anlz_free(ext) below
					 * doesn't free them out from under us */
					ext->cues     = NULL;
					ext->num_cues = 0;
				}
				if (ext)
					anlz_free(ext);
			}

			/* filter out invalid cues (time_ms beyond track duration) */
			uint32_t max_ms = (t->duration_sec + 10) * 1000;
			uint32_t valid  = 0;
			for (uint32_t i = 0; i < anlz->num_cues; i++) {
				if (anlz->cues[i].time_ms <= max_ms)
					anlz->cues[valid++] = anlz->cues[i];
			}
			anlz->num_cues = valid;

			/* sort cues by time_ms */
			if (anlz->num_cues > 1)
				qsort(anlz->cues, anlz->num_cues, sizeof(anlz_cue_t), cmp_cue_time);

			print_bar();
			printf("Analysis data\n");
			print_bar();

			if (anlz->num_beats > 0) {
				printf("  Beat grid     : %u beats\n", anlz->num_beats);
				printf("  First beat    : %u ms (%.2f BPM)\n",
				       anlz->beats[0].time_ms,
				       (float)anlz->beats[0].tempo_bpm100 / 100.0f);
			}

			if (anlz->num_cues > 0) {
				printf("  Cue points    : %u\n", anlz->num_cues);

				for (uint32_t i = 0; i < anlz->num_cues; i++) {
					const anlz_cue_t *c = &anlz->cues[i];
					const char *type = (c->type == ANLZ_CUE_HOT) ? "HOT" : "MEM";
					char slot = c->hot_cue ? ('A' + c->hot_cue - 1) : '-';

					printf("    [%s %c] %7u ms", type, slot, c->time_ms);

					if (c->is_loop)
						printf(" -> %u ms (loop)", c->loop_time_ms);

					if (c->color_r || c->color_g || c->color_b)
						printf(" rgb(%u,%u,%u)",
						       c->color_r, c->color_g, c->color_b);

					if (c->comment && c->comment[0])
						printf(" \"%s\"", c->comment);

					printf("\n");
				}
			}

			if (anlz->waveform_preview)
				printf("  Waveform      : present\n");

			anlz_free(anlz);
		}
	}

	print_bar();
}

//
// Subcommand: playlist contents
//

typedef struct {
	uint32_t          entry_index;
	const pdb_track_t *track;
} playlist_entry_item_t;

static int cmp_playlist_entry(const void *a, const void *b)
{
	const playlist_entry_item_t *ea = (const playlist_entry_item_t *)a;
	const playlist_entry_item_t *eb = (const playlist_entry_item_t *)b;

	if (ea->entry_index < eb->entry_index) return -1;
	if (ea->entry_index > eb->entry_index) return  1;
	return 0;
}

typedef struct {
	playlist_entry_item_t *items;
	size_t                 count;
	size_t                 cap;
} playlist_collect_ctx_t;

static int collect_playlist_track(const pdb_track_t *t, uint32_t idx, void *userdata)
{
	playlist_collect_ctx_t *ctx = (playlist_collect_ctx_t *)userdata;

	if (ctx->count >= ctx->cap) {
		size_t new_cap = ctx->cap ? ctx->cap * 2 : 64;
		playlist_entry_item_t *p = realloc(ctx->items, new_cap * sizeof *p);
		if (!p)
			return -1;
		ctx->items = p;
		ctx->cap   = new_cap;
	}

	ctx->items[ctx->count].entry_index = idx;
	ctx->items[ctx->count].track       = t;
	ctx->count++;
	return 0;
}

static void cmd_playlist(const pdb_db_t *db, const rbx_paths_t *paths,
                         const char *name_or_id)
{
	(void)paths;
	uint32_t target_id = 0;
	int      found     = 0;
	char    *endptr;
	long     id_guess  = strtol(name_or_id, &endptr, 10);

	for (size_t i = 0; i < db->num_playlist_nodes; i++) {
		const pdb_playlist_node_t *n = &db->playlist_nodes[i];

		if (n->is_folder)
			continue;

		if (*endptr == '\0' && (uint32_t)id_guess == n->id) {
			target_id = n->id;
			found     = 1;
			printf("Playlist [%u]: %s\n", n->id, n->name ? n->name : "");
			break;
		}

		if (n->name && strcasecmp(n->name, name_or_id) == 0) {
			target_id = n->id;
			found     = 1;
			printf("Playlist [%u]: %s\n", n->id, n->name);
			break;
		}
	}

	if (!found) {
		fprintf(stderr, "playlist '%s' not found\n", name_or_id);
		return;
	}

	print_bar();
	print_playlist_header();

	playlist_collect_ctx_t col = { NULL, 0, 0 };
	pdb_walk_playlist_tracks(db, target_id, collect_playlist_track, &col);

	if (col.items && col.count > 0) {
		qsort(col.items, col.count, sizeof *col.items, cmp_playlist_entry);

		for (size_t i = 0; i < col.count; i++)
			print_playlist_track_oneline(db, col.items[i].track,
			                             col.items[i].entry_index);
	}

	free(col.items);
	print_bar();
	printf("%zu track(s)\n", col.count);
}

//
// Export: copy tracks out to a destination tree
//
// Layouts:
//   export <name|id>   -> <OUT>/<playlist>/NNN_<file>   (prefixed, playlist order)
//   export-tracks      -> <OUT>/tracks/<file>           (unprefixed, all tracks)
//   export-playlists   -> <OUT>/playlists/<pl>/NNN_<file> (per playlist, prefixed)
//
// OUT defaults to the current working directory; an explicit base dir may be
// given with "--out <dir>". The base dir must not resolve underneath the USB
// root, so an export can never scribble back onto the source volume. Plain
// byte-for-byte copies only: no symlinks, no hardlinks.
//

#define COPY_BUF_SIZE  (1u << 20)   /* 1 MiB streaming buffer */

//
// Return a pointer to the final path component of a stored track file_path.
// The rekordbox file_path uses '/' separators regardless of host platform.
//

static const char *path_basename(const char *file_path)
{
	const char *slash = strrchr(file_path, '/');

	return slash ? slash + 1 : file_path;
}

//
// Build an id-keyed leaf name of the form "stem_<id>.ext" from a track's
// basename, inserting the unique id before the extension so it still sorts
// and plays as its original type. A basename with no '.' just gets "_<id>"
// appended. A leading-dot name (e.g. ".hidden") is treated as extension-less.
// Writes into OUT (size OUT_SIZE).
//

static void basename_with_id(const char *BASENAME, uint32_t ID,
                             char *OUT, size_t OUT_SIZE)
{
	const char *DOT = strrchr(BASENAME, '.');

	if (DOT && DOT != BASENAME)
		snprintf(OUT, OUT_SIZE, "%.*s_%u%s",
		         (int)(DOT - BASENAME), BASENAME, ID, DOT);
	else
		snprintf(OUT, OUT_SIZE, "%s_%u", BASENAME, ID);
}

//
// Build the absolute source path of a track: ROOT + track file_path. The
// file_path is stored with a leading '/', so a trailing '/' on ROOT is
// dropped to avoid a doubled slash. Writes into OUT (size OUT_SIZE).
//

static void build_src_path(const char *ROOT, const char *FILE_PATH,
                           char *OUT, size_t OUT_SIZE)
{
	size_t ROOT_LEN       = strlen(ROOT);
	int    ROOT_HAS_SLASH = (ROOT_LEN > 0 && ROOT[ROOT_LEN - 1] == '/');

	snprintf(OUT, OUT_SIZE, "%.*s%s",
	         (int)(ROOT_HAS_SLASH ? ROOT_LEN - 1 : ROOT_LEN), ROOT,
	         FILE_PATH);
}

//
// Recursively create DIR (like mkdir -p). Returns 0 on success, -1 on error.
//

static int mkdir_p(const char *DIR)
{
	char   TMP[PATH_MAX_LEN];
	size_t LEN = strlen(DIR);

	if (LEN == 0 || LEN >= sizeof(TMP)) {
		errno = ENAMETOOLONG;
		return -1;
	}

	memcpy(TMP, DIR, LEN + 1);

	if (TMP[LEN - 1] == '/')
		TMP[LEN - 1] = '\0';

	for (char *P = TMP + 1; *P; P++) {
		if (*P != '/')
			continue;

		*P = '\0';

		if (mkdir(TMP, 0755) != 0 && errno != EEXIST)
			return -1;

		*P = '/';
	}

	if (mkdir(TMP, 0755) != 0 && errno != EEXIST)
		return -1;

	return 0;
}

//
// Join DIR + "/" + LEAF into OUT (size OUT_SIZE). Returns 0 on success, -1 if
// the result would be truncated. Keeps -Wformat-truncation quiet and makes
// over-long paths a hard error instead of a silent cut.
//

static int path_join(char *OUT, size_t OUT_SIZE,
                     const char *DIR, const char *LEAF)
{
	int N = snprintf(OUT, OUT_SIZE, "%s/%s", DIR, LEAF);

	if (N < 0 || (size_t)N >= OUT_SIZE) {
		fprintf(stderr, "export: path too long: %s/%s\n", DIR, LEAF);
		return -1;
	}

	return 0;
}

//
// Copy a regular file from SRC to DST (byte-for-byte). If DST already exists
// it is left untouched and 1 is returned. Returns 0 on a fresh copy, -1 on
// error.
//

static int copy_file(const char *SRC, const char *DST)
{
	if (access(DST, F_OK) == 0)
		return 1;

	int SRC_FD = open(SRC, O_RDONLY);

	if (SRC_FD < 0) {
		fprintf(stderr, "  copy: cannot open source '%s': %s\n",
		        SRC, strerror(errno));
		return -1;
	}

	int DST_FD = open(DST, O_WRONLY | O_CREAT | O_EXCL, 0644);

	if (DST_FD < 0) {
		fprintf(stderr, "  copy: cannot create '%s': %s\n",
		        DST, strerror(errno));
		close(SRC_FD);
		return -1;
	}

	char   *BUF = malloc(COPY_BUF_SIZE);
	int      RC  = 0;

	if (!BUF) {
		fprintf(stderr, "  copy: out of memory\n");
		close(SRC_FD);
		close(DST_FD);
		unlink(DST);
		return -1;
	}

	for (;;) {
		ssize_t N = read(SRC_FD, BUF, COPY_BUF_SIZE);

		if (N == 0)
			break;

		if (N < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "  copy: read error on '%s': %s\n",
			        SRC, strerror(errno));
			RC = -1;
			break;
		}

		char   *P    = BUF;
		ssize_t LEFT = N;

		while (LEFT > 0) {
			ssize_t W = write(DST_FD, P, (size_t)LEFT);

			if (W < 0) {
				if (errno == EINTR)
					continue;
				fprintf(stderr, "  copy: write error on '%s': %s\n",
				        DST, strerror(errno));
				RC = -1;
				break;
			}

			P    += W;
			LEFT -= W;
		}

		if (RC != 0)
			break;
	}

	free(BUF);
	close(SRC_FD);

	if (close(DST_FD) != 0 && RC == 0) {
		fprintf(stderr, "  copy: close error on '%s': %s\n",
		        DST, strerror(errno));
		RC = -1;
	}

	if (RC != 0)
		unlink(DST);

	return RC;
}

//
// Resolve the export base directory. If OUT_ARG is NULL the current working
// directory is used. The resolved base must not sit inside the USB root.
// Returns 0 on success (BASE filled), -1 on error.
//

static int resolve_export_base(const char *ROOT, const char *OUT_ARG,
                               char *BASE, size_t BASE_SIZE)
{
	char REAL_BASE[PATH_MAX_LEN];
	char REAL_ROOT[PATH_MAX_LEN];

	const char *WANT = OUT_ARG ? OUT_ARG : ".";

	if (!realpath(WANT, REAL_BASE)) {
		fprintf(stderr, "export: cannot resolve output dir '%s': %s\n",
		        WANT, strerror(errno));
		return -1;
	}

	if (!realpath(ROOT, REAL_ROOT)) {
		fprintf(stderr, "export: cannot resolve usb root '%s': %s\n",
		        ROOT, strerror(errno));
		return -1;
	}

	//
	// Reject a base that is the USB root itself or nested beneath it. A
	// trailing '/' on the root prefix stops "/mnt/usbX" from matching a
	// sibling "/mnt/usb-backup".
	//

	size_t ROOT_LEN = strlen(REAL_ROOT);

	if (strcmp(REAL_BASE, REAL_ROOT) == 0 ||
	    (strncmp(REAL_BASE, REAL_ROOT, ROOT_LEN) == 0 &&
	     REAL_BASE[ROOT_LEN] == '/')) {
		fprintf(stderr,
		        "export: refusing to write under the USB root '%s'\n",
		        REAL_ROOT);
		return -1;
	}

	if (strlen(REAL_BASE) >= BASE_SIZE) {
		fprintf(stderr, "export: output path too long\n");
		return -1;
	}

	strcpy(BASE, REAL_BASE);
	return 0;
}

//
// Sanitize a playlist name into a single safe path component: replace '/'
// and any control chars with '_'. Writes into OUT (size OUT_SIZE).
//

static void sanitize_component(const char *NAME, char *OUT, size_t OUT_SIZE)
{
	size_t j = 0;

	if (!NAME || !*NAME)
		NAME = "unnamed";

	for (size_t i = 0; NAME[i] && j + 1 < OUT_SIZE; i++) {
		unsigned char C = (unsigned char)NAME[i];

		OUT[j++] = (C == '/' || C < 0x20) ? '_' : (char)C;
	}

	OUT[j] = '\0';
}

//
// Recognize a sequence-prefixed export filename: three decimal digits
// followed by '_' (e.g. "001_Track.mp3"). Used by --clean to identify files
// this tool laid down in a previous playlist export, so stale positions from
// a reordered playlist can be cleared without touching unrelated files.
//

static int is_seq_prefixed(const char *NAME)
{
	return isdigit((unsigned char)NAME[0]) &&
	       isdigit((unsigned char)NAME[1]) &&
	       isdigit((unsigned char)NAME[2]) &&
	       NAME[3] == '_';
}

//
// Delete every NNN_-prefixed regular file in DIR. Non-prefixed files, dot
// entries, and subdirectories are left untouched. Returns the number of files
// removed, or -1 if the directory could not be opened.
//

static long clean_seq_prefixed(const char *DIRPATH)
{
	DIR    *DH = opendir(DIRPATH);
	long    REMOVED = 0;

	if (!DH) {
		if (errno == ENOENT)
			return 0;   /* nothing to clean */
		fprintf(stderr, "clean: cannot open '%s': %s\n",
		        DIRPATH, strerror(errno));
		return -1;
	}

	struct dirent *DE;

	while ((DE = readdir(DH)) != NULL) {
		if (DE->d_name[0] == '.')
			continue;

		if (!is_seq_prefixed(DE->d_name))
			continue;

		char PATH[PATH_MAX_LEN];

		if (path_join(PATH, sizeof PATH, DIRPATH, DE->d_name) != 0)
			continue;

		struct stat ST;

		if (stat(PATH, &ST) != 0 || !S_ISREG(ST.st_mode))
			continue;

		if (unlink(PATH) == 0)
			REMOVED++;
		else
			fprintf(stderr, "clean: cannot remove '%s': %s\n",
			        PATH, strerror(errno));
	}

	closedir(DH);
	return REMOVED;
}

//
// Prompt for a --clean action on a non-empty destination. Returns:
//   'y' wipe NNN_-prefixed files then export
//   'n' abort
//   'm' merge (leave existing files, copy over the top)
// A non-tty stdin or EOF is treated as 'n' (safe default: do nothing
// destructive without an explicit answer).
//

static int confirm_clean(const char *DESTDIR)
{
	fprintf(stderr,
	        "warning: '%s' already contains a previous export.\n"
	        "  [y] wipe old NNN_ files and re-export\n"
	        "  [n] abort\n"
	        "  [m] merge into existing files\n"
	        "choice [y/n/m]: ",
	        DESTDIR);

	int C = getchar();
	int FIRST = C;

	//
	// Drain the rest of the input line.
	//
	while (C != '\n' && C != EOF)
		C = getchar();

	switch (FIRST) {
	case 'y': case 'Y': return 'y';
	case 'm': case 'M': return 'm';
	default:            return 'n';
	}
}

//
// Return 1 if DIR exists and contains at least one NNN_-prefixed regular file
// (i.e. a prior export worth prompting about), 0 otherwise.
//

static int dir_has_seq_prefixed(const char *DIRPATH)
{
	DIR           *DH = opendir(DIRPATH);
	struct dirent *DE;
	int            FOUND = 0;

	if (!DH)
		return 0;

	while ((DE = readdir(DH)) != NULL) {
		if (DE->d_name[0] == '.')
			continue;

		if (is_seq_prefixed(DE->d_name)) {
			FOUND = 1;
			break;
		}
	}

	closedir(DH);
	return FOUND;
}

//
// Copy the tracks of one playlist (identified by TARGET_ID) into DESTDIR.
// When PREFIXED is non-zero each file is named NNN_<original>, numbered in
// playlist sequence starting at 1. DESTDIR is created if needed. Counts of
// copied/skipped/failed are added to the *_OUT accumulators. Returns 0 if the
// directory could be prepared, -1 otherwise.
//

static int export_one_playlist(const pdb_db_t *db, const char *ROOT,
                               uint32_t TARGET_ID, const char *DESTDIR,
                               int PREFIXED, int CLEAN_ACTION,
                               size_t *COPIED_OUT, size_t *SKIPPED_OUT,
                               size_t *FAILED_OUT)
{
	if (mkdir_p(DESTDIR) != 0) {
		fprintf(stderr, "export: cannot create '%s': %s\n",
		        DESTDIR, strerror(errno));
		return -1;
	}

	//
	// CLEAN_ACTION 'y' wipes prior NNN_ files so a reordered playlist does
	// not leave stale positions behind. 'm' (merge) and 0 (no --clean)
	// leave the directory as-is.
	//
	if (CLEAN_ACTION == 'y') {
		long N = clean_seq_prefixed(DESTDIR);

		if (N > 0)
			printf("  cleaned %ld old file(s)\n", N);
	}

	playlist_collect_ctx_t COL = { NULL, 0, 0 };
	pdb_walk_playlist_tracks(db, TARGET_ID, collect_playlist_track, &COL);

	if (COL.items && COL.count > 0)
		qsort(COL.items, COL.count, sizeof *COL.items, cmp_playlist_entry);

	for (size_t i = 0; i < COL.count; i++) {
		const pdb_track_t *T = COL.items[i].track;

		if (!T || !T->file_path || !T->file_path[0]) {
			fprintf(stderr, "  skip: track has no file path\n");
			(*FAILED_OUT)++;
			continue;
		}

		char SRC[PATH_MAX_LEN];
		char DST[PATH_MAX_LEN];

		build_src_path(ROOT, T->file_path, SRC, sizeof SRC);

		const char *BASE = path_basename(T->file_path);
		char        LEAF[PATH_MAX_LEN];

		if (PREFIXED)
			snprintf(LEAF, sizeof LEAF, "%03zu_%s", i + 1, BASE);
		else
			snprintf(LEAF, sizeof LEAF, "%s", BASE);

		if (path_join(DST, sizeof DST, DESTDIR, LEAF) != 0) {
			(*FAILED_OUT)++;
			continue;
		}

		int RC = copy_file(SRC, DST);

		if (RC == 0 || RC == 1) {
			const pdb_artist_t *A = pdb_find_artist(db, T->artist_id);

			printf("  %s %s | %s\n",
			       RC == 1 ? "[skipped]" : "[copied] ",
			       LEAF,
			       A && A->name ? A->name : "");
		}

		if (RC == 0)
			(*COPIED_OUT)++;
		else if (RC == 1)
			(*SKIPPED_OUT)++;
		else
			(*FAILED_OUT)++;
	}

	free(COL.items);
	return 0;
}

//
// Find a non-folder playlist node by name or numeric id. Returns the node or
// NULL, and prints an error on miss.
//

static const pdb_playlist_node_t *find_playlist_node(const pdb_db_t *db,
                                                     const char *NAME_OR_ID)
{
	char *ENDPTR;
	long  ID_GUESS = strtol(NAME_OR_ID, &ENDPTR, 10);

	for (size_t i = 0; i < db->num_playlist_nodes; i++) {
		const pdb_playlist_node_t *N = &db->playlist_nodes[i];

		if (N->is_folder)
			continue;

		if (*ENDPTR == '\0' && (uint32_t)ID_GUESS == N->id)
			return N;

		if (N->name && strcasecmp(N->name, NAME_OR_ID) == 0)
			return N;
	}

	fprintf(stderr, "playlist '%s' not found\n", NAME_OR_ID);
	return NULL;
}

//
// Subcommand: export <name|id> [--out <dir>]  (feature A)
//

static void cmd_export_playlist(const pdb_db_t *db, const rbx_paths_t *paths,
                                const char *NAME_OR_ID, const char *OUT_ARG,
                                int CLEAN)
{
	const pdb_playlist_node_t *NODE = find_playlist_node(db, NAME_OR_ID);

	if (!NODE)
		return;

	char BASE[PATH_MAX_LEN];

	if (resolve_export_base(paths->root, OUT_ARG, BASE, sizeof BASE) != 0)
		return;

	char SAFE[PATH_MAX_LEN];
	sanitize_component(NODE->name, SAFE, sizeof SAFE);

	char DESTDIR[PATH_MAX_LEN];
	if (path_join(DESTDIR, sizeof DESTDIR, BASE, SAFE) != 0)
		return;

	//
	// With --clean, if the target already holds a prior export, ask what
	// to do. 'n' aborts before anything is written.
	//
	int CLEAN_ACTION = 0;

	if (CLEAN && dir_has_seq_prefixed(DESTDIR)) {
		CLEAN_ACTION = confirm_clean(DESTDIR);

		if (CLEAN_ACTION == 'n') {
			printf("aborted.\n");
			return;
		}
	}

	size_t COPIED = 0, SKIPPED = 0, FAILED = 0;

	printf("Exporting playlist [%u] %s -> %s\n",
	       NODE->id, NODE->name ? NODE->name : "", DESTDIR);
	print_bar();

	export_one_playlist(db, paths->root, NODE->id, DESTDIR, 1, CLEAN_ACTION,
	                    &COPIED, &SKIPPED, &FAILED);

	print_bar();
	printf("copied %zu, skipped %zu, failed %zu\n", COPIED, SKIPPED, FAILED);
}

//
// Subcommand: export-tracks [--out <dir>]  (feature B)
//
// Every distinct track in the library, copied unprefixed into <OUT>/tracks.
//

static void cmd_export_tracks(const pdb_db_t *db, const rbx_paths_t *paths,
                              const char *OUT_ARG)
{
	char BASE[PATH_MAX_LEN];

	if (resolve_export_base(paths->root, OUT_ARG, BASE, sizeof BASE) != 0)
		return;

	char DESTDIR[PATH_MAX_LEN];
	if (path_join(DESTDIR, sizeof DESTDIR, BASE, "tracks") != 0)
		return;

	if (mkdir_p(DESTDIR) != 0) {
		fprintf(stderr, "export: cannot create '%s': %s\n",
		        DESTDIR, strerror(errno));
		return;
	}

	printf("Exporting %zu track(s) -> %s\n", db->num_tracks, DESTDIR);
	print_bar();

	size_t COPIED = 0, SKIPPED = 0, FAILED = 0;

	for (size_t i = 0; i < db->num_tracks; i++) {
		const pdb_track_t *T = &db->tracks[i];

		if (!T->file_path || !T->file_path[0]) {
			(FAILED)++;
			continue;
		}

		char SRC[PATH_MAX_LEN];
		char DST[PATH_MAX_LEN];
		char LEAF[PATH_MAX_LEN];

		build_src_path(paths->root, T->file_path, SRC, sizeof SRC);

		//
		// Name by the unique track id so two tracks that share a
		// filename in different folders cannot collide.
		//
		basename_with_id(path_basename(T->file_path), T->id,
		                 LEAF, sizeof LEAF);

		if (path_join(DST, sizeof DST, DESTDIR, LEAF) != 0) {
			FAILED++;
			continue;
		}

		int RC = copy_file(SRC, DST);

		if (RC == 0 || RC == 1) {
			const pdb_artist_t *A = pdb_find_artist(db, T->artist_id);

			printf("  %s %s | %s\n",
			       RC == 1 ? "[skipped]" : "[copied] ",
			       LEAF,
			       A && A->name ? A->name : "");
		}

		if (RC == 0)
			COPIED++;
		else if (RC == 1)
			SKIPPED++;
		else
			FAILED++;
	}

	print_bar();
	printf("copied %zu, skipped %zu, failed %zu\n", COPIED, SKIPPED, FAILED);
}

//
// Subcommand: export-playlists [--out <dir>]  (feature C)
//
// Every non-folder playlist, each into <OUT>/playlists/<name>/NNN_<file>,
// numbered in that playlist's own sequence.
//

static void cmd_export_playlists(const pdb_db_t *db, const rbx_paths_t *paths,
                                 const char *OUT_ARG, int CLEAN)
{
	char BASE[PATH_MAX_LEN];

	if (resolve_export_base(paths->root, OUT_ARG, BASE, sizeof BASE) != 0)
		return;

	char ROOTDIR[PATH_MAX_LEN];
	if (path_join(ROOTDIR, sizeof ROOTDIR, BASE, "playlists") != 0)
		return;

	if (mkdir_p(ROOTDIR) != 0) {
		fprintf(stderr, "export: cannot create '%s': %s\n",
		        ROOTDIR, strerror(errno));
		return;
	}

	//
	// With --clean, prompt once and apply the chosen action to every
	// playlist dir, rather than asking per-list. Prompt only if at least
	// one target dir already holds a prior export.
	//
	int CLEAN_ACTION = 0;

	if (CLEAN) {
		int ANY_EXISTING = 0;

		for (size_t i = 0; i < db->num_playlist_nodes && !ANY_EXISTING; i++) {
			const pdb_playlist_node_t *N = &db->playlist_nodes[i];

			if (N->is_folder)
				continue;

			char SAFE[PATH_MAX_LEN];
			char DESTDIR[PATH_MAX_LEN];

			sanitize_component(N->name, SAFE, sizeof SAFE);

			if (path_join(DESTDIR, sizeof DESTDIR, ROOTDIR, SAFE) != 0)
				continue;

			if (dir_has_seq_prefixed(DESTDIR))
				ANY_EXISTING = 1;
		}

		if (ANY_EXISTING) {
			CLEAN_ACTION = confirm_clean(ROOTDIR);

			if (CLEAN_ACTION == 'n') {
				printf("aborted.\n");
				return;
			}
		}
	}

	size_t COPIED = 0, SKIPPED = 0, FAILED = 0, LISTS = 0;

	printf("Exporting all playlists -> %s\n", ROOTDIR);
	print_bar();

	for (size_t i = 0; i < db->num_playlist_nodes; i++) {
		const pdb_playlist_node_t *N = &db->playlist_nodes[i];

		if (N->is_folder)
			continue;

		char SAFE[PATH_MAX_LEN];
		sanitize_component(N->name, SAFE, sizeof SAFE);

		char DESTDIR[PATH_MAX_LEN];
		if (path_join(DESTDIR, sizeof DESTDIR, ROOTDIR, SAFE) != 0)
			continue;

		printf("  [%u] %s\n", N->id, N->name ? N->name : "(unnamed)");

		export_one_playlist(db, paths->root, N->id, DESTDIR, 1,
		                    CLEAN_ACTION, &COPIED, &SKIPPED, &FAILED);
		LISTS++;
	}

	print_bar();
	printf("%zu playlist(s): copied %zu, skipped %zu, failed %zu\n",
	       LISTS, COPIED, SKIPPED, FAILED);
}

//
// Copy one track by id into DESTDIR (unprefixed, basename naming). Adds to the
// *_OUT accumulators. A missing id or a track without a file path counts as a
// failure but is not fatal.
//

static void export_track_by_id(const pdb_db_t *db, const char *ROOT,
                               uint32_t ID, const char *DESTDIR,
                               size_t *COPIED_OUT, size_t *SKIPPED_OUT,
                               size_t *FAILED_OUT)
{
	const pdb_track_t *T = pdb_find_track(db, ID);

	if (!T) {
		fprintf(stderr, "  skip: track %u not found\n", ID);
		(*FAILED_OUT)++;
		return;
	}

	if (!T->file_path || !T->file_path[0]) {
		fprintf(stderr, "  skip: track %u has no file path\n", ID);
		(*FAILED_OUT)++;
		return;
	}

	char SRC[PATH_MAX_LEN];
	char DST[PATH_MAX_LEN];

	build_src_path(ROOT, T->file_path, SRC, sizeof SRC);

	const char *LEAF = path_basename(T->file_path);

	if (path_join(DST, sizeof DST, DESTDIR, LEAF) != 0) {
		(*FAILED_OUT)++;
		return;
	}

	int RC = copy_file(SRC, DST);

	if (RC == 0 || RC == 1) {
		const pdb_artist_t *A = pdb_find_artist(db, T->artist_id);

		printf("  %s %5u | %s | %s -> %s\n",
		       RC == 1 ? "[skipped]" : "[copied] ",
		       T->id,
		       T->title ? T->title : "(no title)",
		       A && A->name ? A->name : "",
		       LEAF);
	}

	if (RC == 0)
		(*COPIED_OUT)++;
	else if (RC == 1)
		(*SKIPPED_OUT)++;
	else
		(*FAILED_OUT)++;
}

//
// Subcommand: export-track <id> [<id-end>] [--out <dir>]  (feature D)
//
// Copy a single track, or an inclusive range of track ids, flat into the
// output dir (default cwd) — no per-track subdir, unprefixed. The range is
// over track ids, not playlist positions; ids in the span that do not exist
// are reported and skipped rather than treated as fatal.
//

static void cmd_export_track(const pdb_db_t *db, const rbx_paths_t *paths,
                             uint32_t ID_START, uint32_t ID_END,
                             const char *OUT_ARG)
{
	char BASE[PATH_MAX_LEN];

	if (resolve_export_base(paths->root, OUT_ARG, BASE, sizeof BASE) != 0)
		return;

	if (mkdir_p(BASE) != 0) {
		fprintf(stderr, "export: cannot create '%s': %s\n",
		        BASE, strerror(errno));
		return;
	}

	size_t COPIED = 0, SKIPPED = 0, FAILED = 0;

	if (ID_START == ID_END)
		printf("Exporting track %u -> %s\n", ID_START, BASE);
	else
		printf("Exporting tracks %u..%u -> %s\n",
		       ID_START, ID_END, BASE);

	print_bar();

	for (uint32_t ID = ID_START; ID <= ID_END; ID++) {
		export_track_by_id(db, paths->root, ID, BASE,
		                   &COPIED, &SKIPPED, &FAILED);

		//
		// Guard against wraparound when ID_END is UINT32_MAX.
		//
		if (ID == UINT32_MAX)
			break;
	}

	print_bar();
	printf("copied %zu, skipped %zu, failed %zu\n", COPIED, SKIPPED, FAILED);
}

//
// Subcommand: export-cues [--out <dir>]
//
// Whole-library export of hot cues / memory cues to a CSV, one row per
// cue point, carrying enough track metadata (title/artist/path) to be
// human-readable and enough identity (id + file path) to be matched
// back up on import. Tracks with no cues are not written (nothing to
// restore for them).
//

#define CUES_CSV_HEADER \
	"TrackID,Title,Artist,FilePath,AnalyzePath,HotCue,TimeMs," \
	"IsLoop,LoopTimeMs,ColorId,ColorR,ColorG,ColorB,Comment\n"

static void export_track_cues_csv(FILE *out, const pdb_db_t *db,
                                  const rbx_paths_t *paths, const pdb_track_t *t,
                                  uint32_t *num_cues_out)
{
	*num_cues_out = 0;

	if (!t->analyze_path || !t->analyze_path[0])
		return;

	char anlz_path[PATH_MAX_LEN];
	build_anlz_path(paths, t->analyze_path, anlz_path, sizeof anlz_path);

	anlz_file_t *anlz = anlz_open(anlz_path);
	if (!anlz)
		return;

	/*
	 * .EXT (v2/extended), when present and non-empty, carries the same
	 * cues as .DAT plus color/comment — it's a superset, not an
	 * addition. Prefer it wholesale rather than appending, or every
	 * cue would be exported twice.
	 */
	char ext_path[PATH_MAX_LEN];
	if (build_ext_path(anlz_path, ext_path, sizeof ext_path) == 0) {
		anlz_file_t *ext = anlz_open(ext_path);
		if (ext && ext->num_cues > 0) {
			for (uint32_t i = 0; i < anlz->num_cues; i++)
				free(anlz->cues[i].comment);
			free(anlz->cues);
			anlz->cues     = ext->cues;
			anlz->num_cues = ext->num_cues;
			/* ownership of cues/comments moves to anlz; clear EXT's
			 * copies so anlz_free(ext) below doesn't free them too */
			ext->cues     = NULL;
			ext->num_cues = 0;
		}
		if (ext)
			anlz_free(ext);
	}

	const pdb_artist_t *artist = pdb_find_artist(db, t->artist_id);

	for (uint32_t i = 0; i < anlz->num_cues; i++) {
		const anlz_cue_t *c = &anlz->cues[i];

		fprintf(out, "%u,", t->id);
		csv_write_field(out, t->title);
		fputc(',', out);
		csv_write_field(out, artist ? artist->name : NULL);
		fputc(',', out);
		csv_write_field(out, t->file_path);
		fputc(',', out);
		csv_write_field(out, t->analyze_path);
		fprintf(out, ",%u,%u,%u,%u,%u,%u,%u,%u,",
		        c->hot_cue, c->time_ms, c->is_loop, c->loop_time_ms,
		        c->color_id, c->color_r, c->color_g, c->color_b);
		csv_write_field(out, c->comment);
		fputc('\n', out);
	}

	*num_cues_out = anlz->num_cues;
	anlz_free(anlz);
}

static void cmd_export_cues(const pdb_db_t *db, const rbx_paths_t *paths,
                            const char *OUT_ARG)
{
	char BASE[PATH_MAX_LEN], DEST[PATH_MAX_LEN];

	if (resolve_export_base(paths->root, OUT_ARG, BASE, sizeof BASE) != 0)
		return;

	if (mkdir_p(BASE) != 0) {
		fprintf(stderr, "export-cues: cannot create '%s': %s\n",
		        BASE, strerror(errno));
		return;
	}

	if (path_join(DEST, sizeof DEST, BASE, "cues.csv") != 0)
		return;

	FILE *out = fopen(DEST, "w");
	if (!out) {
		fprintf(stderr, "export-cues: cannot create '%s': %s\n",
		        DEST, strerror(errno));
		return;
	}

	fputs(CUES_CSV_HEADER, out);

	pdb_track_t *sorted = sorted_tracks(db);
	if (!sorted && db->num_tracks > 0) {
		fprintf(stderr, "error: out of memory\n");
		fclose(out);
		return;
	}

	size_t   TRACKS_WITH_CUES = 0;
	uint32_t TOTAL_CUES       = 0;

	for (size_t i = 0; i < db->num_tracks; i++) {
		uint32_t n = 0;
		export_track_cues_csv(out, db, paths, &sorted[i], &n);
		if (n > 0) {
			TRACKS_WITH_CUES++;
			TOTAL_CUES += n;
		}
	}

	free(sorted);
	fclose(out);

	printf("Exported %u cue points from %zu tracks -> %s\n",
	       TOTAL_CUES, TRACKS_WITH_CUES, DEST);
}

//
// Subcommand: import-cues <file>
//
// Reverse of export-cues: reads a cues.csv (as produced above, or hand
// edited in the same format) and writes each track's cues back into its
// ANLZ files via anlz_write_cues(). Tracks are matched primarily by
// TrackID; if that id doesn't exist in the current library, or its file
// path doesn't match, falls back to matching by FilePath. Unmatched
// tracks are reported and skipped rather than treated as fatal.
//
// Every write goes through anlz_write_cues()'s own self-check and
// automatic ".bak" backup (see anlz.h); this command does not bypass
// that safety net.
//

typedef struct {
	uint32_t    track_id;
	char        file_path[PATH_MAX_LEN];
	anlz_cue_t  cue;
} import_row_t;

static int cmp_import_row_track_id(const void *a, const void *b)
{
	const import_row_t *ra = (const import_row_t *)a;
	const import_row_t *rb = (const import_row_t *)b;
	if (ra->track_id < rb->track_id) return -1;
	if (ra->track_id > rb->track_id) return  1;
	return 0;
}

static int parse_import_row(char *line, import_row_t *row)
{
	char *fields[14];
	int   n = csv_parse_line(line, fields, 14);

	if (n != 14)
		return -1;

	memset(row, 0, sizeof *row);
	row->track_id = (uint32_t)strtoul(fields[0], NULL, 10);
	snprintf(row->file_path, sizeof row->file_path, "%s", fields[3]);

	row->cue.hot_cue      = (uint8_t)strtoul(fields[5], NULL, 10);
	row->cue.type         = row->cue.hot_cue ? ANLZ_CUE_HOT : ANLZ_CUE_MEMORY;
	row->cue.time_ms      = (uint32_t)strtoul(fields[6], NULL, 10);
	row->cue.is_loop      = (uint8_t)strtoul(fields[7], NULL, 10);
	row->cue.loop_time_ms = (uint32_t)strtoul(fields[8], NULL, 10);
	row->cue.color_id     = (uint8_t)strtoul(fields[9], NULL, 10);
	row->cue.color_r      = (uint8_t)strtoul(fields[10], NULL, 10);
	row->cue.color_g      = (uint8_t)strtoul(fields[11], NULL, 10);
	row->cue.color_b      = (uint8_t)strtoul(fields[12], NULL, 10);
	row->cue.comment      = fields[13][0] ? strdup(fields[13]) : NULL;

	return 0;
}

//
// Write GROUP[0..COUNT) (all cues for one track) to TRACK's .DAT and, if
// present, its .EXT. Returns 1 if at least one file was written, 0 if
// neither existed / neither write succeeded.
//

static int apply_cue_group(const rbx_paths_t *paths, const pdb_track_t *track,
                           const anlz_cue_t *group, uint32_t count)
{
	if (!track->analyze_path || !track->analyze_path[0]) {
		fprintf(stderr, "  track %u: no analysis path, skipped\n", track->id);
		return 0;
	}

	char dat_path[PATH_MAX_LEN];
	build_anlz_path(paths, track->analyze_path, dat_path, sizeof dat_path);

	if (!dat_path[0] || !path_exists(dat_path)) {
		fprintf(stderr, "  track %u: analysis file not found, skipped\n",
		        track->id);
		return 0;
	}

	int wrote_any = 0;

	if (anlz_write_cues(dat_path, group, count) == 0) {
		wrote_any = 1;
	} else {
		fprintf(stderr, "  track %u: failed writing '%s'\n",
		        track->id, dat_path);
	}

	char ext_path[PATH_MAX_LEN];
	if (build_ext_path(dat_path, ext_path, sizeof ext_path) == 0 &&
	    path_exists(ext_path)) {
		if (anlz_write_cues(ext_path, group, count) == 0) {
			wrote_any = 1;
		} else {
			fprintf(stderr, "  track %u: failed writing '%s'\n",
			        track->id, ext_path);
		}
	}

	return wrote_any;
}

static void cmd_import_cues(const pdb_db_t *db, const rbx_paths_t *paths,
                            const char *FILE_PATH)
{
	FILE *in = fopen(FILE_PATH, "r");
	if (!in) {
		fprintf(stderr, "import-cues: cannot open '%s': %s\n",
		        FILE_PATH, strerror(errno));
		return;
	}

	char header[512];
	if (!fgets(header, sizeof header, in) ||
	    strcmp(header, CUES_CSV_HEADER) != 0) {
		fprintf(stderr,
		        "import-cues: '%s' doesn't look like a cues.csv "
		        "(unexpected or missing header)\n", FILE_PATH);
		fclose(in);
		return;
	}

	import_row_t *rows = NULL;
	size_t        num_rows = 0, cap_rows = 0;
	char          line[8192];

	while (fgets(line, sizeof line, in)) {
		size_t len = strlen(line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
			line[--len] = '\0';
		if (len == 0)
			continue;

		if (num_rows >= cap_rows) {
			size_t new_cap = cap_rows ? cap_rows * 2 : 256;
			import_row_t *p = realloc(rows, new_cap * sizeof *p);
			if (!p) {
				fprintf(stderr, "import-cues: out of memory\n");
				break;
			}
			rows     = p;
			cap_rows = new_cap;
		}

		if (parse_import_row(line, &rows[num_rows]) != 0) {
			fprintf(stderr, "import-cues: skipping malformed line %zu\n",
			        num_rows + 2);
			continue;
		}

		num_rows++;
	}

	fclose(in);

	if (num_rows == 0) {
		fprintf(stderr, "import-cues: no cue rows found in '%s'\n", FILE_PATH);
		free(rows);
		return;
	}

	qsort(rows, num_rows, sizeof *rows, cmp_import_row_track_id);

	size_t TRACKS_UPDATED = 0, TRACKS_SKIPPED = 0;
	uint32_t CUES_WRITTEN = 0;

	printf("Importing cues from %s (%zu rows)\n", FILE_PATH, num_rows);
	print_bar();

	for (size_t i = 0; i < num_rows; ) {
		uint32_t id = rows[i].track_id;
		size_t   j  = i;
		while (j < num_rows && rows[j].track_id == id)
			j++;

		const pdb_track_t *track = pdb_find_track(db, id);

		if (track && strcmp(track->file_path ? track->file_path : "",
		                    rows[i].file_path) != 0)
			track = NULL;   /* id exists but points at a different file now */

		if (!track) {
			/* fall back to matching by file path */
			for (size_t k = 0; k < db->num_tracks; k++) {
				if (strcmp(db->tracks[k].file_path ? db->tracks[k].file_path : "",
				          rows[i].file_path) == 0) {
					track = &db->tracks[k];
					break;
				}
			}
		}

		if (!track) {
			fprintf(stderr, "  track %u (%s): no match in this library, skipped\n",
			        id, rows[i].file_path);
			TRACKS_SKIPPED++;
		} else {
			uint32_t count = (uint32_t)(j - i);
			anlz_cue_t *group = malloc(count * sizeof(anlz_cue_t));
			for (uint32_t k = 0; k < count; k++)
				group[k] = rows[i + k].cue;

			printf("  track %u | %s (%u cues)\n", track->id,
			       track->title ? track->title : "(no title)", count);

			if (apply_cue_group(paths, track, group, count)) {
				TRACKS_UPDATED++;
				CUES_WRITTEN += count;
			} else {
				TRACKS_SKIPPED++;
			}

			free(group);
		}

		i = j;
	}

	for (size_t i = 0; i < num_rows; i++)
		free(rows[i].cue.comment);
	free(rows);

	print_bar();
	printf("updated %zu tracks (%u cues), skipped %zu\n",
	       TRACKS_UPDATED, CUES_WRITTEN, TRACKS_SKIPPED);
}

//
// Subcommand: history
//

static void cmd_history(const pdb_db_t *db)
{
	printf("History playlists (%zu)\n", db->num_history_playlists);
	print_bar();

	for (size_t i = 0; i < db->num_history_playlists; i++) {
		const pdb_history_playlist_t *hp = &db->history_playlists[i];
		uint32_t count = 0;

		for (size_t j = 0; j < db->num_history_entries; j++) {
			if (db->history_entries[j].playlist_id == hp->id)
				count++;
		}

		printf("  %5u | %-35s | %u tracks\n",
		       hp->id,
		       hp->name ? hp->name : "(unnamed)",
		       count);
	}

	print_bar();
}

//
// Subcommand: search
//

static void cmd_search(const pdb_db_t *db, const char *term)
{
	printf("Search: \"%s\"\n", term);
	print_bar();
	print_track_header();

	size_t found = 0;

	for (size_t i = 0; i < db->num_tracks; i++) {
		const pdb_track_t  *t      = &db->tracks[i];
		const pdb_artist_t *artist = pdb_find_artist(db, t->artist_id);

		int match = 0;

		if (t->title && strcasestr(t->title, term))
			match = 1;
		if (artist && artist->name && strcasestr(artist->name, term))
			match = 1;

		if (match) {
			print_track_oneline(db, t);
			found++;
		}
	}

	print_bar();
	printf("%zu result(s)\n", found);
}

//
// Debug mode: raw PDB dump
//

static void debug_pdb(const char *path)
{
	pdb_db_t *db = pdb_open(path);

	if (!db) {
		fprintf(stderr, "error: failed to open PDB '%s'\n", path);
		return;
	}

	printf("DEBUG: PDB file %s\n", path);
	print_bar();
	printf("Page size      : %u\n", db->page_size);
	printf("Tables         : %u\n", db->num_tables);
	print_bar();
	printf("Tracks         : %zu\n", db->num_tracks);
	printf("Artists        : %zu\n", db->num_artists);
	printf("Albums         : %zu\n", db->num_albums);
	printf("Genres         : %zu\n", db->num_genres);
	printf("Labels         : %zu\n", db->num_labels);
	printf("Keys           : %zu\n", db->num_keys);
	printf("Colors         : %zu\n", db->num_colors);
	printf("Artworks       : %zu\n", db->num_artworks);
	printf("Playlist nodes : %zu\n", db->num_playlist_nodes);
	printf("Playlist ent.  : %zu\n", db->num_playlist_entries);
	printf("History pl.    : %zu\n", db->num_history_playlists);
	printf("History ent.   : %zu\n", db->num_history_entries);
	print_bar();

	/* dump raw page info for tracks table */
	printf("\nFile header raw bytes (first 64):\n  ");
	const uint8_t *fdata = db->data;
	uint32_t page_size = db->page_size;
	for (int i = 0; i < 64; i++) {
		printf("%02x ", fdata[i]);
		if ((i + 1) % 16 == 0) printf("\n  ");
	}
	printf("\n");
	
	printf("\nTable pointers (raw):\n");
	const uint8_t *tbl_base = fdata + 32;  /* sizeof(pdb_file_header_t) = 32 */
	
	for (uint32_t i = 0; i < db->num_tables && i < 20; i++) {
		const uint8_t *tp = tbl_base + i * 8;  /* 8 bytes per entry */
		uint32_t last_pg    = tp[0] | (tp[1] << 8) | (tp[2] << 16) | (tp[3] << 24);
		uint32_t first_pg   = tp[4] | (tp[5] << 8) | (tp[6] << 16) | (tp[7] << 24);
		
		const char *name = "?";
		switch (i) {  /* table index = table type */
			case 0: name = "TRACKS"; break;
			case 1: name = "GENRES"; break;
			case 2: name = "ARTISTS"; break;
			case 3: name = "ALBUMS"; break;
			case 4: name = "LABELS"; break;
			case 5: name = "KEYS"; break;
			case 6: name = "COLORS"; break;
			case 7: name = "PLAYLIST_TREE"; break;
			case 8: name = "PLAYLIST_ENTRY"; break;
			case 11: name = "HISTORY_PL"; break;
			case 12: name = "HISTORY_ENT"; break;
			case 13: name = "ARTWORK"; break;
			case 16: name = "COLUMNS"; break;
		}
		
		printf("  [%2u] %-15s first=%u last=%u\n", i, name, first_pg, last_pg);
	}
	
	printf("\nRaw page dump (tracks table, first data page):\n");
	
	/* table pointers: 8 bytes each = {last_page, first_page}, tracks = index 0 */
	const uint8_t *tbl_ptr = fdata + 0x20 + 0 * 8;
	uint32_t first_page = tbl_ptr[4] | (tbl_ptr[5] << 8) | 
	                      (tbl_ptr[6] << 16) | (tbl_ptr[7] << 24);
	
	printf("  tracks table first_page index: %u\n", first_page);
	
	/* Trace the full page chain */
	printf("\n  Track page chain:\n");
	uint32_t pg = first_page;
	int count = 0;
	while (pg && pg != 0xffffffff && count < 100) {
		if ((size_t)pg * page_size >= db->data_len) {
			printf("    page %u: OUT OF RANGE\n", pg);
			break;
		}
		const uint8_t *p = fdata + pg * page_size;
		uint32_t next = p[12] | (p[13] << 8) | (p[14] << 16) | (p[15] << 24);
		uint32_t type = p[8] | (p[9] << 8) | (p[10] << 16) | (p[11] << 24);
		uint8_t  flags = p[0x19];
		uint16_t nrows = p[page_size - 2] | (p[page_size - 1] << 8);
		printf("    page %u: type=%u flags=0x%02x nrows=%u next=%u\n",
		       pg, type, flags, nrows, next);
		pg = next;
		count++;
	}
	
	/* Dump page 2 row data specifically */
	printf("\n  Page 2 detailed:\n");
	const uint8_t *pg2 = fdata + 2 * page_size;
	uint16_t pg2_nrows = pg2[page_size - 2] | (pg2[page_size - 1] << 8);
	printf("    nrows from index: %u\n", pg2_nrows);
	printf("    last 16 bytes: ");
	for (int i = 16; i > 0; i--)
		printf("%02x ", pg2[page_size - i]);
	printf("\n");
	
	/* Get row 0 offset using our formula */
	if (pg2_nrows > 0) {
		/* row offsets: page_size - 4 - (nrows - 1 - i) * 2 */
		size_t slot0 = page_size - 4 - (pg2_nrows - 1) * 2;
		uint16_t row0_off = pg2[slot0] | (pg2[slot0 + 1] << 8);
		printf("    row0 slot at offset %zu: 0x%04x\n", slot0, row0_off);
		
		/* Dump from page header end (0x28) to see structure */
		printf("    data from 0x28 (after header):\n      ");
		for (int i = 0; i < 128; i++) {
			printf("%02x ", pg2[0x28 + i]);
			if ((i + 1) % 32 == 0) printf("\n      ");
		}
		printf("\n");
		
		/* Also dump what's at row0_off */
		if (row0_off > 0x28 && row0_off < page_size - 50) {
			printf("    row0 data at 0x%04x:\n      ", row0_off);
			for (int i = 0; i < 128; i++) {
				printf("%02x ", pg2[row0_off + i]);
				if ((i + 1) % 32 == 0) printf("\n      ");
			}
			printf("\n      ASCII: ");
			for (int i = 0; i < 128; i++) {
				uint8_t c = pg2[row0_off + i];
				printf("%c", (c >= 32 && c < 127) ? c : '.');
			}
			printf("\n");
		}
	}
	
	if (first_page > 0 && (size_t)first_page * page_size < db->data_len) {
		const uint8_t *page = fdata + first_page * page_size;
		
		printf("  page header bytes:\n    ");
		for (int i = 0; i < 40; i++)
			printf("%02x ", page[i]);
		printf("\n");
		
		/* parse page header manually */
		uint32_t page_idx = page[4] | (page[5] << 8) | (page[6] << 16) | (page[7] << 24);
		uint32_t tbl_type = page[8] | (page[9] << 8) | (page[10] << 16) | (page[11] << 24);
		uint32_t next_pg  = page[12] | (page[13] << 8) | (page[14] << 16) | (page[15] << 24);
		uint8_t  num_rows_small = page[0x18];
		uint8_t  page_flags = page[0x19];
		uint16_t num_rows_large = page[0x1e] | (page[0x1f] << 8);
		
		printf("  page_idx=%u tbl_type=%u next_pg=%u\n", page_idx, tbl_type, next_pg);
		printf("  num_rows_small=%u page_flags=0x%02x num_rows_large=%u\n",
		       num_rows_small, page_flags, num_rows_large);
		
		/* row index at end of page */
		printf("  last 32 bytes of page (row index area):\n    ");
		for (int i = 32; i > 0; i--)
			printf("%02x ", page[page_size - i]);
		printf("\n");
		
		/* dump last 16 bytes as uint16_t values */
		printf("  as uint16_t (from end): ");
		for (int i = 1; i <= 8; i++) {
			uint16_t v = page[page_size - i*2] | (page[page_size - i*2 + 1] << 8);
			printf("[-%d]=0x%04x ", i, v);
		}
		printf("\n");
		
		/* try different interpretations */
		uint16_t last1 = page[page_size - 2] | (page[page_size - 1] << 8);
		uint16_t last2 = page[page_size - 4] | (page[page_size - 3] << 8);
		uint16_t last3 = page[page_size - 6] | (page[page_size - 5] << 8);
		uint16_t last4 = page[page_size - 8] | (page[page_size - 7] << 8);
		
		printf("  interpretation A: presence=0x%04x row0_off=0x%04x row1_off=0x%04x\n",
		       last1, last2, last3);
		printf("  interpretation B: row_count=%u row0_off=0x%04x\n",
		       last1, last4);
		
		/* try offset 0x0268 */
		if (last4 > 0x28 && last4 < page_size - 100) {
			printf("  data at offset 0x%04x:\n    ", last4);
			for (int i = 0; i < 80; i++)
				printf("%02x ", page[last4 + i]);
			printf("\n    as ASCII: ");
			for (int i = 0; i < 80; i++) {
				uint8_t c = page[last4 + i];
				printf("%c", (c >= 32 && c < 127) ? c : '.');
			}
			printf("\n");
		}
	} else {
		printf("  ERROR: first_page=%u out of range (data_len=%zu, page_size=%u)\n",
		       first_page, db->data_len, page_size);
	}
	
	/* dump first few tracks with all fields */
	printf("\nFirst 5 tracks (parsed):\n");
	for (size_t i = 0; i < db->num_tracks && i < 5; i++) {
		const pdb_track_t *t = &db->tracks[i];
		print_bar();
		printf("Track[%zu]\n", i);
		printf("  id            = %u\n", t->id);
		printf("  title         = %s\n", t->title ? t->title : "(null)");
		printf("  artist        = %s\n", t->artist ? t->artist : "(null)");
		printf("  album         = %s\n", t->album ? t->album : "(null)");
		printf("  comment       = %s\n", t->comment ? t->comment : "(null)");
		printf("  file_path     = %s\n", t->file_path ? t->file_path : "(null)");
		printf("  analyze_path  = %s\n", t->analyze_path ? t->analyze_path : "(null)");
		printf("  artist_id     = %u\n", t->artist_id);
		printf("  album_id      = %u\n", t->album_id);
		printf("  genre_id      = %u\n", t->genre_id);
		printf("  label_id      = %u\n", t->label_id);
		printf("  key_id        = %u\n", t->key_id);
		printf("  color_id      = %u\n", t->color_id);
		printf("  artwork_id    = %u\n", t->artwork_id);
		printf("  sample_rate   = %u\n", t->sample_rate);
		printf("  duration_sec  = %u\n", t->duration_sec);
		printf("  bit_rate      = %u\n", t->bit_rate);
		printf("  bpm           = %u (%.2f)\n", t->bpm, (float)t->bpm / 100.0f);
		printf("  year          = %u\n", t->year);
		printf("  rating        = %u\n", t->rating);
		printf("  file_type     = %u (%s)\n", t->file_type, pdb_file_type_str(t->file_type));
	}

	pdb_free(db);
}

//
// Debug mode: raw ANLZ dump
//

static void debug_anlz(const char *path)
{
	anlz_file_t *anlz = anlz_open(path);

	if (!anlz)
		return;

	printf("DEBUG: ANLZ file %s\n", path);
	print_bar();
	printf("File size      : %zu bytes\n", anlz->data_len);
	printf("Track path     : %s\n", anlz->track_path ? anlz->track_path : "(null)");
	printf("Beat grid      : %u entries\n", anlz->num_beats);
	printf("Cue points     : %u entries\n", anlz->num_cues);
	printf("Waveform       : %s\n", anlz->waveform_preview ? "present" : "absent");
	print_bar();

	if (anlz->num_beats > 0) {
		printf("\nBeat grid (first 20 / last 5):\n");
		for (uint32_t i = 0; i < anlz->num_beats && i < 20; i++) {
			const anlz_beat_t *b = &anlz->beats[i];
			printf("  [%4u] bar_pos=%u  bpm=%.2f  time=%u ms\n",
			       i, b->beat_within_bar,
			       (float)b->tempo_bpm100 / 100.0f,
			       b->time_ms);
		}
		if (anlz->num_beats > 25) {
			printf("  ...\n");
			for (uint32_t i = anlz->num_beats - 5; i < anlz->num_beats; i++) {
				const anlz_beat_t *b = &anlz->beats[i];
				printf("  [%4u] bar_pos=%u  bpm=%.2f  time=%u ms\n",
				       i, b->beat_within_bar,
				       (float)b->tempo_bpm100 / 100.0f,
				       b->time_ms);
			}
		}
	}

	if (anlz->num_cues > 0) {
		printf("\nCue points:\n");
		for (uint32_t i = 0; i < anlz->num_cues; i++) {
			const anlz_cue_t *c = &anlz->cues[i];
			printf("  [%u] hot=%u type=%u time=%u is_loop=%u loop=%u color_id=%u rgb=(%u,%u,%u)",
			       i, c->hot_cue, c->type, c->time_ms, c->is_loop,
			       c->loop_time_ms, c->color_id,
			       c->color_r, c->color_g, c->color_b);
			if (c->comment)
				printf(" comment=\"%s\"", c->comment);
			printf("\n");
		}
	}

	if (anlz->waveform_preview) {
		printf("\nWaveform preview (first 40 cols):\n  ");
		for (int i = 0; i < 40; i++)
			printf("%02x ", anlz->waveform_preview->cols[i]);
		printf("...\n");
	}

	print_bar();
	anlz_free(anlz);
}

//
// Subcommand: play track
//

static void cmd_play(const pdb_db_t *db, const rbx_paths_t *paths, uint32_t track_id)
{
	const pdb_track_t *track = pdb_find_track(db, track_id);

	if (!track) {
		fprintf(stderr, "error: track %u not found\n", track_id);
		return;
	}

	const pdb_artist_t *artist = pdb_find_artist(db, track->artist_id);

	printf("Track #%u\n", track_id);
	printf("Title:  %s\n", track->title ? track->title : "(untitled)");
	printf("Artist: %s\n", artist && artist->name ? artist->name : "(unknown)");
	printf("BPM:    %.2f\n", (float)track->bpm / 100.0f);
	print_bar();

	pdb_play_track(paths->root, track);
}

//
// Subcommand: settings — dump all *SETTING.DAT files from PIONEER/
//

static void cmd_settings(const rbx_paths_t *paths)
{
	if (!paths->setting_root[0]) {
		fprintf(stderr, "settings: no settings directory found under '%s'\n",
		        paths->root);
		return;
	}

	static const char * const SETTING_FILES[] = {
		"/MYSETTING.DAT",
		"/MYSETTING2.DAT",
		"/DJMMYSETTING.DAT",
		"/DEVSETTING.DAT",
		NULL
	};

	int found = 0;

	for (const char * const *name = SETTING_FILES; *name; name++) {
		char path[PATH_MAX_LEN];

		snprintf(path, sizeof path, "%s%s",
		         paths->setting_root, *name);

		setting_t *s = setting_open(path);

		if (!s)
			continue;

		found++;
		print_bar();
		setting_dump(s);
		setting_free(s);
	}

	if (!found) {
		fprintf(stderr, "settings: no *SETTING.DAT files found in '%s'\n",
		        paths->setting_root);
	} else {
		print_bar();
	}
}

//
// Scan an argv slice [START, END) for the shared export options:
//   --out <dir>   sets *OUT_P to <dir>
//   --clean       sets *CLEAN_P to 1
// Unknown tokens are ignored here (positional args are handled by the caller
// before this is invoked). Returns 0 on success, -1 if --out is given without
// a following directory.
//

static int parse_export_opts(int argc, char *argv[], int START, int END,
                             const char **OUT_P, int *CLEAN_P)
{
	for (int i = START; i < END && i < argc; i++) {
		if (strcmp(argv[i], "--clean") == 0) {
			*CLEAN_P = 1;
		} else if (strcmp(argv[i], "--out") == 0) {
			if (i + 1 >= END || i + 1 >= argc) {
				fprintf(stderr, "export: --out requires a directory\n");
				return -1;
			}
			*OUT_P = argv[++i];
		}
	}

	return 0;
}

//
// Usage
//

static void usage(const char *prog)
{
	fprintf(stderr,
	        "usage: %s <usb-root> [command] [args...]\n"
	        "\n"
	        "Commands:\n"
	        "  (none)                  library summary\n"
	        "  tracks                  list all tracks\n"
	        "  playlists               list all playlists\n"
	        "  playlist <name|id>      show playlist contents\n"
	        "  track <id>              show track details + analysis\n"
	        "  history                 list history playlists\n"
	        "  search <term>           search tracks by title/artist\n"
	        "  play <id>               play track with mplayer\n"
	        "  settings                dump player and mixer settings\n"
	        "  export <name|id> [--out <dir>] [--clean]\n"
	        "                          copy a playlist's tracks, prefixed\n"
	        "                          NNN_ in playlist order, into\n"
	        "                          <dir>/<playlist>/ (dir defaults to cwd)\n"
	        "                          --clean: prompt to wipe an old export\n"
	        "  export-tracks [--out <dir>]\n"
	        "                          copy every track into <dir>/tracks/,\n"
	        "                          named <stem>_<id>.<ext> (id is unique)\n"
	        "  export-playlists [--out <dir>] [--clean]\n"
	        "                          copy every playlist into\n"
	        "                          <dir>/playlists/<name>/ (prefixed)\n"
	        "  export-track <id> [<id-end>] [--out <dir>]\n"
	        "                          copy one track, or an inclusive id\n"
	        "                          range, flat into <dir> (default cwd)\n"
	        "  export-cues [--out <dir>]\n"
	        "                          write every track's hot/memory cues\n"
	        "                          (with title/artist/path) to\n"
	        "                          <dir>/cues.csv (dir defaults to cwd)\n"
	        "  import-cues <file>      write cues from a cues.csv back into\n"
	        "                          the matching tracks' analysis files;\n"
	        "                          each write keeps a '.bak' of the\n"
	        "                          original before replacing it\n"
	        "\n"
	        "Debug mode (raw file inspection):\n"
	        "  %s --debug pdb <file>   dump raw PDB file\n"
	        "  %s --debug anlz <file>  dump raw ANLZ file\n"
	        "\n"
	        "Example:\n"
	        "  %s /run/media/roeland/MIXXX/\n"
	        "  %s /run/media/roeland/MIXXX/ track 42\n"
	        "  %s /run/media/roeland/MIXXX/ play 42\n",
	        prog, prog, prog, prog, prog, prog);
}

//
// Entry point
//

int main(int argc, char *argv[])
{
	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}

	/* debug mode */
	if (strcmp(argv[1], "--debug") == 0) {
		if (argc < 4) {
			usage(argv[0]);
			return 1;
		}

		if (strcmp(argv[2], "pdb") == 0) {
			debug_pdb(argv[3]);
			return 0;
		}

		if (strcmp(argv[2], "anlz") == 0) {
			debug_anlz(argv[3]);
			return 0;
		}

		fprintf(stderr, "unknown debug type '%s'\n", argv[2]);
		return 1;
	}

	/* normal mode: discover paths from USB root */
	rbx_paths_t paths;

	static const char * const SUBCMDS[] = {
		"tracks", "playlists", "playlist", "track",
		"history", "search", "play", "settings",
		"export", "export-tracks", "export-playlists", "export-track",
		"export-cues", "import-cues", NULL
	};

	/*
	 * If argv[1] is a known subcommand, or the supplied path does not
	 * exist, try to find a matching USB volume under /run/media/$USER/.
	 * A candidate is accepted when it contains at least one of the known
	 * PDB paths.
	 *
	 * The subcommand check prevents a bare subcommand name (e.g. "tracks")
	 * from being mistaken for a filesystem path when a same-named entry
	 * happens to exist in the current working directory.
	 */
	const char *usb_root = argv[1];
	char        auto_root[PATH_MAX_LEN] = "";

	int argv1_is_subcmd = 0;
	for (const char * const *s = SUBCMDS; *s; s++) {
		if (strcmp(argv[1], *s) == 0) {
			argv1_is_subcmd = 1;
			break;
		}
	}

	if (argv1_is_subcmd || !path_exists(usb_root)) {
		const char *user = getenv("USER");

		if (user && *user) {
			char media_base[PATH_MAX_LEN];
			snprintf(media_base, sizeof media_base, "/run/media/%s", user);

			DIR *dh = opendir(media_base);
			if (dh) {
				const char *pdb_candidates[] = {
					"/PIONEER/rekordbox/export.pdb",
					"/Contents/Pioneer/rekordbox/export.pdb",
					"/PIONEER/USBEXPORT/export.pdb",
					NULL
				};

				struct dirent *de;
				while ((de = readdir(dh)) != NULL && auto_root[0] == '\0') {
					if (de->d_name[0] == '.')
						continue;

					for (const char **p = pdb_candidates; *p; p++) {
						char probe[PATH_MAX_LEN];
						int  n = snprintf(probe, sizeof probe, "%s/%s%s",
						                  media_base, de->d_name, *p);
						if (n <= 0 || (size_t)n >= sizeof probe)
							continue;
						if (path_exists(probe)) {
							n = snprintf(auto_root, sizeof auto_root,
							             "%s/%s", media_base, de->d_name);
							if (n <= 0 || (size_t)n >= sizeof auto_root)
								auto_root[0] = '\0';
							break;
						}
					}
				}
				closedir(dh);
			}
		}

		if (auto_root[0] != '\0') {
			fprintf(stderr, "note: using USB volume %s\n", auto_root);
			usb_root = auto_root;
		}
	}

	if (discover_paths(usb_root, &paths) != 0)
		return 1;

	pdb_db_t *db = pdb_open(paths.pdb_path);

	if (!db) {
		fprintf(stderr, "error: failed to open database '%s'\n", paths.pdb_path);
		return 1;
	}

	/*
	 * If auto-discovery resolved the USB root and argv[1] matches a known
	 * subcommand, treat argv[1] as the subcommand (USB root was implicit).
	 * Otherwise argv[1] is the explicit USB root and argv[2] is the subcmd.
	 *
	 * argv1_is_subcmd was already determined above during auto-discovery
	 * gating; reuse it here without re-evaluating.
	 */

	const char *subcmd;
	int         arg3_idx;   /* index of the first argument after subcmd */

	if (argv1_is_subcmd) {
		subcmd   = argv[1];
		arg3_idx = 2;
	} else {
		subcmd   = argc > 2 ? argv[2] : NULL;
		arg3_idx = 3;
	}

	if (!subcmd) {
		cmd_summary(db, &paths);
	} else if (strcmp(subcmd, "tracks") == 0) {
		if (argc > arg3_idx && strcmp(argv[arg3_idx], "--csv") == 0) {
			cmd_tracks_csv(db);
		} else {
			cmd_tracks(db);
		}
	} else if (strcmp(subcmd, "playlists") == 0) {
		cmd_playlists(db);
	} else if (strcmp(subcmd, "playlist") == 0) {
		if (argc <= arg3_idx) {
			fprintf(stderr, "playlist: missing name or id\n");
		} else {
			cmd_playlist(db, &paths, argv[arg3_idx]);
		}
	} else if (strcmp(subcmd, "track") == 0) {
		if (argc <= arg3_idx) {
			fprintf(stderr, "track: missing id\n");
		} else {
			char   *end;
			long    v = strtol(argv[arg3_idx], &end, 10);
			if (*end != '\0' || v <= 0) {
				fprintf(stderr, "error: invalid track id '%s'\n", argv[arg3_idx]);
			} else {
				cmd_track(db, &paths, (uint32_t)v);
			}
		}
	} else if (strcmp(subcmd, "history") == 0) {
		cmd_history(db);
	} else if (strcmp(subcmd, "search") == 0) {
		if (argc <= arg3_idx) {
			fprintf(stderr, "search: missing term\n");
		} else {
			cmd_search(db, argv[arg3_idx]);
		}
	} else if (strcmp(subcmd, "play") == 0) {
		if (argc <= arg3_idx) {
			fprintf(stderr, "play: missing track id\n");
		} else {
			char   *end;
			long    v = strtol(argv[arg3_idx], &end, 10);
			if (*end != '\0' || v <= 0) {
				fprintf(stderr, "error: invalid track id '%s'\n", argv[arg3_idx]);
			} else {
				cmd_play(db, &paths, (uint32_t)v);
			}
		}
	} else if (strcmp(subcmd, "settings") == 0) {
		cmd_settings(&paths);
	} else if (strcmp(subcmd, "export") == 0) {
		if (argc <= arg3_idx) {
			fprintf(stderr, "export: missing playlist name or id\n");
		} else {
			const char *NAME  = argv[arg3_idx];
			const char *OUT   = NULL;
			int         CLEAN = 0;
			//
			// Options (--out <dir>, --clean) follow the name in
			// any order.
			//
			if (parse_export_opts(argc, argv, arg3_idx + 1, argc,
			                      &OUT, &CLEAN) == 0)
				cmd_export_playlist(db, &paths, NAME, OUT, CLEAN);
		}
	} else if (strcmp(subcmd, "export-tracks") == 0) {
		const char *OUT   = NULL;
		int         CLEAN = 0;   /* --clean is a no-op for flat dump */
		(void)CLEAN;
		if (parse_export_opts(argc, argv, arg3_idx, argc,
		                      &OUT, &CLEAN) == 0)
			cmd_export_tracks(db, &paths, OUT);
	} else if (strcmp(subcmd, "export-playlists") == 0) {
		const char *OUT   = NULL;
		int         CLEAN = 0;
		if (parse_export_opts(argc, argv, arg3_idx, argc,
		                      &OUT, &CLEAN) == 0)
			cmd_export_playlists(db, &paths, OUT, CLEAN);
	} else if (strcmp(subcmd, "export-track") == 0) {
		//
		// Forms:
		//   export-track <id>
		//   export-track <id> --out <dir>
		//   export-track <id-start> <id-end>
		//   export-track <id-start> <id-end> --out <dir>
		//
		if (argc <= arg3_idx) {
			fprintf(stderr, "export-track: missing track id\n");
		} else {
			char       *end;
			long        v1 = strtol(argv[arg3_idx], &end, 10);
			int         ok = (*end == '\0' && v1 > 0);
			long        v2 = v1;
			const char *OUT = NULL;
			int         next = arg3_idx + 1;

			if (ok && argc > next && strcmp(argv[next], "--out") != 0) {
				//
				// A second bare number: range end.
				//
				v2 = strtol(argv[next], &end, 10);
				if (*end != '\0' || v2 <= 0)
					ok = 0;
				next++;
			}

			if (ok && argc > next + 1 &&
			    strcmp(argv[next], "--out") == 0)
				OUT = argv[next + 1];

			if (!ok) {
				fprintf(stderr,
				        "error: invalid track id/range\n"
				        "usage: export-track <id> [<id-end>] [--out <dir>]\n");
			} else if (v2 < v1) {
				fprintf(stderr,
				        "error: range end %ld is before start %ld\n",
				        v2, v1);
			} else {
				cmd_export_track(db, &paths,
				                 (uint32_t)v1, (uint32_t)v2, OUT);
			}
		}
	} else if (strcmp(subcmd, "export-cues") == 0) {
		const char *OUT   = NULL;
		int         CLEAN = 0;   /* unused by cmd_export_cues, kept for parse_export_opts */

		if (parse_export_opts(argc, argv, arg3_idx, argc, &OUT, &CLEAN) == 0)
			cmd_export_cues(db, &paths, OUT);
	} else if (strcmp(subcmd, "import-cues") == 0) {
		if (argc <= arg3_idx) {
			fprintf(stderr,
			        "import-cues: missing file\n"
			        "usage: import-cues <cues.csv>\n");
		} else {
			cmd_import_cues(db, &paths, argv[arg3_idx]);
		}
	} else {
		fprintf(stderr, "unknown command '%s'\n", subcmd);
		pdb_free(db);
		return 1;
	}

	pdb_free(db);
	return 0;
}
