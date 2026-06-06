/*
 * setting.c — Pioneer rekordbox My-Setting file parser
 *
 * Parses MYSETTING.DAT, MYSETTING2.DAT, DJMMYSETTING.DAT, DEVSETTING.DAT
 * from PIONEER/ on a rekordbox USB export.
 */

#include "setting.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

//
// Internal helpers
//

static uint32_t u32le(const uint8_t *p)
{
	return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

/*
 * Copy a null-terminated, space-padded 32-byte field into a C string.
 * Strips trailing spaces and NUL-pads the destination.
 */
static void copy_string_field(char *dst, const uint8_t *src)
{
	int  last = -1;

	for (int i = 0; i < SETTING_STRING_FIELD_LEN; i++) {
		dst[i] = (char)src[i];

		if (src[i] != '\0' && src[i] != ' ')
			last = i;
	}

	dst[last + 1] = '\0';
}

/*
 * Infer the file type from the brand string.
 * DEVSETTING.DAT  → "PIONEER DJ"
 * DJMMYSETTING.DAT → "PioneerDJ"
 * MYSETTING.DAT and MYSETTING2.DAT both use "PIONEER"; len_data
 * distinguishes them (MYSETTING2 has a 0x00 preamble at byte 0 of
 * the body, but we use len_data as the primary discriminator).
 */
static setting_type_t infer_type(const char *brand, uint32_t len_data)
{
	if (strcmp(brand, "PIONEER DJ") == 0)
		return SETTING_TYPE_DEVSETTING;

	if (strcmp(brand, "PioneerDJ") == 0)
		return SETTING_TYPE_DJMMYSETTING;

	if (strcmp(brand, "PIONEER") == 0) {
		/*
		 * Both MYSETTING variants use "PIONEER".
		 * MYSETTING.DAT  data body = 40 bytes (0x28), preamble[0]=0x78.
		 * MYSETTING2.DAT data body = 40 bytes (0x28), preamble[0]=0x81.
		 * Discriminate on len_data; both are 40, so we rely on the
		 * caller passing the filename — but we only have the brand here.
		 * Use len_data=40 as MYSETTING; the caller overrides to
		 * MYSETTING2 when the filename matches.
		 */
		if (len_data == 40)
			return SETTING_TYPE_MYSETTING;
	}

	return SETTING_TYPE_UNKNOWN;
}

//
// Public API implementation
//

setting_t *setting_open(const char *path)
{
	FILE *f = fopen(path, "rb");

	if (!f) {
		fprintf(stderr, "setting_open: cannot open '%s': %s\n",
		        path, strerror(errno));
		return NULL;
	}

	fseek(f, 0, SEEK_END);
	long flen = ftell(f);
	rewind(f);

	if (flen < SETTING_HEADER_SIZE) {
		fprintf(stderr, "setting_open: '%s' too small (%ld bytes)\n",
		        path, flen);
		fclose(f);
		return NULL;
	}

	uint8_t *data = malloc((size_t)flen);

	if (!data) {
		fclose(f);
		return NULL;
	}

	if ((long)fread(data, 1, (size_t)flen, f) != flen) {
		fprintf(stderr, "setting_open: short read on '%s'\n", path);
		free(data);
		fclose(f);
		return NULL;
	}

	fclose(f);

	setting_t *s = calloc(1, sizeof *s);

	if (!s) {
		free(data);
		return NULL;
	}

	copy_string_field(s->brand,    data + 4);
	copy_string_field(s->software, data + 36);
	copy_string_field(s->version,  data + 68);
	s->len_data = u32le(data + 100);

	/* Infer type from brand */
	s->type = infer_type(s->brand, s->len_data);

	/*
	 * Override MYSETTING vs MYSETTING2 using the filename component.
	 * Any path containing "MYSETTING2" maps to the second variant.
	 */
	if (s->type == SETTING_TYPE_MYSETTING) {
		const char *base = strrchr(path, '/');
		base = base ? base + 1 : path;

		if (strncmp(base, "MYSETTING2", 10) == 0)
			s->type = SETTING_TYPE_MYSETTING2;
	}

	/* Validate data body fits */
	size_t expected_body;

	switch (s->type) {
	case SETTING_TYPE_MYSETTING:    expected_body = sizeof(setting_mysetting_t);    break;
	case SETTING_TYPE_MYSETTING2:   expected_body = sizeof(setting_mysetting2_t);   break;
	case SETTING_TYPE_DJMMYSETTING: expected_body = sizeof(setting_djmmysetting_t); break;
	case SETTING_TYPE_DEVSETTING:   expected_body = sizeof(setting_devsetting_t);   break;
	default:                        expected_body = 0;                               break;
	}

	if (expected_body > 0) {
		size_t avail = (size_t)flen - SETTING_HEADER_SIZE;

		if (avail < expected_body) {
			fprintf(stderr,
			        "setting_open: body too short in '%s' (%zu < %zu)\n",
			        path, avail, expected_body);
			free(data);
			free(s);
			return NULL;
		}

		memcpy(&s->body, data + SETTING_HEADER_SIZE, expected_body);
	}

	free(data);
	return s;
}

void setting_free(setting_t *s)
{
	free(s);
}

//
// Dump helpers
//

static const char *type_name(setting_type_t t)
{
	switch (t) {
	case SETTING_TYPE_MYSETTING:    return "MYSETTING.DAT";
	case SETTING_TYPE_MYSETTING2:   return "MYSETTING2.DAT";
	case SETTING_TYPE_DJMMYSETTING: return "DJMMYSETTING.DAT";
	case SETTING_TYPE_DEVSETTING:   return "DEVSETTING.DAT";
	default:                        return "unknown";
	}
}

static const char *onoff(uint8_t v)
{
	return (v == 0x81) ? "on" : "off";
}

static const char *brightness5(uint8_t v)
{
	switch (v) {
	case 0x81: return "1";
	case 0x82: return "2";
	case 0x83: return "3";
	case 0x84: return "4";
	case 0x85: return "5";
	default:   return "?";
	}
}

static const char *auto_cue_level(uint8_t v)
{
	switch (v) {
	case 0x80: return "-36 dB";
	case 0x81: return "-42 dB";
	case 0x82: return "-48 dB";
	case 0x83: return "-54 dB";
	case 0x84: return "-60 dB";
	case 0x85: return "-66 dB";
	case 0x86: return "-72 dB";
	case 0x87: return "-78 dB";
	case 0x88: return "memory";
	default:   return "?";
	}
}

static const char *language(uint8_t v)
{
	switch (v) {
	case 0x80: return "english";
	case 0x81: return "french";
	case 0x82: return "english (alt)";
	case 0x83: return "german";
	case 0x84: return "italian";
	case 0x85: return "dutch";
	case 0x86: return "spanish";
	case 0x87: return "russian";
	case 0x88: return "korean";
	case 0x89: return "chinese (simplified)";
	case 0x8a: return "chinese (traditional)";
	case 0x8b: return "japanese";
	case 0x8c: return "portuguese";
	case 0x8d: return "swedish";
	case 0x8e: return "czech";
	case 0x8f: return "hungarian";
	case 0x90: return "danish";
	case 0x91: return "greek";
	case 0x92: return "turkish";
	default:   return "?";
	}
}

static const char *jog_brightness(uint8_t v)
{
	switch (v) {
	case 0x00:
	case 0x80: return "off";
	case 0x81: return "dark";
	case 0x82: return "bright";
	default:   return "?";
	}
}

static const char *quantize_beat(uint8_t v)
{
	switch (v) {
	case 0x00:
	case 0x80: return "1 beat";
	case 0x81: return "1/2 beat";
	case 0x82: return "1/4 beat";
	case 0x83: return "1/8 beat";
	default:   return "?";
	}
}

static const char *hotcue_autoload(uint8_t v)
{
	switch (v) {
	case 0x00:
	case 0x80: return "off";
	case 0x81: return "on";
	case 0x83: return "rekordbox";
	default:   return "?";
	}
}

static const char *tempo_range(uint8_t v)
{
	switch (v) {
	case 0x80: return "±6%";
	case 0x81: return "±10%";
	case 0x82: return "±16%";
	case 0x83: return "wide";
	default:   return "?";
	}
}

static const char *vinyl_speed_adjust(uint8_t v)
{
	switch (v) {
	case 0x80: return "touch + release";
	case 0x81: return "touch";
	case 0x82: return "release";
	default:   return "?";
	}
}

static const char *jog_display_mode(uint8_t v)
{
	switch (v) {
	case 0x80: return "auto";
	case 0x81: return "info";
	case 0x82: return "simple";
	case 0x83: return "artwork";
	default:   return "?";
	}
}

static const char *beat_jump_value(uint8_t v)
{
	switch (v) {
	case 0x80: return "1/2";
	case 0x81: return "1";
	case 0x82: return "2";
	case 0x83: return "4";
	case 0x84: return "8";
	case 0x85: return "16";
	case 0x86: return "32";
	case 0x87: return "64";
	default:   return "?";
	}
}

static const char *fader_curve(uint8_t v)
{
	switch (v) {
	case 0x80: return "steep top";
	case 0x81: return "linear";
	case 0x82: return "steep bottom";
	default:   return "?";
	}
}

static const char *xfader_curve(uint8_t v)
{
	switch (v) {
	case 0x80: return "constant";
	case 0x81: return "slow cut";
	case 0x82: return "fast cut";
	default:   return "?";
	}
}

static const char *talk_over_level(uint8_t v)
{
	switch (v) {
	case 0x80: return "-24 dB";
	case 0x81: return "-18 dB";
	case 0x82: return "-12 dB";
	case 0x83: return "-6 dB";
	default:   return "?";
	}
}

static const char *display_brightness_djm(uint8_t v)
{
	switch (v) {
	case 0x80: return "white";
	case 0x81: return "1";
	case 0x82: return "2";
	case 0x83: return "3";
	case 0x84: return "4";
	case 0x85: return "5";
	default:   return "?";
	}
}

static const char *indicator_brightness(uint8_t v)
{
	switch (v) {
	case 0x80: return "1";
	case 0x81: return "2";
	case 0x82: return "3";
	default:   return "?";
	}
}

static const char *fader_curve_long(uint8_t v)
{
	switch (v) {
	case 0x80: return "exponential";
	case 0x81: return "smooth";
	case 0x82: return "linear";
	default:   return "?";
	}
}

//
// Dump body per type
//

static void dump_mysetting(const setting_mysetting_t *m)
{
	printf("  on_air_display        : %s\n",        onoff(m->on_air_display));
	printf("  lcd_brightness        : %s\n",        brightness5(m->lcd_brightness));
	printf("  quantize              : %s\n",        onoff(m->quantize));
	printf("  auto_cue_level        : %s\n",        auto_cue_level(m->auto_cue_level));
	printf("  language              : %s\n",        language(m->language));
	printf("  jog_ring_brightness   : %s\n",        jog_brightness(m->jog_ring_brightness));
	printf("  jog_ring_indicator    : %s\n",        onoff(m->jog_ring_indicator));
	printf("  slip_flashing         : %s\n",        onoff(m->slip_flashing));
	printf("  disc_slot_illumination: %s\n",        jog_brightness(m->disc_slot_illumination));
	printf("  eject_lock            : %s\n",        (m->eject_lock == 0x81) ? "lock" : "unlock");
	printf("  sync                  : %s\n",        onoff(m->sync));
	printf("  play_mode             : %s\n",        (m->play_mode == 0x81) ? "single" : "continue");
	printf("  quantize_beat_value   : %s\n",        quantize_beat(m->quantize_beat_value));
	printf("  hotcue_autoload       : %s\n",        hotcue_autoload(m->hotcue_autoload));
	printf("  hotcue_color          : %s\n",        onoff(m->hotcue_color));
	printf("  needle_lock           : %s\n",        (m->needle_lock == 0x81) ? "lock" : "unlock");
	printf("  time_mode             : %s\n",        (m->time_mode == 0x81) ? "remain" : "elapsed");
	printf("  jog_mode              : %s\n",        (m->jog_mode == 0x81) ? "vinyl" : "cdj");
	printf("  auto_cue              : %s\n",        onoff(m->auto_cue));
	printf("  master_tempo          : %s\n",        onoff(m->master_tempo));
	printf("  tempo_range           : %s\n",        tempo_range(m->tempo_range));
	printf("  phase_meter           : %s\n",        (m->phase_meter == 0x81) ? "type2" : "type1");
}

static void dump_mysetting2(const setting_mysetting2_t *m)
{
	printf("  vinyl_speed_adjust    : %s\n",  vinyl_speed_adjust(m->vinyl_speed_adjust));
	printf("  jog_display_mode      : %s\n",  jog_display_mode(m->jog_display_mode));
	printf("  pad_button_brightness : %s\n",  brightness5(m->pad_button_brightness));
	printf("  jog_lcd_brightness    : %s\n",  brightness5(m->jog_lcd_brightness));
	printf("  waveform_divisions    : %s\n",
	       (m->waveform_divisions == 0x81) ? "phrase" : "time scale");
	printf("  waveform              : %s\n",
	       (m->waveform == 0x81) ? "phase meter" : "waveform");
	printf("  beat_jump_beat_value  : %s\n",  beat_jump_value(m->beat_jump_beat_value));
}

static void dump_djmmysetting(const setting_djmmysetting_t *m)
{
	printf("  channel_fader_curve      : %s\n", fader_curve(m->channel_fader_curve));
	printf("  cross_fader_curve        : %s\n", xfader_curve(m->cross_fader_curve));
	printf("  headphones_pre_eq        : %s\n",
	       (m->headphones_pre_eq == 0x81) ? "pre EQ" : "post EQ");
	printf("  headphones_mono_split    : %s\n",
	       (m->headphones_mono_split == 0x81) ? "mono split" : "stereo");
	printf("  beat_fx_quantize         : %s\n", onoff(m->beat_fx_quantize));
	printf("  mic_low_cut              : %s\n", onoff(m->mic_low_cut));
	printf("  talk_over_mode           : %s\n",
	       (m->talk_over_mode == 0x81) ? "normal" : "advanced");
	printf("  talk_over_level          : %s\n", talk_over_level(m->talk_over_level));
	printf("  midi_channel             : %u\n", (unsigned)(m->midi_channel - 0x7f));
	printf("  midi_button_type         : %s\n",
	       (m->midi_button_type == 0x81) ? "trigger" : "toggle");
	printf("  display_brightness       : %s\n", display_brightness_djm(m->display_brightness));
	printf("  indicator_brightness     : %s\n", indicator_brightness(m->indicator_brightness));
	printf("  channel_fader_curve_long : %s\n", fader_curve_long(m->channel_fader_curve_long));
}

static void dump_devsetting(const setting_devsetting_t *d)
{
	printf("  raw (hex):");

	for (int i = 0; i < 32; i++) {
		if (i % 16 == 0)
			printf("\n    ");

		printf("%02x ", d->raw[i]);
	}

	printf("\n");
}

//
// Public: dump
//

void setting_dump(const setting_t *s)
{
	if (!s)
		return;

	printf("Setting file  : %s\n",  type_name(s->type));
	printf("  brand       : %s\n",  s->brand);
	printf("  software    : %s\n",  s->software);
	printf("  version     : %s\n",  s->version);
	printf("  data length : %u bytes\n", s->len_data);
	printf("\n");

	switch (s->type) {
	case SETTING_TYPE_MYSETTING:
		dump_mysetting(&s->body.mysetting);
		break;
	case SETTING_TYPE_MYSETTING2:
		dump_mysetting2(&s->body.mysetting2);
		break;
	case SETTING_TYPE_DJMMYSETTING:
		dump_djmmysetting(&s->body.djmmysetting);
		break;
	case SETTING_TYPE_DEVSETTING:
		dump_devsetting(&s->body.devsetting);
		break;
	default:
		printf("  (unknown format — cannot decode body)\n");
		break;
	}
}
