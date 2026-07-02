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
#include <ctype.h>
#include <unistd.h>
#include <sys/wait.h>

//
// Internal helpers
//

static uint16_t u16le(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t u32le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/*
 * Bounds guard for parsing untrusted row data: non-zero when [p, p+need)
 * lies entirely within the buffer ending at [end).  All reads driven by
 * length/offset fields from the file must be gated on this.
 */
static int room(const uint8_t *p, size_t need, const uint8_t *end)
{
	return p <= end && (size_t)(end - p) >= need;
}

/*
 * Return a pointer to the start of page [index] within the raw data buffer,
 * or NULL if the page would exceed the file.
 */
static const uint8_t *page_ptr(const pdb_db_t *db, uint32_t index)
{
	size_t offset = (size_t)index * db->page_size;

	if (offset + db->page_size > db->data_len)
		return NULL;

	return db->data + offset;
}

/*
 * Return the number of active row offsets on a data page.
 * The count is encoded split across two fields.
 */

/*
 * Get row count from the row index area at end of page.
 */

/*
 * Return 1 if the page is a normal data page (not a "strange" index page).
 */

/*
 * Row index format (from rekordbox-explorer analysis):
 * 
 * Page header at byte 24-27 contains packed info:
 *   bits 0-12:  num_row_offsets (13 bits)
 *   bits 13-23: num_rows (11 bits)
 *   bits 24-31: page_flags (8 bits)
 *
 * Rows are organized in groups of up to 16 at the end of the page.
 * Each group is 0x24 (36) bytes, containing:
 *   - groupBase - 4: row_present_flags (uint16 bitmask)
 *   - groupBase - 6 - (i*2): row_offset[i] for i=0..15
 *
 * Row offsets are relative to heap start (page + 40).
 */

static uint32_t page_num_row_offsets(const uint8_t *page)
{
	uint32_t packed = u32le(page + 24);
	return packed & 0x1FFF;  /* lower 13 bits */
}

/*
 * Iterate all rows on a page and call callback for each.
 * Returns number of rows processed.
 */
static int page_iterate_rows(const uint8_t *page, uint32_t page_size,
                             void (*callback)(const uint8_t *row,
                                              const uint8_t *end, void *ctx),
                             void *ctx)
{
	uint32_t num_row_offsets = page_num_row_offsets(page);
	uint8_t page_flags = page[27];
	
	/* Skip non-data pages (bit 6 set) */
	if (page_flags & 0x40)
		return 0;
	
	if (num_row_offsets == 0 || num_row_offsets > 2000)
		return 0;
	
	int rows_processed = 0;
	uint32_t num_groups = (num_row_offsets + 15) / 16;
	const uint8_t *heap = page + 40;  /* data starts after 40-byte header */
	
	for (uint32_t g = 0; g < num_groups; g++) {
		/* Group base is at end of page, each group is 0x24 bytes */
		uint32_t group_base = page_size - (g * 0x24);
		
		if (group_base < 44 || group_base > page_size)
			continue;
		
		/* Row present flags at groupBase - 4 */
		uint16_t present_flags = u16le(page + group_base - 4);
		
		/* Parse up to 16 rows in this group */
		for (int i = 0; i < 16; i++) {
			/* Check if row is present */
			if (!((present_flags >> i) & 1))
				continue;
			
			/* Row offset at groupBase - 6 - (i * 2) */
			uint32_t ofs_pos = group_base - 6 - (i * 2);
			if (ofs_pos < 40 || ofs_pos + 2 > page_size)
				continue;
			
			uint16_t row_offset = u16le(page + ofs_pos);
			const uint8_t *row = heap + row_offset;
			
			/* Validate row is within page */
			if (row < page + 40 || row >= page + page_size - 40)
				continue;
			
			callback(row, page + page_size, ctx);
			rows_processed++;
		}
	}
	
	return rows_processed;
}

//
// DeviceSQL string decoder
//

/*
 * DeviceSQL strings start with a type byte:
 *   0x40 → single-byte chars, next byte is length (in chars, not bytes)
 *   0x90 → UTF-16LE, next two bytes are length in bytes
 *   < 0x40 → the first byte IS the length, followed by ASCII data
 *
 * [end] bounds the buffer: base+offset and every byte read from it must
 * lie below [end].  Any offset or length field that would read past the
 * bound yields an empty string rather than an out-of-bounds access.
 *
 * Returns a newly allocated UTF-8 string, or NULL on allocation failure.
 */
char *pdb_decode_string(const uint8_t *base, uint16_t offset,
                        const uint8_t *end)
{
	const uint8_t *p = base + offset;

	/* Need at least the type byte. */
	if (!room(p, 1, end))
		return strdup("");

	uint8_t enc = p[0];

	if (enc == PDB_STR_ENC_EMPTY || enc == 0)
		return strdup("");

	if (enc == PDB_STR_ENC_SINGLE) {
		if (!room(p, 2, end))
			return strdup("");

		uint8_t len = p[1];

		if (!room(p + 2, len, end))
			return strdup("");

		char *s = malloc(len + 1);

		if (!s)
			return NULL;

		memcpy(s, p + 2, len);
		s[len] = '\0';
		return s;
	}

	if (enc == PDB_STR_ENC_DOUBLE) {
		if (!room(p, 3, end))
			return strdup("");

		uint16_t len_bytes = u16le(p + 1);
		
		/* Safety: len_bytes must be at least 4 (header size) */
		if (len_bytes < 4)
			return strdup("");

		/* Whole record (4-byte header + payload) must fit. */
		if (!room(p, len_bytes, end))
			return strdup("");
		
		const char *src    = (const char *)(p + 4);  /* Skip 4-byte header */
		size_t      inlen  = len_bytes - 4;          /* Actual string length */
		size_t      outlen = (len_bytes - 4) * 3 + 1;  /* worst-case UTF-8 */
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

	/* 
	 * Short ASCII format: if byte is odd, length = byte >> 1
	 * The actual string length is (byte >> 1) - 1
	 */
	if (enc % 2 == 1) {
		uint8_t len = (enc >> 1);
		if (len < 1)
			return strdup("");
		len--;  /* actual string length is one less */

		if (!room(p + 1, len, end))
			return strdup("");
		
		char *s = malloc(len + 1);
		if (!s)
			return NULL;

		/* Copy only printable ASCII characters */
		int actual_len = 0;
		for (int i = 0; i < len; i++) {
			uint8_t c = p[1 + i];
			if (c >= 0x20 && c < 0x7f) {
				s[actual_len++] = c;
			} else if (c == 0 || c < 0x20) {
				break;
			}
		}
		s[actual_len] = '\0';
		return s;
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
 * Parse a track row at [r].
 * String offsets inside a track row are 16-bit, relative to row start.
 */
static int parse_track_row(const uint8_t *r, const uint8_t *end,
                           dyn_array_t *out)
{
	pdb_track_t    t;

	memset(&t, 0, sizeof t);

	/*
	 * A well-formed track row carries the fixed-field block plus the
	 * 21-entry offset table (ending at 0x5e + 21*2 = 0x88).  Anything
	 * shorter is truncated/corrupt: skip it rather than read past [end).
	 */
	if (!room(r, 0x88, end))
		return 0;

	/*
	 * String offset array at 0x5e contains 21 uint16_t offsets.
	 * Each offset points into a string heap. The string starts
	 * with a length byte (or 0x90 for UTF-16), then the data.
	 */
	const uint8_t *off_tbl = r + 0x5e;
	uint16_t offsets[21];
	
	for (int i = 0; i < 21; i++) {
		offsets[i] = u16le(off_tbl + i * 2);
	}
	
	/* Extract strings - use pdb_decode_string which handles length bytes */
	char *strings[21] = {0};
	
	for (int i = 0; i < 21; i++) {
		if (offsets[i] > 0x80 && offsets[i] < 0x600) {
			strings[i] = pdb_decode_string(r, offsets[i], end);
		}
		if (!strings[i]) {
			strings[i] = strdup("");
		}
	}
	
	/*
	 * String slot indices - ADJUSTED FOR REKORDBOX 6.x
	 * Standard Deep Symmetry spec doesn't work - this version uses different slots
	 */
	
	/* Extract fields from string slots */
	t.title = strdup(strings[17] && strings[17][0] ? strings[17] : "");  /* Slot 17, not 2 */
	t.artist = strdup(strings[4] && strings[4][0] ? strings[4] : "");
	t.album = strdup(strings[6] && strings[6][0] ? strings[6] : "");
	t.comment = strdup(strings[9] && strings[9][0] ? strings[9] : "");
	
	/* File path - try slot 20 first (common in RB6), fallback to 15, then search */
	if (strings[20] && strings[20][0] && (strings[20][0] == '/' || strstr(strings[20], "Contents"))) {
		t.file_path = strdup(strings[20]);
	} else if (strings[15] && strings[15][0] && (strings[15][0] == '/' || strstr(strings[15], "Contents"))) {
		t.file_path = strdup(strings[15]);
	} else {
		/* Fallback: search for /Contents/ path in row data */
		t.file_path = strdup("");
		for (int off = 0x100; off < 0x500 && room(r + off, 5, end); off++) {
			if (r[off] == '/' && r[off+1] == 'C' && r[off+2] == 'o' && 
			    r[off+3] == 'n' && r[off+4] == 't') {
				int len = 0;
				while (off + len < 0x600 && room(r + off + len, 1, end) &&
				       r[off + len] >= 0x20 && r[off + len] < 0x7f)
					len++;
				free(t.file_path);
				t.file_path = malloc(len + 1);
				if (t.file_path) {
					memcpy(t.file_path, r + off, len);
					t.file_path[len] = '\0';
				} else {
					t.file_path = strdup("");
				}
				break;
			}
		}
	}
	
	/* Analyze path - try slots 19, 16, 18 (varies by RB version) */
	if (strings[19] && strings[19][0] && (strstr(strings[19], "USBANLZ") || strstr(strings[19], "PIONEER"))) {
		t.analyze_path = strdup(strings[19]);
	} else if (strings[16] && strings[16][0] && (strstr(strings[16], "USBANLZ") || strstr(strings[16], "PIONEER"))) {
		t.analyze_path = strdup(strings[16]);
	} else if (strings[18] && strings[18][0] && (strstr(strings[18], "USBANLZ") || strstr(strings[18], "PIONEER"))) {
		t.analyze_path = strdup(strings[18]);
	} else {
		/* Fallback: search for USBANLZ path */
		t.analyze_path = strdup("");
		for (int off = 0x80; off < 0x300 && room(r + off, 5, end); off++) {
			if (r[off] == 'U' && r[off+1] == 'S' && r[off+2] == 'B' && 
			    r[off+3] == 'A' && r[off+4] == 'N') {
				/* Found USBANLZ, look for start of path */
				int start = off;
				/* Look back for / */
				for (int back = off - 1; back > off - 20 && back > 0; back--) {
					if (r[back] == '/') {
						start = back;
						break;
					}
				}
				int len = 0;
				while (start + len < 0x400 && room(r + start + len, 1, end) &&
				       r[start + len] >= 0x20 && r[start + len] < 0x7f)
					len++;
				
				/* Check if we need to prepend /PIONEER */
				int need_prefix = (r[start] != '/' || r[start+1] != 'P');
				size_t prefix_len = need_prefix ? 8 : 0;  /* "/PIONEER" = 8 chars */
				
				free(t.analyze_path);
				t.analyze_path = malloc(prefix_len + len + 1);
				if (t.analyze_path) {
					if (need_prefix) {
						memcpy(t.analyze_path, "/PIONEER", 8);
					}
					memcpy(t.analyze_path + prefix_len, r + start, len);
					t.analyze_path[prefix_len + len] = '\0';
				} else {
					t.analyze_path = strdup("");
				}
				break;
			}
		}
	}
	
	/* Free temp strings */
	for (int i = 0; i < 21; i++) {
		free(strings[i]);
	}
	
	/*
	 * Fixed field parsing - offsets from rekordbox-explorer kaitai spec:
	 * 0x00: subtype (u16) - always 0x24
	 * 0x08: sample_rate (u32)
	 * 0x20: key_id (u32)
	 * 0x28: label_id (u32)
	 * 0x30: bitrate (u32)
	 * 0x38: tempo (u32) - BPM * 100
	 * 0x3C: genre_id (u32)
	 * 0x40: album_id (u32)
	 * 0x44: artist_id (u32)
	 * 0x48: id (u32)
	 * 0x50: year (u16)
	 * 0x54: duration (u16)
	 * 0x59: rating (u8)
	 */
	t.id          = u32le(r + 0x48);
	t.sample_rate = u32le(r + 0x08);
	t.bpm         = u32le(r + 0x38);  /* BPM * 100 */
	t.duration_sec= u16le(r + 0x54);
	t.bit_rate    = u32le(r + 0x30);
	t.year        = u16le(r + 0x50);
	t.rating      = r[0x59];
	t.artist_id   = u32le(r + 0x44);
	t.album_id    = u32le(r + 0x40);
	t.genre_id    = u32le(r + 0x3C);
	t.label_id    = u32le(r + 0x28);
	t.key_id      = u32le(r + 0x20);
	t.color_id    = 0;
	t.artwork_id  = 0;
	t.disc_number = 0;
	t.file_type   = r[0x5A];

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
 * Walk all data pages for table [table_index] and invoke callback
 * for every present row using the row group iteration.
 */

struct walk_ctx {
	dyn_array_t *out;
	int (*parser)(const uint8_t *row, const uint8_t *end, dyn_array_t *out);
};

static void walk_row_callback(const uint8_t *row, const uint8_t *end, void *ctx)
{
	struct walk_ctx *wc = (struct walk_ctx *)ctx;
	wc->parser(row, end, wc->out);
}

static int walk_table(const pdb_db_t *db, uint32_t table_index,
                       int (*parser)(const uint8_t *row, const uint8_t *end,
                                     dyn_array_t *out),
                       dyn_array_t *out)
{
	const pdb_file_header_t *fhdr  = (const pdb_file_header_t *)db->data;
	const pdb_table_ptr_t   *tptrs = (const pdb_table_ptr_t *)
	                                  (db->data + sizeof(pdb_file_header_t));

	if (table_index >= fhdr->num_tables)
		return 0;

	const pdb_table_ptr_t *tp = &tptrs[table_index];
	uint32_t               page_idx = tp->first_page;

	struct walk_ctx ctx = { .out = out, .parser = parser };

	while (page_idx && page_idx != 0xffffffff) {
		const uint8_t          *page = page_ptr(db, page_idx);
		
		if (!page)
			break;  /* page out of range */
		
		const pdb_page_header_t *hdr = (const pdb_page_header_t *)page;

		/* Only process pages that match our table type */
		if (hdr->table_type == tptrs[table_index].type) {
			page_iterate_rows(page, db->page_size, walk_row_callback, &ctx);
		}

		page_idx = hdr->next_page;
	}

	return 0;
}

//
// Per-table row parsers (new signature: receives row pointer directly)
//

static int parse_artist_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_artist_t a;

	memset(&a, 0, sizeof a);
	
	/* Artist row: subtype (u16), index_shift (u16), id (u32), ... name offset */
	uint16_t subtype = u16le(r);
	a.id = u32le(r + 0x04);
	
	/* Name offset depends on subtype */
	uint16_t name_off;
	if ((subtype & 0x04) == 0x04) {
		/* Long offset at 0x0a */
		name_off = u16le(r + 0x0a);
	} else {
		/* Short offset at byte 9 */
		name_off = r[9];
	}
	
	a.name = pdb_decode_string(r, name_off, end);

	if (dyn_push(arr, &a) != 0) {
		free(a.name);
		return -1;
	}
	return 0;
}

static int parse_album_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_album_t  a;

	memset(&a, 0, sizeof a);
	a.artist_id = u32le(r + 0x00);
	a.id        = u32le(r + 0x08);
	a.name      = pdb_decode_string(r, u16le(r + 0x0e), end);

	if (dyn_push(arr, &a) != 0) {
		free(a.name);
		return -1;
	}
	return 0;
}

static int parse_genre_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_genre_t  g;

	memset(&g, 0, sizeof g);
	g.id   = u32le(r + 0x00);
	g.name = pdb_decode_string(r, 4, end);  /* Fixed: string IS at offset 4, not pointed to */

	if (dyn_push(arr, &g) != 0) {
		free(g.name);
		return -1;
	}
	return 0;
}

static int parse_label_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_label_t  l;

	memset(&l, 0, sizeof l);
	l.id   = u32le(r + 0x00);
	l.name = pdb_decode_string(r, 4, end);  /* Fixed: string IS at offset 4 */

	if (dyn_push(arr, &l) != 0) {
		free(l.name);
		return -1;
	}
	return 0;
}

static int parse_key_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_key_t    k;

	memset(&k, 0, sizeof k);
	k.id   = u32le(r + 0x00);
	k.name = pdb_decode_string(r, 8, end);  /* Fixed: string IS at offset 8 (after id + id2) */

	if (dyn_push(arr, &k) != 0) {
		free(k.name);
		return -1;
	}
	return 0;
}

static int parse_artwork_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_artwork_t a;

	memset(&a, 0, sizeof a);
	a.id   = u32le(r + 0x00);
	a.path = pdb_decode_string(r, u16le(r + 0x04), end);

	if (dyn_push(arr, &a) != 0) {
		free(a.path);
		return -1;
	}
	return 0;
}

static int parse_playlist_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_playlist_node_t n;

	memset(&n, 0, sizeof n);
	n.parent_id = u32le(r + 0x00);
	/* u32 unknown at 0x04 */
	/* u32 sort_order at 0x08 */
	n.id         = u32le(r + 0x0c);  /* Fixed: ID at 0x0c (12), not 0x08 */
	/* u32 raw_is_folder at 0x10 */
	n.is_folder  = (u32le(r + 0x10) != 0);  /* Fixed: read as u32, not u8 at 0x04 */
	n.name       = pdb_decode_string(r, 20, end);  /* Fixed: string IS at offset 20, not pointed to */

	if (dyn_push(arr, &n) != 0) {
		free(n.name);
		return -1;
	}
	return 0;
}

static int parse_playlist_entry_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	(void)end;  /* fixed-field row only; no offset/length reads */
	pdb_playlist_entry_t e;

	memset(&e, 0, sizeof e);
	e.entry_index = u32le(r + 0x00);
	e.track_id    = u32le(r + 0x04);
	e.playlist_id = u32le(r + 0x08);
	return dyn_push(arr, &e);
}

static int parse_history_playlist_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	pdb_history_playlist_t  h;

	memset(&h, 0, sizeof h);
	h.id   = u32le(r + 0x00);
	h.name = pdb_decode_string(r, u16le(r + 0x04), end);

	if (dyn_push(arr, &h) != 0) {
		free(h.name);
		return -1;
	}
	return 0;
}

static int parse_history_entry_row(const uint8_t *r, const uint8_t *end, dyn_array_t *arr)
{
	(void)end;  /* fixed-field row only; no offset/length reads */
	pdb_history_entry_t  e;

	memset(&e, 0, sizeof e);
	e.entry_index = u32le(r + 0x00);
	e.track_id    = u32le(r + 0x04);
	e.playlist_id = u32le(r + 0x08);
	return dyn_push(arr, &e);
}

//
// Find the table index for a given pdb_table_type_t
// Searches the table pointer array for matching type field.
//

static int find_table_index(const pdb_db_t *db, pdb_table_type_t type,
                             uint32_t *out_index)
{
	const pdb_file_header_t *fhdr = (const pdb_file_header_t *)db->data;
	const pdb_table_ptr_t   *tptrs = (const pdb_table_ptr_t *)
	                                  (db->data + sizeof(pdb_file_header_t));

	for (uint32_t i = 0; i < fhdr->num_tables; i++) {
		if (tptrs[i].type == (uint32_t)type) {
			*out_index = i;
			return 0;
		}
	}

	return -1;  /* not found */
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

	/*
	 * num_tables is attacker-controlled: the table pointer array
	 * (num_tables * 16 bytes, starting right after the 28-byte header)
	 * must lie entirely within the mapped file, otherwise every
	 * tptrs[i] access in find_table_index/walk_table reads out of bounds.
	 */
	if ((uint64_t)db->num_tables * sizeof(pdb_table_ptr_t) >
	    db->data_len - sizeof(pdb_file_header_t)) {
		fprintf(stderr, "pdb_open: implausible table count %u\n", db->num_tables);
		free(db->data);
		free(db);
		return NULL;
	}

	/* parse every table */

#define PARSE_TABLE(TYPE, FIELD, PARSER, ELEM_TYPE) \
	do { \
		uint32_t    tidx; \
		dyn_array_t arr = { NULL, 0, 0, sizeof(ELEM_TYPE) }; \
		if (find_table_index(db, TYPE, &tidx) == 0) \
			walk_table(db, tidx, PARSER, &arr); \
		db->FIELD     = arr.data; \
		db->num_##FIELD = arr.count; \
	} while (0)

	PARSE_TABLE(PDB_TABLE_TRACKS,          tracks,            parse_track_row,     pdb_track_t);
	PARSE_TABLE(PDB_TABLE_ARTISTS,         artists,           parse_artist_row,    pdb_artist_t);
	PARSE_TABLE(PDB_TABLE_ALBUMS,          albums,            parse_album_row,     pdb_album_t);
	PARSE_TABLE(PDB_TABLE_GENRES,          genres,            parse_genre_row,     pdb_genre_t);
	PARSE_TABLE(PDB_TABLE_LABELS,          labels,            parse_label_row,     pdb_label_t);
	PARSE_TABLE(PDB_TABLE_KEYS,            keys,              parse_key_row,       pdb_key_t);
	PARSE_TABLE(PDB_TABLE_ARTWORK,         artworks,          parse_artwork_row,   pdb_artwork_t);
	PARSE_TABLE(PDB_TABLE_PLAYLIST_TREE,   playlist_nodes,    parse_playlist_row,  pdb_playlist_node_t);
	PARSE_TABLE(PDB_TABLE_PLAYLIST_ENTRY,  playlist_entries,  parse_playlist_entry_row, pdb_playlist_entry_t);
	PARSE_TABLE(PDB_TABLE_HISTORY_PLAYLIST,history_playlists, parse_history_playlist_row, pdb_history_playlist_t);
	PARSE_TABLE(PDB_TABLE_HISTORY_ENTRY,   history_entries,   parse_history_entry_row, pdb_history_entry_t);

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

const pdb_genre_t *pdb_find_genre(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_genres; i++) {
		if (db->genres[i].id == id)
			return &db->genres[i];
	}

	return NULL;
}

const pdb_label_t *pdb_find_label(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_labels; i++) {
		if (db->labels[i].id == id)
			return &db->labels[i];
	}

	return NULL;
}

const pdb_key_t *pdb_find_key(const pdb_db_t *db, uint32_t id)
{
	for (size_t i = 0; i < db->num_keys; i++) {
		if (db->keys[i].id == id)
			return &db->keys[i];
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
	default: {
		static char buf[8];
		snprintf(buf, sizeof buf, "0x%02x", file_type);
		return buf;
	}
	}
}

//
// Playback
//

int pdb_play_track(const char *USB_ROOT, const pdb_track_t *TRACK)
{
	if (!USB_ROOT || !TRACK || !TRACK->file_path) {
		fprintf(stderr, "pdb_play_track: invalid arguments\n");
		return -1;
	}

	char FULL_PATH[8192];
	size_t ROOT_LEN = strlen(USB_ROOT);
	size_t FILE_LEN = strlen(TRACK->file_path);

	if (ROOT_LEN == 0 || FILE_LEN == 0 || ROOT_LEN + FILE_LEN >= sizeof(FULL_PATH)) {
		fprintf(stderr, "pdb_play_track: path too long\n");
		return -1;
	}

	memcpy(FULL_PATH, USB_ROOT, ROOT_LEN);

	if (FULL_PATH[ROOT_LEN - 1] == '/')
		ROOT_LEN--;

	memcpy(FULL_PATH + ROOT_LEN, TRACK->file_path, FILE_LEN + 1);

	if (access(FULL_PATH, R_OK) != 0) {
		fprintf(stderr, "pdb_play_track: cannot access '%s'\n", FULL_PATH);
		return -1;
	}

	printf("Playing: %s\n", TRACK->title ? TRACK->title : "(untitled)");
	printf("File:    %s\n", FULL_PATH);

	pid_t PID = fork();

	if (PID == -1) {
		perror("fork");
		return -1;
	}

	if (PID == 0) {
		/*
		 * execlp resolves "mplayer" via PATH; pin PATH to trusted
		 * system directories first so a caller-controlled PATH cannot
		 * redirect playback to an attacker-planted binary.
		 */
		setenv("PATH", "/usr/local/bin:/usr/bin:/bin", 1);
		execlp("mplayer", "mplayer", "-quiet", FULL_PATH, (char *)NULL);
		perror("execlp: mplayer");
		_exit(127);
	}

	int STATUS;

	if (waitpid(PID, &STATUS, 0) == -1) {
		perror("waitpid");
		return -1;
	}

	if (WIFEXITED(STATUS) && WEXITSTATUS(STATUS) == 0)
		return 0;

	fprintf(stderr, "mplayer exited with status %d\n", WEXITSTATUS(STATUS));
	return -1;
}
