/*
 * setting.h — Pioneer rekordbox My-Setting file format definitions
 *
 * Files on a rekordbox USB export:
 *   PIONEER/MYSETTING.DAT       CDJ player settings
 *   PIONEER/MYSETTING2.DAT      CDJ player settings (extended)
 *   PIONEER/DEVSETTING.DAT      device/firmware settings
 *   PIONEER/DJMMYSETTING.DAT    DJM mixer settings
 *
 * References:
 *   https://pyrekordbox.readthedocs.io/en/stable/formats/mysetting.html
 *   https://holzhaus.github.io/rekordcrate/rekordcrate/setting/struct.Setting.html
 *
 * All multi-byte integers are little-endian.
 * All four files share the same 104-byte file header layout.
 *
 * Enum values are offset from 0x80 for CDJ-900NXS-generation devices.
 * CDJ-3000 (brand "AlphaThe") uses 0x00-based encoding for some fields;
 * see per-field comments.  preamble[4] = 0x03 on CDJ-3000, 0x02 on 900NXS.
 */

#ifndef SETTING_H
#define SETTING_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

//
// File header (bytes 0–103, shared by all four setting files)
//

/*
 * Byte 0: combined length of the three string fields (always 0x60 = 96).
 * Bytes 1–3: always zero.  Together the four bytes form a LE uint32.
 * brand    [4 ..  35] — null-terminated ASCII, padded with spaces or NUL
 *   Known values: "PIONEER" (CDJ-900NXS), "AlphaThe" (CDJ-3000/CDJ-3000X),
 *                 "PioneerDJ" (DJMMYSETTING), "PIONEER DJ" (DEVSETTING)
 * software [36 ..  67] — null-terminated ASCII (device model, e.g. "CDJ-3000")
 *   Note: AlphaTheta did not update this string for the CDJ-3000X revision;
 *   both CDJ-3000 and CDJ-3000X write "CDJ-3000" here.
 * version  [68 ..  99] — null-terminated ASCII version string
 * len_data [100.. 103] — LE uint32: byte length of the data body that follows
 *
 * Data body starts at offset 104.
 * Footer: last 4 bytes = 2-byte CRC16-XMODEM checksum (LE) + 2 zero bytes.
 *   For DJMMYSETTING.DAT the checksum covers all preceding bytes.
 *   For the other three files the checksum covers only the data body.
 */

#define SETTING_HEADER_SIZE      104
#define SETTING_STRING_FIELD_LEN  32

//
// MYSETTING.DAT data body — CDJ player settings (40 bytes)
//

typedef struct {
	/*
	 * Bytes 0–7: preamble.
	 *   [0..3] = 78 56 34 12 (magic)
	 *   [4]    = 0x02 (CDJ-900NXS generation) or 0x03 (CDJ-3000)
	 *   [5..7] = 00 00 00
	 */
	uint8_t  preamble[8];

	/*
	 * on_air_display:  0x80=off  0x81=on
	 * lcd_brightness:  0x81=1 … 0x85=5
	 * quantize:        0x80=off  0x81=on
	 * auto_cue_level:  0x80=−36dB … 0x87=−78dB  0x88=memory
	 * language:        0x80=english … 0x92=turkish  (see language() decoder)
	 * unknown_0d:      typically 0x00
	 * jog_ring_brightness:  0x80=off  0x81=dark  0x82=bright
	 * jog_ring_indicator:   0x80=off  0x81=on
	 * slip_flashing:        0x80=off  0x81=on
	 * unknown_11[3]:   typically 0x00
	 * disc_slot_illumination: 0x80=off  0x81=dark  0x82=bright
	 *   CDJ-3000 has no disc slot; this field is always 0x00.
	 * eject_lock:      0x80=unlock  0x81=lock
	 * sync:            0x80=off  0x81=on
	 * play_mode:       0x80=continue  0x81=single
	 * quantize_beat_value: 0x80=1  0x81=1/2  0x82=1/4  0x83=1/8
	 * hotcue_autoload: 0x80=off  0x81=on  0x83=rekordbox
	 * hotcue_color:    0x80=off  0x81=on
	 * unknown_1b[2]:   always 0x00
	 * needle_lock:
	 *   CDJ-900NXS: 0x80=unlock  0x81=lock
	 *   CDJ-3000:   0x00=unlock  0x01=lock
	 * unknown_1e[2]:   always 0x00
	 * time_mode:       0x80=elapsed  0x81=remain
	 * jog_mode:        0x80=cdj  0x81=vinyl
	 * auto_cue:        0x80=off  0x81=on
	 * master_tempo:    0x80=off  0x81=on
	 * tempo_range:     0x80=±6%  0x81=±10%  0x82=±16%  0x83=wide
	 * phase_meter:
	 *   CDJ-900NXS: 0x80=type1  0x81=type2
	 *   CDJ-3000:   0x00=type1  0x01=type2
	 * unknown_26[2]:   always 0x00
	 */
	uint8_t  on_air_display;
	uint8_t  lcd_brightness;
	uint8_t  quantize;
	uint8_t  auto_cue_level;
	uint8_t  language;
	uint8_t  unknown_0d;
	uint8_t  jog_ring_brightness;
	uint8_t  jog_ring_indicator;
	uint8_t  slip_flashing;
	uint8_t  unknown_11[3];
	uint8_t  disc_slot_illumination;
	uint8_t  eject_lock;
	uint8_t  sync;
	uint8_t  play_mode;
	uint8_t  quantize_beat_value;
	uint8_t  hotcue_autoload;
	uint8_t  hotcue_color;
	uint8_t  unknown_1b[2];
	uint8_t  needle_lock;
	uint8_t  unknown_1e[2];
	uint8_t  time_mode;
	uint8_t  jog_mode;
	uint8_t  auto_cue;
	uint8_t  master_tempo;
	uint8_t  tempo_range;
	uint8_t  phase_meter;
	uint8_t  unknown_26[2];
} __attribute__((packed)) setting_mysetting_t;

//
// MYSETTING2.DAT data body — CDJ player settings extended (40 bytes)
//

typedef struct {
	/*
	 * No preamble; body starts directly with settings.
	 *
	 * vinyl_speed_adjust:    0x80=touch+release  0x81=touch  0x82=release
	 * jog_display_mode:      0x80=auto  0x81=info  0x82=simple  0x83=artwork
	 * pad_button_brightness: 0x81=1  0x82=2  0x83=3  0x84=4
	 * jog_lcd_brightness:    0x81=1 … 0x85=5
	 * waveform_divisions:    0x80=time_scale  0x81=phrase
	 * key_display_format:    0x80=musical  0x81=camelot
	 *   CDJ-3000 only; 0x00 on CDJ-900NXS (field did not exist).
	 * waveform_color:        0x80=blue  0x81=rgb
	 *   CDJ-3000 only; 0x00 on CDJ-900NXS (field did not exist).
	 * unknown_07[3]:         always 0x00
	 * waveform:              0x80=waveform  0x81=phase_meter
	 * unknown_0b:            0x00 on CDJ-3000; 0x81 on CDJ-900NXS
	 * beat_jump_beat_value:  0x80=½  0x81=1  0x82=2  0x83=4
	 *                        0x84=8  0x85=16  0x86=32  0x87=64
	 * unknown_0d[19]:        always 0x00
	 */
	uint8_t  vinyl_speed_adjust;
	uint8_t  jog_display_mode;
	uint8_t  pad_button_brightness;
	uint8_t  jog_lcd_brightness;
	uint8_t  waveform_divisions;
	uint8_t  key_display_format;
	uint8_t  waveform_color;
	uint8_t  unknown_07[3];
	uint8_t  waveform;
	uint8_t  unknown_0b;
	uint8_t  beat_jump_beat_value;
	uint8_t  unknown_0d[19];
} __attribute__((packed)) setting_mysetting2_t;

//
// DJMMYSETTING.DAT data body — DJM mixer settings (52 bytes)
//

typedef struct {
	/*
	 * Bytes 0–11: preamble, typically 78 56 34 12 01 00 00 00 20 00 00 00.
	 *
	 * channel_fader_curve:       0x80=steep_top  0x81=linear  0x82=steep_bottom
	 * cross_fader_curve:         0x80=constant   0x81=slow_cut  0x82=fast_cut
	 * headphones_pre_eq:         0x80=post_eq    0x81=pre_eq
	 * headphones_mono_split:     0x80=stereo     0x81=mono_split
	 * beat_fx_quantize:          0x80=off        0x81=on
	 * mic_low_cut:               0x80=off        0x81=on
	 * talk_over_mode:            0x80=advanced   0x81=normal
	 * talk_over_level:           0x80=−24dB  0x81=−18dB  0x82=−12dB  0x83=−6dB
	 * midi_channel:              0x80=1 … 0x8F=16
	 * midi_button_type:          0x80=toggle  0x81=trigger
	 * display_brightness:        0x80=white  0x81=1 … 0x85=5
	 * indicator_brightness:      0x80=1  0x81=2  0x82=3
	 * channel_fader_curve_long:  0x80=exponential  0x81=smooth  0x82=linear
	 * unknown_19[5]:             non-zero on DJM-A9/DJM-900NXS2; meaning unknown
	 * unknown_1e[18]:            always 0x00
	 */
	uint8_t  preamble[12];
	uint8_t  channel_fader_curve;
	uint8_t  cross_fader_curve;
	uint8_t  headphones_pre_eq;
	uint8_t  headphones_mono_split;
	uint8_t  beat_fx_quantize;
	uint8_t  mic_low_cut;
	uint8_t  talk_over_mode;
	uint8_t  talk_over_level;
	uint8_t  midi_channel;
	uint8_t  midi_button_type;
	uint8_t  display_brightness;
	uint8_t  indicator_brightness;
	uint8_t  channel_fader_curve_long;
	uint8_t  unknown_19[5];
	uint8_t  unknown_1e[18];
} __attribute__((packed)) setting_djmmysetting_t;

//
// DEVSETTING.DAT data body — device/firmware settings (32 bytes)
//

typedef struct {
	/*
	 * Bytes 0–7: preamble, typically 78 56 34 12 01 00 00 00.
	 * Bytes 8–13: non-zero fields; meaning not fully documented.
	 *   [8]  = 0x01..0x03: unknown
	 *   [9]  = 0x01..0x03: unknown
	 *   [10] = 0x01..0x03: unknown
	 *   [11] = 0x01: unknown boolean
	 *   [12] = 0x01: unknown boolean
	 *   [13] = 0x01: unknown boolean
	 * Bytes 14–31: always 0x00.
	 *
	 * Raw bytes are preserved for forward-compatibility.
	 */
	uint8_t  raw[32];
} __attribute__((packed)) setting_devsetting_t;

//
// Parsed setting file handle
//

typedef enum {
	SETTING_TYPE_MYSETTING,
	SETTING_TYPE_MYSETTING2,
	SETTING_TYPE_DJMMYSETTING,
	SETTING_TYPE_DEVSETTING,
	SETTING_TYPE_UNKNOWN,
} setting_type_t;

typedef struct {
	setting_type_t  type;

	char  brand[SETTING_STRING_FIELD_LEN + 1];
	char  software[SETTING_STRING_FIELD_LEN + 1];
	char  version[SETTING_STRING_FIELD_LEN + 1];

	uint32_t  len_data;

	union {
		setting_mysetting_t    mysetting;
		setting_mysetting2_t   mysetting2;
		setting_djmmysetting_t djmmysetting;
		setting_devsetting_t   devsetting;
	} body;
} setting_t;

//
// Public API
//

/*
 * Load and parse a My-Setting file (MYSETTING.DAT, MYSETTING2.DAT,
 * DJMMYSETTING.DAT, or DEVSETTING.DAT).
 * The file type is inferred from the brand string in the header.
 * Returns NULL on error; caller must free with setting_free().
 */
setting_t *setting_open(const char *path);

/*
 * Free a setting handle.
 */
void setting_free(setting_t *s);

/*
 * Print a human-readable dump of all decoded settings to stdout.
 */
void setting_dump(const setting_t *s);

#ifdef __cplusplus
}
#endif

#endif /* SETTING_H */
