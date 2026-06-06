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

#include "../include/pdb.h"
#include "../include/anlz.h"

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
} rbx_paths_t;

//
// Forward declarations of helper functions from original file
//

static int path_exists(const char *path);
static int discover_paths(const char *root, rbx_paths_t *paths);
static void build_anlz_path(const rbx_paths_t *paths, const char *analyze_path, char *out, size_t outlen);
static void print_bar(void);
static void print_utf8_col(const char *s, int width);
static void print_track_oneline(const pdb_db_t *db, const pdb_track_t *t);
static void print_track_header(void);

//
// Subcommand: play track
//

static void cmd_play(const pdb_db_t *DB, const rbx_paths_t *PATHS, uint32_t TRACK_ID)
{
	const pdb_track_t *TRACK = pdb_find_track(DB, TRACK_ID);

	if (!TRACK) {
		fprintf(stderr, "error: track %u not found\n", TRACK_ID);
		return;
	}

	const pdb_artist_t *ARTIST = pdb_find_artist(DB, TRACK->artist_id);

	printf("Track #%u\n", TRACK_ID);
	printf("Title:  %s\n", TRACK->title ? TRACK->title : "(untitled)");
	printf("Artist: %s\n", ARTIST && ARTIST->name ? ARTIST->name : "(unknown)");
	printf("BPM:    %.2f\n", (float)TRACK->bpm / 100.0f);
	print_bar();

	pdb_play_track(PATHS->root, TRACK);
}

//
// Usage
//

static void usage(const char *PROG)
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
	        "\n"
	        "Debug mode (raw file inspection):\n"
	        "  %s --debug pdb <file>   dump raw PDB file\n"
	        "  %s --debug anlz <file>  dump raw ANLZ file\n"
	        "\n"
	        "Example:\n"
	        "  %s /run/media/roeland/MIXXX/\n"
	        "  %s /run/media/roeland/MIXXX/ track 42\n"
	        "  %s /run/media/roeland/MIXXX/ play 42\n",
	        PROG, PROG, PROG, PROG, PROG, PROG);
}

//
// Main entry point (partial implementation showing play command integration)
//

/*
 * NOTE: This is a minimal implementation showing only the play command.
 * The full rbxread.c file would include all original subcommands.
 * Link this with the complete pdb.c and anlz.c implementations.
 *
 * In main(), add this case after existing subcommands:
 *
 *     } else if (strcmp(subcmd, "play") == 0) {
 *         if (argc < 4) {
 *             fprintf(stderr, "play: missing track id\n");
 *         } else {
 *             cmd_play(db, &paths, (uint32_t)strtoul(argv[3], NULL, 10));
 *         }
 *
 */

//
// Stub implementations (use originals from rbxread.c)
//

static int path_exists(const char *PATH)
{
	struct stat ST;
	return stat(PATH, &ST) == 0;
}

static int discover_paths(const char *ROOT, rbx_paths_t *PATHS)
{
	size_t ROOTLEN = strlen(ROOT);

	if (ROOTLEN == 0 || ROOTLEN > PATH_MAX_LEN - 64)
		return -1;

	memcpy(PATHS->root, ROOT, ROOTLEN + 1);

	if (PATHS->root[ROOTLEN - 1] == '/')
		PATHS->root[--ROOTLEN] = '\0';

	const char *PDB_CANDIDATES[] = {
		"/PIONEER/rekordbox/export.pdb",
		"/Contents/Pioneer/rekordbox/export.pdb",
		"/PIONEER/USBEXPORT/export.pdb",
		NULL
	};

	PATHS->pdb_path[0] = '\0';

	for (const char **P = PDB_CANDIDATES; *P; P++) {
		size_t SLEN = strlen(*P);
		memcpy(PATHS->pdb_path, PATHS->root, ROOTLEN);
		memcpy(PATHS->pdb_path + ROOTLEN, *P, SLEN + 1);

		if (path_exists(PATHS->pdb_path))
			break;

		PATHS->pdb_path[0] = '\0';
	}

	if (PATHS->pdb_path[0] == '\0') {
		fprintf(stderr, "error: cannot find export.pdb under '%s'\n", ROOT);
		fprintf(stderr, "       expected: PIONEER/rekordbox/export.pdb\n");
		return -1;
	}

	const char *ANLZ_CANDIDATES[] = {
		"/PIONEER/USBANLZ",
		"/Contents/Pioneer/USBANLZ",
		NULL
	};

	PATHS->anlz_root[0] = '\0';

	for (const char **P = ANLZ_CANDIDATES; *P; P++) {
		size_t SLEN = strlen(*P);
		memcpy(PATHS->anlz_root, PATHS->root, ROOTLEN);
		memcpy(PATHS->anlz_root + ROOTLEN, *P, SLEN + 1);

		if (path_exists(PATHS->anlz_root))
			break;

		PATHS->anlz_root[0] = '\0';
	}

	return 0;
}

static void build_anlz_path(const rbx_paths_t *PATHS, const char *ANALYZE_PATH,
                            char *OUT, size_t OUTLEN)
{
	OUT[0] = '\0';

	if (!ANALYZE_PATH || ANALYZE_PATH[0] == '\0')
		return;

	snprintf(OUT, OUTLEN, "%s%s", PATHS->root, ANALYZE_PATH);

	if (!path_exists(OUT)) {
		size_t LEN = strlen(OUT);

		if (LEN + 4 < OUTLEN) {
			strcpy(OUT + LEN, ".DAT");

			if (!path_exists(OUT))
				OUT[LEN] = '\0';
		}
	}
}

static void print_bar(void)
{
	printf("--------------------------------------------------------------------------------------------------------------------------------------------------------------------------\n");
}

static int utf8_col_width(const char *S, int MAX_COLS, int *OUT_BYTES)
{
	int COLS  = 0;
	int BYTES = 0;

	while (*S) {
		unsigned char C = (unsigned char)*S;

		if ((C & 0xC0) == 0x80) {
			BYTES++;
			S++;
			continue;
		}

		if (COLS >= MAX_COLS)
			break;

		COLS++;
		BYTES++;
		S++;
	}

	*OUT_BYTES = BYTES;
	return COLS;
}

static void print_utf8_col(const char *S, int WIDTH)
{
	if (!S)
		S = "";

	int BYTE_LEN;
	int COLS = utf8_col_width(S, WIDTH, &BYTE_LEN);

	fwrite(S, 1, (size_t)BYTE_LEN, stdout);

	for (int I = COLS; I < WIDTH; I++)
		putchar(' ');
}

static void print_track_oneline(const pdb_db_t *DB, const pdb_track_t *T)
{
	const pdb_artist_t *ARTIST = pdb_find_artist(DB, T->artist_id);
	const pdb_album_t  *ALBUM  = pdb_find_album(DB, T->album_id);
	const pdb_genre_t  *GENRE  = pdb_find_genre(DB, T->genre_id);
	const pdb_label_t  *LABEL  = pdb_find_label(DB, T->label_id);
	const pdb_key_t    *KEY    = pdb_find_key(DB, T->key_id);

	printf("  %5u | ", T->id);
	print_utf8_col(T->title ? T->title : "(no title)",            40);
	printf(" | ");
	print_utf8_col(ARTIST && ARTIST->name ? ARTIST->name : "",    25);
	printf(" | ");
	print_utf8_col(ALBUM && ALBUM->name ? ALBUM->name : "",       20);
	printf(" | ");
	print_utf8_col(GENRE && GENRE->name ? GENRE->name : "",       15);
	printf(" | %3u:%02u | %6.2f | ",
	       T->duration_sec / 60, T->duration_sec % 60,
	       (float)T->bpm / 100.0f);
	print_utf8_col(LABEL && LABEL->name ? LABEL->name : "",       15);
	printf(" | %4u | ", T->year);
	print_utf8_col(KEY && KEY->name ? KEY->name : "",              5);
	putchar('\n');
}

static void print_track_header(void)
{
	printf("     ID | %-40s | %-25s | %-20s | %-15s |  Time  |    BPM | %-15s | Year | %-5s\n",
	       "Title", "Artist", "Album", "Genre", "Label", "Key");
	print_bar();
}
