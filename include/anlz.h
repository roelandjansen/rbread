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
// Cue entry (v1, inside PCOB sections)
//

typedef struct __attribute__((packed)) {
	char     tag[4];            /* "PCPT" */
	uint32_t len_header;        /* +4,  = 28 */
	uint32_t len_entry;         /* +8,  = 56 */
	uint8_t  unknown0[3];       /* +12 */
	uint8_t  hot_cue;           /* +15: 0 = memory cue; 1–8 = hot cue slot A–H */
	uint32_t unknown1;          /* +16 */
	uint32_t unknown2;          /* +20 */
	uint32_t loop_time_ms;      /* +24: 0xffffffff if not a loop */
	uint32_t unknown3;          /* +28: color/flags */
	uint32_t time_ms;           /* +32: position in milliseconds */
	uint8_t  unknown4[20];      /* +36 */
} anlz_cue_entry_t;

//
// Cue entry (v2 / extended, inside PCO2 sections — Nexus 2+)
// Adds color and label support.
//

typedef struct __attribute__((packed)) {
	char     tag[4];            /* "PCP2" */
	uint32_t len_header;
	uint32_t len_entry;
	uint8_t  hot_cue;
	uint8_t  type;
	uint8_t  unknown0[2];
	uint32_t time_ms;
	uint32_t loop_time_ms;
	uint8_t  color_id;
	uint8_t  color_r;
	uint8_t  color_g;
	uint8_t  color_b;
	uint8_t  unknown1[6];
	uint16_t len_comment;
	/* followed by len_comment bytes of UTF-16LE text */
} anlz_cue_entry_ext_t;

//
// In-memory cue point (normalized from both v1 and v2)
//

typedef struct {
	uint8_t  hot_cue;           /* 0 = memory cue, 1–N = hot cue slot */
	uint8_t  type;              /* anlz_cue_type_t */
	uint32_t time_ms;
	uint32_t loop_time_ms;      /* 0xffffffff if not a loop */
	uint8_t  color_r;
	uint8_t  color_g;
	uint8_t  color_b;
	char    *comment;           /* may be NULL */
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

#ifdef __cplusplus
}
#endif

#endif /* ANLZ_H */
