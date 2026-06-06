/*
 * rbxread.c — read-only Pioneer rekordbox USB library inspector
 *
 * Usage:
 *   rbxread <export.pdb>              dump full library summary
 *   rbxread <export.pdb> playlists    list all playlists
 *   rbxread <export.pdb> tracks       list all tracks
 *   rbxread <export.pdb> playlist <name-or-id>   list tracks in playlist
 *   rbxread <export.pdb> track <id>   show single track details
 *   rbxread <export.pdb> history      list history playlists
 *   rbxread <export.pdb> anlz <anlz.dat>   dump ANLZ analysis file
 */

#include "pdb.h"
#include "anlz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//
// Display helpers
//

static void print_bar(void)
{
	printf("────────────────────────────────────────────────────────────────\n");
}

static void print_track(const pdb_db_t *db, const pdb_track_t *t)
{
	const pdb_artist_t *artist = pdb_find_artist(db, t->artist_id);
	const pdb_album_t  *album  = pdb_find_album(db, t->album_id);

	printf("  [%5u]  %-40s  %s / %s\n",
	       t->id,
	       t->title  ? t->title  : "(no title)",
	       artist && artist->name ? artist->name : "(no artist)",
	       album  && album->name  ? album->name  : "(no album)");
}

//
// Subcommand: full summary
//

static void cmd_summary(const pdb_db_t *db)
{
	printf("rekordbox library summary\n");
	print_bar();
	printf("  Tracks           : %zu\n", db->num_tracks);
	printf("  Artists          : %zu\n", db->num_artists);
	printf("  Albums           : %zu\n", db->num_albums);
	printf("  Genres           : %zu\n", db->num_genres);
	printf("  Labels           : %zu\n", db->num_labels);
	printf("  Keys             : %zu\n", db->num_keys);
	printf("  Artworks         : %zu\n", db->num_artworks);
	printf("  Playlist nodes   : %zu\n", db->num_playlist_nodes);
	printf("  Playlist entries : %zu\n", db->num_playlist_entries);
	printf("  History entries  : %zu\n", db->num_history_entries);
	print_bar();
}

//
// Subcommand: list playlists
//

static int print_playlist_node(const pdb_playlist_node_t *node, void *userdata)
{
	(void)userdata;
	printf("  [%5u]  parent=%-5u  %s\n",
	       node->id, node->parent_id,
	       node->name ? node->name : "(unnamed)");
	return 0;
}

static void cmd_playlists(const pdb_db_t *db)
{
	printf("Playlists\n");
	print_bar();
	pdb_walk_playlists(db, print_playlist_node, NULL);
	print_bar();
}

//
// Subcommand: list all tracks
//

static void cmd_tracks(const pdb_db_t *db)
{
	printf("Tracks\n");
	print_bar();

	for (size_t i = 0; i < db->num_tracks; i++)
		print_track(db, &db->tracks[i]);

	print_bar();
}

//
// Subcommand: show single track
//

static void cmd_track(const pdb_db_t *db, uint32_t id)
{
	const pdb_track_t *t = pdb_find_track(db, id);

	if (!t) {
		fprintf(stderr, "track %u not found\n", id);
		return;
	}

	const pdb_artist_t  *artist = pdb_find_artist(db, t->artist_id);
	const pdb_album_t   *album  = pdb_find_album(db, t->album_id);
	const pdb_artwork_t *art    = pdb_find_artwork(db, t->artwork_id);

	print_bar();
	printf("  Track ID      : %u\n",    t->id);
	printf("  Title         : %s\n",    t->title  ? t->title  : "");
	printf("  Artist        : %s\n",    artist && artist->name ? artist->name : "");
	printf("  Album         : %s\n",    album  && album->name  ? album->name  : "");
	printf("  Comment       : %s\n",    t->comment ? t->comment : "");
	printf("  Duration      : %u:%02u\n",
	       t->duration_sec / 60, t->duration_sec % 60);
	printf("  BPM           : %.2f\n",  (float)t->bpm / 100.0f);
	printf("  Sample rate   : %u Hz\n", t->sample_rate);
	printf("  Bit rate      : %u kbps\n", t->bit_rate);
	printf("  Format        : %s\n",    pdb_file_type_str(t->file_type));
	printf("  Year          : %u\n",    t->year);
	printf("  Rating        : %u/5\n",  t->rating);
	printf("  File path     : %s\n",    t->file_path    ? t->file_path    : "");
	printf("  Analyze path  : %s\n",    t->analyze_path ? t->analyze_path : "");

	if (art && art->path)
		printf("  Artwork path  : %s\n", art->path);

	print_bar();
}

//
// Subcommand: show tracks in a playlist
//

typedef struct {
	const pdb_db_t *db;
	uint32_t        n;
} playlist_track_ctx_t;

static int print_playlist_track(const pdb_track_t *t, uint32_t idx, void *userdata)
{
	playlist_track_ctx_t *ctx = (playlist_track_ctx_t *)userdata;

	printf("  %3u. ", idx);
	print_track(ctx->db, t);
	ctx->n++;
	return 0;
}

static void cmd_playlist(const pdb_db_t *db, const char *name_or_id)
{
	/* find playlist node by name or id */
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

		if (n->name && strcmp(n->name, name_or_id) == 0) {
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
	playlist_track_ctx_t ctx = { db, 0 };
	pdb_walk_playlist_tracks(db, target_id, print_playlist_track, &ctx);
	print_bar();
	printf("  %u track(s)\n", ctx.n);
}

//
// Subcommand: history playlists
//

static void cmd_history(const pdb_db_t *db)
{
	printf("History playlists\n");
	print_bar();

	for (size_t i = 0; i < db->num_history_playlists; i++) {
		const pdb_history_playlist_t *hp = &db->history_playlists[i];
		uint32_t count = 0;

		for (size_t j = 0; j < db->num_history_entries; j++) {
			if (db->history_entries[j].playlist_id == hp->id)
				count++;
		}

		printf("  [%5u]  %-30s  %u track(s)\n",
		       hp->id,
		       hp->name ? hp->name : "(unnamed)",
		       count);
	}

	print_bar();
}

//
// Subcommand: dump ANLZ file
//

static void cmd_anlz(const char *anlz_path)
{
	anlz_file_t *anlz = anlz_open(anlz_path);

	if (!anlz)
		return;

	print_bar();
	printf("ANLZ: %s\n", anlz_path);

	if (anlz->track_path)
		printf("  Track path : %s\n", anlz->track_path);

	printf("  Beats      : %u\n", anlz->num_beats);

	if (anlz->num_beats > 0) {
		printf("  First beat : %u ms  (BPM %.2f)\n",
		       anlz->beats[0].time_ms,
		       (float)anlz->beats[0].tempo_bpm100 / 100.0f);
		printf("  Last beat  : %u ms\n",
		       anlz->beats[anlz->num_beats - 1].time_ms);
	}

	printf("  Cue points : %u\n", anlz->num_cues);

	for (uint32_t i = 0; i < anlz->num_cues; i++) {
		const anlz_cue_t *c = &anlz->cues[i];
		const char *type    = (c->type == ANLZ_CUE_HOT) ? "HOT" : "MEM";
		char        slot    = c->hot_cue ? ('A' + c->hot_cue - 1) : '-';

		printf("    [%s %c]  %7u ms", type, slot, c->time_ms);

		if (c->loop_time_ms != 0xffffffff)
			printf("  →  %7u ms (loop)", c->loop_time_ms);

		if (c->comment && c->comment[0])
			printf("  \"%s\"", c->comment);

		printf("\n");
	}

	printf("  Waveform   : %s\n",
	       anlz->waveform_preview ? "present" : "not present");

	print_bar();
	anlz_free(anlz);
}

//
// Entry point
//

int main(int argc, char *argv[])
{
	if (argc < 2) {
		fprintf(stderr,
		        "usage: %s <export.pdb> [playlists|tracks|track <id>|"
		        "playlist <name>|history|anlz <file.dat>]\n",
		        argv[0]);
		return 1;
	}

	const char *pdb_path = argv[1];
	const char *subcmd   = argc > 2 ? argv[2] : NULL;

	/* ANLZ-only path: no PDB needed */
	if (subcmd && strcmp(subcmd, "anlz") == 0) {
		if (argc < 4) {
			fprintf(stderr, "usage: %s <export.pdb> anlz <file.dat>\n", argv[0]);
			return 1;
		}

		cmd_anlz(argv[3]);
		return 0;
	}

	pdb_db_t *db = pdb_open(pdb_path);

	if (!db)
		return 1;

	if (!subcmd) {
		cmd_summary(db);
	} else if (strcmp(subcmd, "playlists") == 0) {
		cmd_playlists(db);
	} else if (strcmp(subcmd, "tracks") == 0) {
		cmd_tracks(db);
	} else if (strcmp(subcmd, "track") == 0) {
		if (argc < 4) {
			fprintf(stderr, "track: missing id\n");
		} else {
			cmd_track(db, (uint32_t)strtoul(argv[3], NULL, 10));
		}
	} else if (strcmp(subcmd, "playlist") == 0) {
		if (argc < 4) {
			fprintf(stderr, "playlist: missing name or id\n");
		} else {
			cmd_playlist(db, argv[3]);
		}
	} else if (strcmp(subcmd, "history") == 0) {
		cmd_history(db);
	} else {
		fprintf(stderr, "unknown subcommand '%s'\n", subcmd);
		pdb_free(db);
		return 1;
	}

	pdb_free(db);
	return 0;
}
