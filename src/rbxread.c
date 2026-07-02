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
			/* also load .EXT for additional cues */
			char ext_path[PATH_MAX_LEN];
			snprintf(ext_path, sizeof ext_path, "%s", anlz_path);
			char *dot = strrchr(ext_path, '.');
			/* Need room for ".EXT" + NUL in place; the extension is
			 * derived from an untrusted DB path, so verify the swap
			 * cannot run off the end of the buffer. */
			if (dot && (size_t)(dot - ext_path) + 5 <= sizeof ext_path) {
				memcpy(dot, ".EXT", 5);
				anlz_file_t *ext = anlz_open(ext_path);
				if (ext && ext->num_cues > 0) {
					anlz_cue_t *merged = realloc(anlz->cues,
					    (anlz->num_cues + ext->num_cues) * sizeof(anlz_cue_t));
					if (merged) {
						anlz->cues = merged;
						memcpy(anlz->cues + anlz->num_cues,
						       ext->cues,
						       ext->num_cues * sizeof(anlz_cue_t));
						anlz->num_cues += ext->num_cues;
					}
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

					if (c->loop_time_ms != 0xffffffff)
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
			printf("  [%u] hot=%u type=%u time=%u loop=%u rgb=(%u,%u,%u)",
			       i, c->hot_cue, c->type, c->time_ms, c->loop_time_ms,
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
		"history", "search", "play", "settings", NULL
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
	} else {
		fprintf(stderr, "unknown command '%s'\n", subcmd);
		pdb_free(db);
		return 1;
	}

	pdb_free(db);
	return 0;
}
