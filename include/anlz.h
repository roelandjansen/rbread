/*
 * anlz.h — Pioneer rekordbox ANLZ analysis file format definitions
 *
 * Files: PIONEER/USBANLZ/<XX>/<YYYYYYYY>/ANLZ0000.DAT  (all players)
 *                                          ANLZ0000.EXT  (Nexus 2+)
 *                                          ANLZ0000.2EX  (CDJ-3000+)
 *
 * Reference: https://djl-analysis.deepsymmetry.org/rekordbox-export-analysis/anlz.html
 *
 * The file starts with a PMAI header, followed by tagged sections.
 * Each section has a 4-char type code, header length, and body length.
 */

#ifndef ANLZ_H
#define ANLZ_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

//
// File magic
//

#define ANLZ_FILE_MAGIC  "PMAI"

//
// Section type codes (4-byte ASCII)
//

#define ANLZ_TAG_BEAT_GRID        "PQTZ"  /* beat grid data */
#define ANLZ_TAG_CUE_LIST         "PCOB"  /* cue points and loops (v1) */
#define ANLZ_TAG_CUE_LIST_EXT     "PCO2"  /* cue points and loops (v2, Nexus 2) */
#define ANLZ_TAG_PATH             "PPTH"  /* file path of the audio track */
#define ANLZ_TAG_VBR_INDEX        "PVBR"  /* seek index for VBR MP3 */
#define ANLZ_TAG_WAVEFORM_SMALL   "PWAV"  /* 1-color waveform preview (legacy) */
#define ANLZ_TAG_WAVEFORM_LARGE   "PWV2"  /* 1-color waveform detail (legacy) */
#define ANLZ_TAG_COLOR_PREVIEW    "PWV4"  /* color waveform preview (EXT) */
#define ANLZ_TAG_COLOR_WAVEFORM   "PWV5"  /* color waveform detail (EXT) */
#define ANLZ_TAG_SONG_STRUCTURE   "PSSI"  /* phrase/song structure (EXT, Nexus 2+) */

//
// Cue point types
//

typedef enum {
	ANLZ_CUE_MEMORY   = 1,  /* memory cue */
	ANLZ_CUE_HOT      = 2,  /* hot cue (A–H or beyond) */
} anlz_cue_type_t;

//
// Packed file header (immediately at offset 0)
//

typedef struct __attribute__((packed)) {
	char     magic[4];          /* "PMAI" */
	uint32_t len_header;        /* length of this header, usually 0x1c */
	uint32_t len_file;          /* total file size in bytes */
	uint8_t  unknown[16];
} anlz_file_header_t;

//
// Section header (precedes every tagged section)
//

typedef struct __attribute__((packed)) {
	char     tag[4];            /* section type code, e.g. "PBPM" */
	uint32_t len_header;        /* bytes in this section's header */
	uint32_t len_tag;           /* total bytes in tag including header */
} anlz_section_header_t;

//
// Beat grid entry
//

typedef struct __attribute__((packed)) {
	uint16_t beat_within_bar;   /* 1–4 */
	uint16_t tempo_bpm100;      /* BPM × 100 */
	uint32_t time_ms;           /* millisecond position of this beat */
} anlz_beat_t;

//
// Beat grid section body (follows section header)
//

typedef struct __attribute__((packed)) {
	uint32_t unknown0;
	uint32_t unknown1;
	uint32_t num_beats;
	uint32_t unknown2;
	/* followed by num_beats × anlz_beat_t */
} anlz_beat_grid_body_t;

//
// Cue List section header (PCOB / PCO2). len_header for PCOB is 0x18 (24),
// for PCO2 it is 0x14 (20); the body (cue entries) starts at that offset.
// A file normally carries up to two sections of a given tag: one with
// type 0 (memory points/loops) and one with type 1 (hot cues/loops).
// Entries of different types must not be mixed within a single section.
//

#define ANLZ_CUE_LIST_HDR_LEN      0x18   /* PCOB header length */
#define ANLZ_CUE_LIST_EXT_HDR_LEN  0x14   /* PCO2 header length */

//
// Cue entry (v1, inside PCOB sections). Fixed 56 (0x38) bytes.
//
//   0x00 tag[4] "PCPT"   0x04 len_header(=0x1c)  0x08 len_entry(=0x38)
//   0x0c hot_cue[4]      (0 = memory cue, 1-8 = hot cue slot A-H)
//   0x10 status[4]       (0 = normal, 4 = active loop)
//   0x14 unknown[4]      (always 0x00100000)
//   0x18 order_first[2]  0x1a order_last[2]  (sort order hints)
//   0x1c type[1]         (1 = position, 2 = loop)
//   0x1d unknown[3]      (always 0x0003e8)
//   0x20 time_ms[4]
//   0x24 loop_time_ms[4] (only meaningful if type == 2)
//   0x28 unknown[16]
//

typedef struct __attribute__((packed)) {
	char     tag[4];            /* "PCPT" */
	uint32_t len_header;        /* = 0x1c (28) */
	uint32_t len_entry;         /* = 0x38 (56) */
	uint32_t hot_cue;           /* 0x0c: 0 = memory cue; 1-8 = hot cue slot A-H */
	uint32_t status;            /* 0x10: 0 = normal, 4 = active loop */
	uint32_t unknown0;          /* 0x14: always 0x00100000 */
	uint16_t order_first;       /* 0x18 */
	uint16_t order_last;        /* 0x1a */
	uint8_t  type;              /* 0x1c: 1 = position, 2 = loop */
	uint8_t  unknown1[3];       /* 0x1d: always 0x0003e8 */
	uint32_t time_ms;           /* 0x20 */
	uint32_t loop_time_ms;      /* 0x24: valid only if type == 2 */
	uint8_t  unknown2[16];      /* 0x28 */
} anlz_cue_entry_t;

//
// Cue entry (v2 / extended, inside PCO2 sections — Nexus 2+). Variable
// length; len_entry gives the true size, since comment text and the
// trailing color bytes are only present when the entry is complete.
//
//   0x00 tag[4] "PCP2"    0x04 len_header(=0x10)  0x08 len_entry
//   0x0c hot_cue[4]       (0 = memory cue, 1-8 = hot cue slot A-H)
//   0x10 type[1]          (1 = position, 2 = loop)
//   0x11 unknown[3]       (always 0x0003e8)
//   0x14 time_ms[4]       0x18 loop_time_ms[4] (only if type == 2)
//   0x1c color_id[1]      (memory point color, unused for hot cues)
//   0x1d unknown[7]       (first byte usually 0x01, rest 0x00)
//   0x24 loop_numerator[2]   0x26 loop_denominator[2]
//   0x28 len_comment[4]
//   0x2c comment          (len_comment bytes, UTF-16BE + trailing NUL)
//   ...  color_code[1] color_r[1] color_g[1] color_b[1]  (right after comment)
//

typedef struct __attribute__((packed)) {
	char     tag[4];            /* "PCP2" */
	uint32_t len_header;        /* = 0x10 (16) */
	uint32_t len_entry;
	uint32_t hot_cue;            /* 0x0c */
	uint8_t  type;                /* 0x10: 1 = position, 2 = loop */
	uint8_t  unknown0[3];        /* 0x11: always 0x0003e8 */
	uint32_t time_ms;             /* 0x14 */
	uint32_t loop_time_ms;        /* 0x18 */
	uint8_t  color_id;            /* 0x1c */
	uint8_t  unknown1[7];         /* 0x1d */
	uint16_t loop_numerator;      /* 0x24 */
	uint16_t loop_denominator;    /* 0x26 */
	uint32_t len_comment;         /* 0x28 */
	/* followed by len_comment bytes of UTF-16BE text, then
	 * color_code[1] color_r[1] color_g[1] color_b[1] */
} anlz_cue_entry_ext_t;

//
// In-memory cue point (normalized from both v1 and v2)
//

typedef struct {
	uint8_t  hot_cue;           /* 0 = memory cue, 1-N = hot cue slot */
	uint8_t  type;                /* anlz_cue_type_t */
	uint8_t  is_loop;              /* 1 if this cue stores a loop */
	uint32_t time_ms;
	uint32_t loop_time_ms;         /* valid only if is_loop */
	uint8_t  color_id;              /* memory point color id (v2 only) */
	uint8_t  color_r;
	uint8_t  color_g;
	uint8_t  color_b;
	char    *comment;                /* may be NULL, v2 only */
} anlz_cue_t;

//
// Waveform preview data (PWAV, 400 single-byte columns)
//

#define ANLZ_WAVEFORM_PREVIEW_COLS  400

typedef struct {
	uint8_t  cols[ANLZ_WAVEFORM_PREVIEW_COLS];
} anlz_waveform_preview_t;

//
// Top-level ANLZ file handle
//

typedef struct {
	uint8_t  *data;
	size_t    data_len;

	char     *track_path;       /* from PPTH section */

	anlz_beat_t *beats;
	uint32_t     num_beats;

	anlz_cue_t  *cues;
	uint32_t     num_cues;

	anlz_waveform_preview_t  *waveform_preview;  /* NULL if not present */
} anlz_file_t;

//
// Public API
//

/*
 * Load and parse a .DAT or .EXT ANLZ file.
 * Returns NULL on error; caller must free with anlz_free().
 */
anlz_file_t *anlz_open(const char *path);

/*
 * Free all memory associated with an ANLZ handle.
 */
void anlz_free(anlz_file_t *anlz);

/*
 * Find the beat entry closest to a given millisecond position.
 * Returns NULL if no beat grid is present.
 */
const anlz_beat_t *anlz_beat_at(const anlz_file_t *anlz, uint32_t time_ms);

/*
 * Get the BPM at a given millisecond position (returns 0.0 if unavailable).
 */
float anlz_bpm_at(const anlz_file_t *anlz, uint32_t time_ms);

//
// Writing
//

/*
 * Replace every cue point in an ANLZ file on disk with the given set,
 * rewriting its cue-list section(s) (PCOB for .DAT, PCO2 for .EXT/.2EX;
 * chosen by whichever sections the file already contains, falling back
 * to the file extension if it has none). Memory points (hot_cue == 0)
 * and hot cues (hot_cue > 0) are written as separate sections per the
 * on-disk format; every other section (beat grid, waveform, path, ...)
 * is copied through unchanged.
 *
 * The legacy v1 (PCOB, ".DAT") entry format has no fields for color or
 * comment text at all, so writing to a ".DAT" file always drops those
 * even if CUES carries them; write the matching ".EXT" file as well to
 * preserve them, since v2 (PCO2) supports both.
 *
 * Before touching PATH: the rebuilt file is re-parsed in memory and the
 * resulting cues are compared against CUES/NUM_CUES (color/comment only
 * checked when writing v2); on any mismatch nothing is written. The
 * existing file is preserved as PATH ".bak" (overwriting any previous
 * backup) before the new file replaces it.
 *
 * Returns 0 on success, -1 on error (nothing on disk is modified).
 */
int anlz_write_cues(const char *path, const anlz_cue_t *cues, uint32_t num_cues);

#ifdef __cplusplus
}
#endif

#endif /* ANLZ_H */
