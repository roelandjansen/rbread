/*
 * pdb.c — Pioneer rekordbox DeviceSQL (export.pdb) parser
 *
 * Read-only. Loads the entire file into memory, then walks the page-based
 * B-tree structure to extract tracks, artists, albums, playlists, and more.
 *
 * Reference: https://djl-analysis.deepsymmetry.org/rekordbox-export-analysis/exports.html
 */

#define _POSIX_C_SOURCE 200809L

#include "pdb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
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
 * Return a pointer to the start of page [index] within the raw data buffer.
 */
static const uint8_t *page_ptr(const pdb_db_t *db, uint32_t index)
{
	return db->data + (size_t)index * db->page_size;
}

/*
 * Return the number of active row offsets on a data page.
 * The count is encoded split across two fields.
 */
static uint32_t page_num_rows(const pdb_page_header_t *hdr)
{
	uint16_t large = (uint16_t)(hdr->num_rows_large & 0x1fff);

	if (large != 0x1fff)
		return large;

	return hdr->num_rows_small;
}

/*
 * Return 1 if the page is a normal data page (not a "strange" index page).
 */
static int page_is_data(const pdb_page_header_t *hdr)
{
	return (hdr->page_flags & 0x40) == 0;
}

/*
 * Row index entries are stored at the end of the page, growing backwards.
 * Each entry is a uint16_t offset from the start of the page to a row.
 * The presence bitmap is stored in the free bits of the row index.
 *
 * Returns the byte offset of row [row_index] within the page,
 * or 0 if the row is marked absent.
 */
static uint16_t page_row_offset(const uint8_t *page, uint32_t page_size,
                                 uint32_t row_index)
{
	/*
	 * Row index entries are stored backwards from the end of the page.
	 * Even-numbered entries are offsets; the following odd entry holds
	 * the presence bitmask for a group of up to 16 rows.
	 *
	 * Group layout (all uint16_t, reading from end of page backwards):
	 *   slot 2n+1 (odd)  → presence bits for rows n*16 … n*16+15
	 *   slot 2n   (even) → offset of row n*16+0
	 *   slot 2n-2        → offset of row n*16+1
	 *   ...
	 */
	uint32_t group     = row_index / 16;
	uint32_t bit       = row_index % 16;

	/* offset of the presence word for this group from end of page */
	size_t   pres_off  = page_size - (size_t)(group * 2 + 1) * 2;
	uint16_t presence  = u16le(page + pres_off);

	if (!(presence & (1u << bit)))
		return 0;   /* row not present */

	size_t   row_slot  = page_size - (size_t)(group * 2 + 2 + bit) * 2;
	return u16le(page + row_slot);
}

//
// DeviceSQL string decoder
//

/*
 * DeviceSQL strings start with a type byte:
 *   0x40 → single-byte chars, next byte is length (in chars, not bytes)
 *   0x90 → UTF-16LE, next two bytes are length in bytes
 *
 * Returns a newly allocated UTF-8 string, or NULL on failure.
 */
char *pdb_decode_string(const uint8_t *base, uint16_t offset)
{
	const uint8_t *p = base + offset;
	uint8_t        enc = p[0];

	if (enc == PDB_STR_ENC_EMPTY || enc == 0)
		return strdup("");

	if (enc == PDB_STR_ENC_SINGLE) {
		uint8_t len = p[1];
		char   *s   = malloc(len + 1);

		if (!s)
			return NULL;

		memcpy(s, p + 2, len);
		s[len] = '\0';
		return s;
	}

	if (enc == PDB_STR_ENC_DOUBLE) {
		uint16_t len_bytes = u16le(p + 1);
		const char *src    = (const char *)(p + 3);
		size_t      inlen  = len_bytes;
		size_t      outlen = len_bytes * 3 + 1;  /* worst-case UTF-8 */
		char       *out    = malloc(outlen);
		char       *outp   = out;

		if (!out)
			return NULL;

		iconv_t cd = iconv_open("UTF-8", "UTF-16LE");
		if (cd == (iconv_t)-1) {
			free(out);
			return NULL;
		}

		size_t rc = iconv(cd, (char **)&src, &inlen, &outp, &outlen);
		iconv_close(cd);

		if (rc == (size_t)-1) {
			free(out);
			return NULL;
		}

		*outp = '\0';
		return out;
	}

	/* unknown encoding: return empty */
	return strdup("");
}

//
// Generic grow-array helper
//

#define ARRAY_INIT_CAP  64

typedef struct {
	void   *data;
	size_t  count;
	size_t  cap;
	size_t  elem_size;
} dyn_array_t;

static int dyn_push(dyn_array_t *a, const void *elem)
{
	if (a->count >= a->cap) {
		size_t  new_cap  = a->cap ? a->cap * 2 : ARRAY_INIT_CAP;
		void   *new_data = realloc(a->data, new_cap * a->elem_size);

		if (!new_data)
			return -1;

		a->data = new_data;
		a->cap  = new_cap;
	}

	memcpy((uint8_t *)a->data + a->count * a->elem_size, elem, a->elem_size);
	a->count++;
	return 0;
}

//
// Per-table row parsers
//

/*
 * Parse a track row at raw offset [row_off] within [page].
 * String offsets inside a track row are 16-bit, relative to row start.
 */
static int parse_track_row(const uint8_t *page, uint16_t row_off,
                            dyn_array_t *out)
{
	const uint8_t *r = page + row_off;
	pdb_track_t    t;

	memset(&t, 0, sizeof t);

	t.artist_id   = u32le(r + 0x00);
	t.album_id    = u32le(r + 0x04);
	t.genre_id    = u32le(r + 0x08);
	/* r+0x0c unknown */
	t.id          = u32le(r + 0x10);
	/* r+0x14 unknown */
	t.label_id    = u32le(r + 0x18);
	t.key_id      = u32le(r + 0x1c);
	t.color_id    = u32le(r + 0x20);
	/* r+0x24 unknown */
	t.rating      = r[0x27];
	t.artwork_id  = u32le(r + 0x28);
	t.sample_rate = u32le(r + 0x2c);
	t.duration_sec= u32le(r + 0x30);
	/* r+0x34 unknown */
	t.bit_rate    = u32le(r + 0x38);
	t.disc_number = u16le(r + 0x3e);
	t.year        = u16le(r + 0x40);
	t.bpm         = u16le(r + 0x42);
	/* r+0x44..0x57 unknown */
	t.color_id    = r[0x58];
	t.rating      = r[0x59];
	t.file_type   = u16le(r + 0x3c) & 0xff;

	/*
	 * String offset array starts at byte 0x5e (after the 2-byte "mysterious 3").
	 * There are 21 string slots; each is a uint16_t offset from row start.
	 * Slot indices (0-based, from the deep-symmetry analysis):
	 *   0  isrc       8  composer    16  mix_name
	 *   1  unknown    9  comment     17  label_name (dup)
	 *   2  title      10 original_artist 18 original_album
	 *   3  unknown    11 remixer     19 analyze_path
	 *   4  artist     12 key_name    20 unknown
	 *   5  unknown    13 date_added
	 *   6  album      14 analyze_path (repeated)
	 *   7  genre      15 file_path
	 */
	const uint8_t *offsets = r + 0x5e;

	t.title        = pdb_decode_string(r, u16le(offsets +  2 * 2));
	t.artist       = pdb_decode_string(r, u16le(offsets +  4 * 2));
	t.album        = pdb_decode_string(r, u16le(offsets +  6 * 2));
	t.comment      = pdb_decode_string(r, u16le(offsets +  9 * 2));
	t.file_path    = pdb_decode_string(r, u16le(offsets + 15 * 2));
	t.analyze_path = pdb_decode_string(r, u16le(offsets + 19 * 2));

	if (dyn_push(out, &t) != 0) {
		free(t.title);
		free(t.artist);
		free(t.album);
		free(t.comment);
		free(t.file_path);
		free(t.analyze_path);
		return -1;
	}
	return 0;
}

/*
 * Walk all data pages for table [table_index] and invoke [row_cb]
 * for every present row.
 */
typedef int (*row_cb_t)(const uint8_t *page, uint16_t row_off, void *userdata);

static int walk_table(const pdb_db_t *db, uint32_t table_index,
                       row_cb_t cb, void *userdata)
{
	const pdb_file_header_t *fhdr  = (const pdb_file_header_t *)db->data;
	const pdb_table_ptr_t   *tptrs = (const pdb_table_ptr_t *)
	                                  (db->data + sizeof(pdb_file_header_t));

	if (table_index >= fhdr->num_tables)
		return 0;

	const pdb_table_ptr_t *tp = &tptrs[table_index];
	uint32_t               page_idx = tp->first_page;

	while (page_idx && page_idx != 0xffffffff) {
		const uint8_t          *page = page_ptr(db, page_idx);
		const pdb_page_header_t *hdr = (const pdb_page_header_t *)page;

		if (!page_is_data(hdr)) {
			page_idx = hdr->next_page;
			continue;
		}

		uint32_t num_rows = page_num_rows(hdr);

		for (uint32_t i = 0; i < num_rows; i++) {
			uint16_t row_off = page_row_offset(page, db->page_size, i);

			if (row_off == 0)
				continue;

			int rc = cb(page, row_off, userdata);

			if (rc < 0)
				return rc;
		}

		page_idx = hdr->next_page;
	}

	return 0;
}

//
// Per-table walk callbacks
//

static int cb_track(const uint8_t *page, uint16_t row_off, void *userdata)
{
	return parse_track_row(page, row_off, (dyn_array_t *)userdata);
}

typedef struct {
	dyn_array_t *arr;
	size_t       id_off;
	size_t       str_off_off;
} simple_cb_ctx_t;

static int cb_artist(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t *arr = (dyn_array_t *)userdata;
	pdb_artist_t a;

	memset(&a, 0, sizeof a);
	a.id   = u32le(page + row_off + 0x08);
	a.name = pdb_decode_string(page + row_off, u16le(page + row_off + 0x0c));

	if (dyn_push(arr, &a) != 0) {
		free(a.name);
		return -1;
	}
	return 0;
}

static int cb_album(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t *arr = (dyn_array_t *)userdata;
	pdb_album_t  a;

	memset(&a, 0, sizeof a);
	a.artist_id = u32le(page + row_off + 0x00);
	a.id        = u32le(page + row_off + 0x08);
	a.name      = pdb_decode_string(page + row_off, u16le(page + row_off + 0x0e));

	if (dyn_push(arr, &a) != 0) {
		free(a.name);
		return -1;
	}
	return 0;
}

static int cb_genre(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t *arr = (dyn_array_t *)userdata;
	pdb_genre_t  g;

	memset(&g, 0, sizeof g);
	g.id   = u32le(page + row_off + 0x00);
	g.name = pdb_decode_string(page + row_off, u16le(page + row_off + 0x04));

	if (dyn_push(arr, &g) != 0) {
		free(g.name);
		return -1;
	}
	return 0;
}

static int cb_label(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t *arr = (dyn_array_t *)userdata;
	pdb_label_t  l;

	memset(&l, 0, sizeof l);
	l.id   = u32le(page + row_off + 0x00);
	l.name = pdb_decode_string(page + row_off, u16le(page + row_off + 0x04));

	if (dyn_push(arr, &l) != 0) {
		free(l.name);
		return -1;
	}
	return 0;
}

static int cb_key(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t *arr = (dyn_array_t *)userdata;
	pdb_key_t    k;

	memset(&k, 0, sizeof k);
	k.id   = u32le(page + row_off + 0x00);
	k.name = pdb_decode_string(page + row_off, u16le(page + row_off + 0x04));

	if (dyn_push(arr, &k) != 0) {
		free(k.name);
		return -1;
	}
	return 0;
}

static int cb_artwork(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t *arr = (dyn_array_t *)userdata;
	pdb_artwork_t a;

	memset(&a, 0, sizeof a);
	a.id   = u32le(page + row_off + 0x00);
	a.path = pdb_decode_string(page + row_off, u16le(page + row_off + 0x04));

	if (dyn_push(arr, &a) != 0) {
		free(a.path);
		return -1;
	}
	return 0;
}

static int cb_playlist_node(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t        *arr = (dyn_array_t *)userdata;
	pdb_playlist_node_t n;

	memset(&n, 0, sizeof n);
	n.parent_id = u32le(page + row_off + 0x00);
	n.is_folder  = page[row_off + 0x04];
	/* 3 unknown bytes */
	n.id         = u32le(page + row_off + 0x08);
	/* 4 unknown bytes */
	n.name       = pdb_decode_string(page + row_off, u16le(page + row_off + 0x10));

	if (dyn_push(arr, &n) != 0) {
		free(n.name);
		return -1;
	}
	return 0;
}

static int cb_playlist_entry(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t         *arr = (dyn_array_t *)userdata;
	pdb_playlist_entry_t e;

	memset(&e, 0, sizeof e);
	e.entry_index = u32le(page + row_off + 0x00);
	e.track_id    = u32le(page + row_off + 0x04);
	e.playlist_id = u32le(page + row_off + 0x08);
	return dyn_push(arr, &e);
}

static int cb_history_playlist(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t            *arr = (dyn_array_t *)userdata;
	pdb_history_playlist_t  h;

	memset(&h, 0, sizeof h);
	h.id   = u32le(page + row_off + 0x00);
	h.name = pdb_decode_string(page + row_off, u16le(page + row_off + 0x04));

	if (dyn_push(arr, &h) != 0) {
		free(h.name);
		return -1;
	}
	return 0;
}

static int cb_history_entry(const uint8_t *page, uint16_t row_off, void *userdata)
{
	dyn_array_t         *arr = (dyn_array_t *)userdata;
	pdb_history_entry_t  e;

	memset(&e, 0, sizeof e);
	e.entry_index = u32le(page + row_off + 0x00);
	e.track_id    = u32le(page + row_off + 0x04);
	e.playlist_id = u32le(page + row_off + 0x08);
	return dyn_push(arr, &e);
}

//
// Find the table index for a given pdb_table_type_t
//

static int find_table_index(const pdb_db_t *db, pdb_table_type_t type,
                             uint32_t *out_index)
{
	const pdb_file_header_t *fhdr  = (const pdb_file_header_t *)db->data;
	const pdb_table_ptr_t   *tptrs = (const pdb_table_ptr_t *)
	                                  (db->data + sizeof(pdb_file_header_t));

	for (uint32_t i = 0; i < fhdr->num_tables; i++) {
		if (tptrs[i].type == (uint32_t)type) {
			*out_index = i;
			return 0;
		}
	}

	return -1;
}

//
// Public API implementation
//

pdb_db_t *pdb_open(const char *path)
{
	FILE *f = fopen(path, "rb");

	if (!f) {
		fprintf(stderr, "pdb_open: cannot open '%s': %s\n",
		        path, strerror(errno));
		return NULL;
	}

	fseek(f, 0, SEEK_END);
	long file_len = ftell(f);
	rewind(f);

	if (file_len < (long)sizeof(pdb_file_header_t)) {
		fprintf(stderr, "pdb_open: file too small\n");
		fclose(f);
		return NULL;
	}

	pdb_db_t *db = calloc(1, sizeof *db);

	if (!db) {
		fclose(f);
		return NULL;
	}

	db->data     = malloc(file_len);
	db->data_len = file_len;

	if (!db->data) {
		free(db);
		fclose(f);
		return NULL;
	}

	if ((long)fread(db->data, 1, file_len, f) != file_len) {
		fprintf(stderr, "pdb_open: short read\n");
		free(db->data);
		free(db);
		fclose(f);
		return NULL;
	}

	fclose(f);

	const pdb_file_header_t *fhdr = (const pdb_file_header_t *)db->data;

	db->page_size  = fhdr->len_page;
	db->num_tables = fhdr->num_tables;

	if (db->page_size == 0 || db->page_size > 65536) {
		fprintf(stderr, "pdb_open: implausible page size %u\n", db->page_size);
		free(db->data);
		free(db);
		return NULL;
	}

	/* parse every table */

#define PARSE_TABLE(TYPE, FIELD, CB, ELEM_TYPE) \
	do { \
		uint32_t    tidx; \
		dyn_array_t arr = { NULL, 0, 0, sizeof(ELEM_TYPE) }; \
		if (find_table_index(db, TYPE, &tidx) == 0) \
			walk_table(db, tidx, CB, &arr); \
		db->FIELD     = arr.data; \
		db->num_##FIELD = arr.count; \
	} while (0)

	PARSE_TABLE(PDB_TABLE_TRACKS,          tracks,            cb_track,            pdb_track_t);
	PARSE_TABLE(PDB_TABLE_ARTISTS,         artists,           cb_artist,           pdb_artist_t);
	PARSE_TABLE(PDB_TABLE_ALBUMS,          albums,            cb_album,            pdb_album_t);
	PARSE_TABLE(PDB_TABLE_GENRES,          genres,            cb_genre,            pdb_genre_t);
	PARSE_TABLE(PDB_TABLE_LABELS,          labels,            cb_label,            pdb_label_t);
	PARSE_TABLE(PDB_TABLE_KEYS,            keys,              cb_key,              pdb_key_t);
	PARSE_TABLE(PDB_TABLE_ARTWORK,         artworks,          cb_artwork,          pdb_artwork_t);
	PARSE_TABLE(PDB_TABLE_PLAYLIST_TREE,   playlist_nodes,    cb_playlist_node,    pdb_playlist_node_t);
	PARSE_TABLE(PDB_TABLE_PLAYLIST_ENTRY,  playlist_entries,  cb_playlist_entry,   pdb_playlist_entry_t);
	PARSE_TABLE(PDB_TABLE_HISTORY_PLAYLIST,history_playlists, cb_history_playlist, pdb_history_playlist_t);
	PARSE_TABLE(PDB_TABLE_HISTORY_ENTRY,   history_entries,   cb_history_entry,    pdb_history_entry_t);

#undef PARSE_TABLE

	return db;
}

//
// Free helpers
//

static void free_track(pdb_track_t *t)
{
	free(t->title);
	free(t->artist);
	free(t->album);
	free(t->comment);
	free(t->file_path);
	free(t->analyze_path);
}

void pdb_free(pdb_db_t *db)
{
	if (!db)
		return;

	for (size_t i = 0; i < db->num_tracks; i++)
		free_track(&db->tracks[i]);

	for (size_t i = 0; i < db->num_artists; i++)
		free(db->artists[i].name);

	for (size_t i = 0; i < db->num_albums; i++)
		free(db->albums[i].name);

	for (size_t i = 0; i < db->num_genres; i++)
		free(db->genres[i].name);

	for (size_t i = 0; i < db->num_labels; i++)
		free(db->labels[i].name);

	for (size_t i = 0; i < db->num_keys; i++)
		free(db->keys[i].name);

	for (size_t i = 0; i < db->num_artworks; i++)
		free(db->artworks[i].path);

	for (size_t i = 0; i < db->num_playlist_nodes; i++)
		free(db->playlist_nodes[i].name);

	for (size_t i = 0; i < db->num_history_playlists; i++)
		free(db->history_playlists[i].name);

	free(db->tracks);
	free(db->artists);
	free(db->albums);
	free(db->genres);
	free(db->labels);
	free(db->keys);
	free(db->colors);
	free(db->artworks);
	free(db->playlist_nodes);
	free(db->playlist_entries);
	free(db->history_playlists);
	free(db->history_entries);
	free(db->data);
	free(db);
}

//
// Lookup helpers (linear scan; suitable for typical library sizes)
//

const pdb_track_t *pdb_find_track(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_tracks; i++) {
		if (db->tracks[i].id == id)
			return &db->tracks[i];
	}

	return NULL;
}

const pdb_artist_t *pdb_find_artist(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_artists; i++) {
		if (db->artists[i].id == id)
			return &db->artists[i];
	}

	return NULL;
}

const pdb_album_t *pdb_find_album(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_albums; i++) {
		if (db->albums[i].id == id)
			return &db->albums[i];
	}

	return NULL;
}

const pdb_artwork_t *pdb_find_artwork(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_artworks; i++) {
		if (db->artworks[i].id == id)
			return &db->artworks[i];
	}

	return NULL;
}

//
// Playlist iteration
//

void pdb_walk_playlists(const pdb_db_t *db, pdb_playlist_cb_t cb, void *userdata)
{
	for (size_t i = 0; i < db->num_playlist_nodes; i++) {
		if (!db->playlist_nodes[i].is_folder) {
			if (cb(&db->playlist_nodes[i], userdata))
				return;
		}
	}
}

void pdb_walk_playlist_tracks(const pdb_db_t *db, uint32_t playlist_id,
                               pdb_track_cb_t cb, void *userdata)
{
	for (size_t i = 0; i < db->num_playlist_entries; i++) {
		pdb_playlist_entry_t *e = &db->playlist_entries[i];

		if (e->playlist_id != playlist_id)
			continue;

		const pdb_track_t *t = pdb_find_track(db, e->track_id);

		if (!t)
			continue;

		if (cb(t, e->entry_index, userdata))
			return;
	}
}

//
// Utility
//

const char *pdb_file_type_str(uint8_t file_type)
{
	switch (file_type) {
	case PDB_FILE_TYPE_MP3:  return "MP3";
	case PDB_FILE_TYPE_M4A:  return "M4A";
	case PDB_FILE_TYPE_FLAC: return "FLAC";
	case PDB_FILE_TYPE_WAV:  return "WAV";
	case PDB_FILE_TYPE_AIFF: return "AIFF";
	default:                 return "???";
	}
}
