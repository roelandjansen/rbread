/*
 * pdb.h — Pioneer rekordbox DeviceSQL (export.pdb) format definitions
 *
 * Based on reverse-engineering by Henry Betts, Fabian Lesniak, and James Elliott.
 * Reference: https://djl-analysis.deepsymmetry.org/rekordbox-export-analysis/exports.html
 *
 * All multi-byte integers are little-endian.
 * The file is divided into fixed-size pages (default 4096 bytes).
 */

#ifndef PDB_H
#define PDB_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

//
// Constants
//

#define PDB_PAGE_SIZE_DEFAULT   4096
#define PDB_HEADER_MAGIC        0x00000000  /* always zero */
#define PDB_PAGE_DATA_FLAG      0x40        /* page_flags & 0x40 == 0 means data page */

//
// Table type identifiers (stored in each page header)
//

typedef enum {
	PDB_TABLE_TRACKS         = 0,
	PDB_TABLE_GENRES         = 1,
	PDB_TABLE_ARTISTS        = 2,
	PDB_TABLE_ALBUMS         = 3,
	PDB_TABLE_LABELS         = 4,
	PDB_TABLE_KEYS           = 5,
	PDB_TABLE_COLORS         = 6,
	PDB_TABLE_PLAYLIST_TREE  = 7,
	PDB_TABLE_PLAYLIST_ENTRY = 8,
	PDB_TABLE_UNKNOWN_9      = 9,
	PDB_TABLE_UNKNOWN_10     = 10,
	PDB_TABLE_HISTORY_PLAYLIST = 11,
	PDB_TABLE_HISTORY_ENTRY  = 12,
	PDB_TABLE_ARTWORK        = 13,
	PDB_TABLE_UNKNOWN_14     = 14,
	PDB_TABLE_UNKNOWN_15     = 15,
	PDB_TABLE_COLUMNS        = 16,
} pdb_table_type_t;

//
// Audio file type codes (stored in track rows)
//

typedef enum {
	PDB_FILE_TYPE_UNKNOWN = 0x00,
	PDB_FILE_TYPE_MP3     = 0x01,
	PDB_FILE_TYPE_M4A     = 0x04,
	PDB_FILE_TYPE_FLAC    = 0x05,
	PDB_FILE_TYPE_WAV     = 0x0b,
	PDB_FILE_TYPE_AIFF    = 0x0c,
} pdb_file_type_t;

//
// DeviceSQL string encoding types (first byte of each string)
//

typedef enum {
	PDB_STR_ENC_EMPTY  = 0x00,  /* empty string */
	PDB_STR_ENC_SINGLE = 0x40,  /* single-byte (ASCII/latin), length in next byte */
	PDB_STR_ENC_DOUBLE = 0x90,  /* double-byte (UTF-16LE), length in next two bytes */
} pdb_str_enc_t;

//
// File header (first page, first 28 bytes)
//

typedef struct __attribute__((packed)) {
	uint32_t unknown0;          /* always 0 */
	uint32_t len_page;          /* page size in bytes, typically 4096 */
	uint32_t num_tables;        /* number of table entries following */
	uint32_t next_unused_page;  /* index of next page that hasn't been used */
	uint32_t unknown1;
	uint32_t sequence;          /* global write sequence counter */
	uint8_t  gap[4];            /* padding to 28 bytes */
	/* followed by num_tables × pdb_table_ptr_t entries (16 bytes each) */
} pdb_file_header_t;

//
// Table pointer in the file header (one per table type)
// 16 bytes per entry starting at file offset 28 (or after file header).
//

typedef struct __attribute__((packed)) {
	uint32_t type;              /* table type (same as page table_type) */
	uint32_t empty_candidate;   /* unknown / empty page candidate? */
	uint32_t first_page;        /* index of the first page for this table */
	uint32_t last_page;         /* index of the last page for this table */
} pdb_table_ptr_t;

//
// Page header (at the start of every non-file-header page)
//

typedef struct __attribute__((packed)) {
	uint8_t  unknown0[4];
	uint32_t page_index;        /* index of this page */
	uint32_t table_type;        /* pdb_table_type_t */
	uint32_t next_page;         /* index of next page in this table, 0 if last */
	uint32_t unknown1;
	uint8_t  unknown2[4];
	uint8_t  num_rows_small;    /* low bits of num_row_offsets */
	uint8_t  page_flags;        /* bit 6 set = non-data ("strange") page */
	uint16_t free_size;         /* unused bytes in heap */
	uint16_t used_size;         /* used bytes in heap */
	uint16_t unknown3;
	uint16_t num_rows_large;    /* if >= 0x1fff, use this; else use num_rows_small */
	uint16_t unknown4;
	uint8_t  unknown5[2];
} pdb_page_header_t;

//
// In-memory representations of parsed rows
//

typedef struct {
	uint32_t    id;
	char       *title;
	char       *artist;
	char       *album;
	char       *genre;
	char       *label;
	char       *key;
	char       *comment;
	char       *file_path;
	char       *analyze_path;   /* path to ANLZ .DAT file */
	uint32_t    artist_id;
	uint32_t    album_id;
	uint32_t    genre_id;
	uint32_t    label_id;
	uint32_t    key_id;
	uint32_t    color_id;
	uint32_t    artwork_id;
	uint32_t    sample_rate;
	uint32_t    duration_sec;
	uint32_t    bit_rate;
	uint32_t    track_number;
	uint16_t    year;
	uint16_t    disc_number;
	uint16_t    bpm;            /* × 100; e.g. 13500 = 135.00 BPM */
	uint8_t     rating;         /* 0–5 stars */
	uint8_t     file_type;      /* pdb_file_type_t */
} pdb_track_t;

typedef struct {
	uint32_t    id;
	char       *name;
} pdb_artist_t;

typedef struct {
	uint32_t    id;
	char       *name;
	uint32_t    artist_id;
} pdb_album_t;

typedef struct {
	uint32_t    id;
	char       *name;
} pdb_genre_t;

typedef struct {
	uint32_t    id;
	char       *name;
} pdb_label_t;

typedef struct {
	uint32_t    id;
	char       *name;
} pdb_key_t;

typedef struct {
	uint32_t    id;
	char       *name;
	uint8_t     r, g, b;
} pdb_color_t;

typedef struct {
	uint32_t    id;
	char       *path;           /* relative to USB root */
} pdb_artwork_t;

typedef struct {
	uint32_t    id;
	uint32_t    parent_id;      /* 0 if root */
	char       *name;
	uint8_t     is_folder;      /* 1 = folder, 0 = playlist */
} pdb_playlist_node_t;

typedef struct {
	uint32_t    entry_index;
	uint32_t    track_id;
	uint32_t    playlist_id;
} pdb_playlist_entry_t;

typedef struct {
	uint32_t    id;
	char       *name;           /* e.g. "HISTORY 001" */
} pdb_history_playlist_t;

typedef struct {
	uint32_t    entry_index;
	uint32_t    track_id;
	uint32_t    playlist_id;
} pdb_history_entry_t;

//
// Top-level database handle
//

typedef struct {
	/* raw file content */
	uint8_t    *data;
	size_t      data_len;

	/* parsed page geometry */
	uint32_t    page_size;
	uint32_t    num_tables;

	/* parsed tables */
	pdb_track_t          *tracks;
	size_t                num_tracks;

	pdb_artist_t         *artists;
	size_t                num_artists;

	pdb_album_t          *albums;
	size_t                num_albums;

	pdb_genre_t          *genres;
	size_t                num_genres;

	pdb_label_t          *labels;
	size_t                num_labels;

	pdb_key_t            *keys;
	size_t                num_keys;

	pdb_color_t          *colors;
	size_t                num_colors;

	pdb_artwork_t        *artworks;
	size_t                num_artworks;

	pdb_playlist_node_t  *playlist_nodes;
	size_t                num_playlist_nodes;

	pdb_playlist_entry_t *playlist_entries;
	size_t                num_playlist_entries;

	pdb_history_playlist_t *history_playlists;
	size_t                  num_history_playlists;

	pdb_history_entry_t   *history_entries;
	size_t                 num_history_entries;
} pdb_db_t;

//
// Public API
//

/*
 * Load and parse a rekordbox export.pdb file.
 * Returns NULL on error; caller must free with pdb_free().
 */
pdb_db_t *pdb_open(const char *path);

/*
 * Free all memory associated with a database handle.
 */
void pdb_free(pdb_db_t *db);

/*
 * Look up a track by its ID. Returns NULL if not found.
 */
const pdb_track_t *pdb_find_track(const pdb_db_t *db, uint32_t id);

/*
 * Look up an artist by ID.
 */
const pdb_artist_t *pdb_find_artist(const pdb_db_t *db, uint32_t id);

/*
 * Look up an album by ID.
 */
const pdb_album_t *pdb_find_album(const pdb_db_t *db, uint32_t id);

/*
 * Look up an artwork by ID.
 */
const pdb_artwork_t *pdb_find_artwork(const pdb_db_t *db, uint32_t id);

/*
 * Look up a genre by ID.
 */
const pdb_genre_t *pdb_find_genre(const pdb_db_t *db, uint32_t id);

/*
 * Look up a label by ID.
 */
const pdb_label_t *pdb_find_label(const pdb_db_t *db, uint32_t id);

/*
 * Look up a key by ID.
 */
const pdb_key_t *pdb_find_key(const pdb_db_t *db, uint32_t id);

/*
 * Enumerate all playlists (non-folder nodes) via a callback.
 * Return non-zero from the callback to stop iteration.
 */
typedef int (*pdb_playlist_cb_t)(const pdb_playlist_node_t *node, void *userdata);
void pdb_walk_playlists(const pdb_db_t *db, pdb_playlist_cb_t cb, void *userdata);

/*
 * Enumerate all tracks in a playlist by playlist_id via a callback.
 * Return non-zero from the callback to stop iteration.
 */
typedef int (*pdb_track_cb_t)(const pdb_track_t *track, uint32_t entry_index, void *userdata);
void pdb_walk_playlist_tracks(const pdb_db_t *db, uint32_t playlist_id,
                               pdb_track_cb_t cb, void *userdata);

/*
 * Convert pdb_file_type_t to a short string ("MP3", "WAV", etc.)
 */
const char *pdb_file_type_str(uint8_t file_type);

/*
 * Decode a DeviceSQL string into a newly allocated C string.
 * Caller must free() the result. Returns NULL on failure.
 */
char *pdb_decode_string(const uint8_t *base, uint16_t offset,
                        const uint8_t *end);

//
// Playback
//

/*
 * Play a track using mplayer. Constructs the full path from root and
 * track file_path, then spawns mplayer. Returns 0 on success, -1 on error.
 */
int pdb_play_track(const char *usb_root, const pdb_track_t *track);

#ifdef __cplusplus
}
#endif

#endif /* PDB_H */
