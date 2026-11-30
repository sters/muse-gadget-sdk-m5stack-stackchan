"""Host checks for the StackChan body's wire formats and conversions."""
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent / "components" / "stackchan_body"
EXAMPLE = HERE.parent / "examples" / "my-stackchan"

HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stackchan_proto.h"
#include "stackchan_help.h"

static void test_scs_packets(void)
{
    /* WritePos(1, 460, 20, 0) as FTServo's SCSCL sends it. */
    const uint8_t params[7] = { SCS_REG_GOAL_POSITION, 0x01, 0xCC, 0x00, 0x14, 0x00, 0x00 };
    uint8_t pkt[SCS_PACKET_MAX];
    size_t n = scs_build(pkt, 1, SCS_INST_WRITE, params, sizeof(params));
    const uint8_t want[] = { 0xFF, 0xFF, 0x01, 0x09, 0x03, 0x2A, 0x01, 0xCC, 0x00, 0x14, 0x00, 0x00, 0xE7 };
    assert(n == sizeof(want) && memcmp(pkt, want, n) == 0);

    uint8_t too_many[SCS_PACKET_MAX] = { 0 };
    assert(scs_build(pkt, 1, SCS_INST_WRITE, too_many, sizeof(too_many)) == 0);

    /* A status packet with a two-byte position (0x01CC). */
    uint8_t status[] = { 0xFF, 0xFF, 0x02, 0x04, 0x00, 0x01, 0xCC, 0x00 };
    status[7] = (uint8_t)~(0x02 + 0x04 + 0x00 + 0x01 + 0xCC);
    assert(scs_parse_status(status, sizeof(status), 2, 2) == 0);
    assert(scs_parse_status(status, sizeof(status), 1, 2) == -1);   /* another servo */
    assert(scs_parse_status(status, sizeof(status), 2, 1) == -1);   /* wrong length */
    status[6] ^= 1;
    assert(scs_parse_status(status, sizeof(status), 2, 2) == -1);   /* checksum */

    uint8_t ack[] = { 0xFF, 0xFF, 0x01, 0x02, 0x20, 0x00 };
    ack[5] = (uint8_t)~(0x01 + 0x02 + 0x20);
    assert(scs_parse_status(ack, sizeof(ack), 1, 0) == 0x20);        /* the servo's error byte */
}

static void test_angles(void)
{
    /* hal_servo.cpp: raw = zero + tenths * 16 / 50. */
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, 0) == 460);
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, 128) == 460 + 410);
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, -128) == 460 - 410);
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, 500) == 460 + 410);
    assert(stackchan_deg_to_raw(&STACKCHAN_PITCH, 0) == 620 + 10);   /* clamped to 3 */
    assert(stackchan_deg_to_raw(&STACKCHAN_PITCH, 90) == 620 + 278); /* clamped to 87 */
    assert(stackchan_deg_to_raw(&STACKCHAN_PITCH, NAN) == 630);
    assert(fabsf(stackchan_raw_to_deg(&STACKCHAN_PITCH, 668) - 15.0f) < 1e-4f);
    for (int raw = 0; raw <= 1000; raw += 7) {
        float deg = stackchan_raw_to_deg(&STACKCHAN_YAW, raw);
        if (deg >= -128 && deg <= 128) assert(stackchan_deg_to_raw(&STACKCHAN_YAW, deg) == raw);
    }
    assert(stackchan_step_toward(0, 10, 3) == 3);
    assert(stackchan_step_toward(0, -10, 3) == -3);
    assert(stackchan_step_toward(9, 10, 3) == 10);
}

static void test_motions(void)
{
    assert(stackchan_motion_find("nod") && stackchan_motion_find("shake"));
    assert(!stackchan_motion_find("moonwalk") && !stackchan_motion_find(NULL));
    for (int i = 0; i < STACKCHAN_MOTION_COUNT; i++) {
        const stackchan_motion_t *m = &STACKCHAN_MOTIONS[i];
        assert(m->n_frames > 0);
        uint32_t total = 0;
        for (int f = 0; f < m->n_frames; f++) {
            const stackchan_keyframe_t *k = &m->frames[f];
            assert(k->speed >= 10 && k->speed <= 360 && k->hold_ms > 0);
            assert(isnan(k->yaw) || (k->yaw >= STACKCHAN_YAW.min_deg && k->yaw <= STACKCHAN_YAW.max_deg));
            assert(isnan(k->pitch) || (k->pitch >= STACKCHAN_PITCH.min_deg && k->pitch <= STACKCHAN_PITCH.max_deg));
            total += k->hold_ms;
        }
        assert(total >= 1000 && total <= 8000);   /* what stackchan.motion promises */
    }
}

static void test_leds(void)
{
    assert(stackchan_rgb565(0xFF, 0xFF, 0xFF) == 0xFFFF);
    assert(stackchan_rgb565(0xF8, 0, 0) == 0xF800);
    assert(stackchan_rgb565(0, 0xFC, 0) == 0x07E0);
    assert(stackchan_led_effect_find("rainbow") == STACKCHAN_LED_RAINBOW);
    assert(stackchan_led_effect_find("strobe") == -1);

    const uint8_t base[3] = { 160, 80, 0 };
    uint8_t out[3];
    stackchan_led_effect_color(STACKCHAN_LED_SOLID, base, 12345, out);
    assert(memcmp(out, base, 3) == 0);
    stackchan_led_effect_color(STACKCHAN_LED_BLINK, base, 100, out);
    assert(memcmp(out, base, 3) == 0);
    stackchan_led_effect_color(STACKCHAN_LED_BLINK, base, 600, out);
    assert(out[0] == 0 && out[1] == 0 && out[2] == 0);
    stackchan_led_effect_color(STACKCHAN_LED_PULSE, base, 0, out);
    assert(out[0] == 16);                     /* 10% at the start of a breath */
    stackchan_led_effect_color(STACKCHAN_LED_PULSE, base, 1000, out);
    assert(out[0] == 160 && out[1] == 80);    /* full halfway */
    for (uint32_t t = 0; t < 3000; t += 37) {
        stackchan_led_effect_color(STACKCHAN_LED_RAINBOW, base, t, out);
        int hi = out[0] > out[1] ? out[0] : out[1];
        hi = hi > out[2] ? hi : out[2];
        assert(hi == 160);                    /* never brighter than asked */
    }
}

static stackchan_gesture_t feed(stackchan_touch_tracker_t *t, uint8_t output)
{
    uint8_t zones[3];
    stackchan_touch_zones(output, zones);
    return stackchan_touch_update(t, zones);
}

static void test_touch(void)
{
    uint8_t zones[3];
    stackchan_touch_zones(0x39, zones);   /* 0b00111001: 1, 2, 3 */
    assert(zones[0] == 1 && zones[1] == 2 && zones[2] == 3);

    stackchan_touch_tracker_t t;
    stackchan_touch_reset(&t);
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_NONE);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_NONE);            /* zone 0, not yet held */
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_NONE);            /* a flicker: no press */
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_NONE);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_NONE);
    assert(feed(&t, 0x01) == STACKCHAN_GESTURE_PRESS);           /* the third read in a row */
    assert(feed(&t, 0x07) == STACKCHAN_GESTURE_NONE);            /* zones 0 and 1: delta 25 */
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_RELEASE);
    feed(&t, 0x03);
    feed(&t, 0x03);
    assert(feed(&t, 0x0c) == STACKCHAN_GESTURE_PRESS);           /* moving on to zone 1 */
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_SWIPE_FORWARD);   /* zone 2, from zone 0 */
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_NONE);
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_RELEASE);
    feed(&t, 0x30);
    feed(&t, 0x30);
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_PRESS);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_SWIPE_BACKWARD);
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_RELEASE);
    for (int i = 0; i < 50; i++) {
        assert(feed(&t, i % 2 ? 0x3f : 0x2a) == STACKCHAN_GESTURE_NONE);   /* a misread: every zone */
    }
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_NONE);
    assert(!strcmp(stackchan_gesture_name(STACKCHAN_GESTURE_SWIPE_BACKWARD), "swipe_backward"));

    stackchan_touch_zones(0x03, zones);
    stackchan_touch_resume(&t, zones);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_NONE);            /* the same hand: no new press */
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_SWIPE_FORWARD);
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_RELEASE);
    stackchan_touch_zones(0x00, zones);
    stackchan_touch_resume(&t, zones);
    feed(&t, 0x03);
    feed(&t, 0x03);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_PRESS);

    stackchan_touch_zones(0x2a, zones);
    assert(stackchan_touch_all_zones(zones));
    stackchan_touch_zones(0x0f, zones);
    assert(!stackchan_touch_all_zones(zones));
}

static void test_sd_path(void)
{
    char out[32];
    assert(stackchan_sd_path("/sdcard", "", out, sizeof(out)) && !strcmp(out, "/sdcard"));
    assert(stackchan_sd_path("/sdcard", "/", out, sizeof(out)) && !strcmp(out, "/sdcard"));
    assert(stackchan_sd_path("/sdcard", "notes/a.txt", out, sizeof(out)) && !strcmp(out, "/sdcard/notes/a.txt"));
    assert(stackchan_sd_path("/sdcard", "//notes///a.txt/", out, sizeof(out)) && !strcmp(out, "/sdcard/notes/a.txt"));
    assert(stackchan_sd_path("/sdcard", ".hidden", out, sizeof(out)) && !strcmp(out, "/sdcard/.hidden"));
    assert(stackchan_sd_path("/sdcard", "a..b", out, sizeof(out)) && !strcmp(out, "/sdcard/a..b"));
    assert(!stackchan_sd_path("/sdcard", "..", out, sizeof(out)));
    assert(!stackchan_sd_path("/sdcard", "notes/../../etc", out, sizeof(out)));
    assert(!stackchan_sd_path("/sdcard", "./a", out, sizeof(out)));
    assert(!stackchan_sd_path("/sdcard", "a\\b", out, sizeof(out)));
    assert(!stackchan_sd_path("/sdcard", "a\nb", out, sizeof(out)));
    assert(!stackchan_sd_path("/sdcard", "this/path/is/much/too/long/for/it", out, sizeof(out)));
    assert(!stackchan_sd_path("/sdcard", NULL, out, sizeof(out)));
}

static void test_utf8(void)
{
    const uint8_t ascii[] = "hello";
    assert(stackchan_utf8_prefix(ascii, 5) == 5);
    const uint8_t kana[] = { 0xE3, 0x81, 0x82, 0xE3, 0x81, 0x84 };   /* "あい" */
    assert(stackchan_utf8_prefix(kana, 6) == 6);
    assert(stackchan_utf8_prefix(kana, 5) == 3);                       /* cut inside "い" */
    assert(stackchan_utf8_prefix(kana, 4) == 3);
    const uint8_t emoji[] = { 0xF0, 0x9F, 0x98, 0x80 };
    assert(stackchan_utf8_prefix(emoji, 4) == 4);
    const uint8_t bad[] = { 'a', 0xFF, 'b' };
    assert(stackchan_utf8_prefix(bad, 3) == -1);
    const uint8_t overlong[] = { 0xC0, 0xAF };
    assert(stackchan_utf8_prefix(overlong, 2) == -1);
    const uint8_t surrogate[] = { 0xED, 0xA0, 0x80 };
    assert(stackchan_utf8_prefix(surrogate, 3) == -1);
    const uint8_t nul[] = { 'a', 0, 'b' };
    assert(stackchan_utf8_prefix(nul, 3) == -1);
    const uint8_t broken_tail[] = { 'a', 0xE3, 'b' };
    assert(stackchan_utf8_prefix(broken_tail, 3) == -1);
}

static void test_audio_kind(void)
{
    const uint8_t wav[12] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E' };
    const uint8_t riff_avi[12] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'A', 'V', 'I', ' ' };
    const uint8_t ogg[4] = { 'O', 'g', 'g', 'S' };
    const uint8_t flac[4] = { 'f', 'L', 'a', 'C' };
    const uint8_t m4a[8] = { 0, 0, 0, 0x20, 'f', 't', 'y', 'p' };
    const uint8_t id3[3] = { 'I', 'D', '3' };
    const uint8_t mp3_sync[2] = { 0xFF, 0xFB };   /* MPEG-1 layer III */
    const uint8_t adts[2] = { 0xFF, 0xF1 };       /* layer bits 00 */
    const uint8_t text[4] = { 'h', 'i', '!', '\n' };
    assert(stackchan_audio_kind(wav, 12) == STACKCHAN_AUDIO_WAV);
    assert(stackchan_audio_kind(wav, 11) == STACKCHAN_AUDIO_UNKNOWN);
    assert(stackchan_audio_kind(riff_avi, 12) == STACKCHAN_AUDIO_UNKNOWN);
    assert(stackchan_audio_kind(ogg, 4) == STACKCHAN_AUDIO_OGG);
    assert(stackchan_audio_kind(flac, 4) == STACKCHAN_AUDIO_FLAC);
    assert(stackchan_audio_kind(m4a, 8) == STACKCHAN_AUDIO_M4A);
    assert(stackchan_audio_kind(id3, 3) == STACKCHAN_AUDIO_MP3);
    assert(stackchan_audio_kind(mp3_sync, 2) == STACKCHAN_AUDIO_MP3);
    assert(stackchan_audio_kind(adts, 2) == STACKCHAN_AUDIO_AAC);
    assert(stackchan_audio_kind(text, 4) == STACKCHAN_AUDIO_UNKNOWN);
    assert(stackchan_audio_kind(NULL, 0) == STACKCHAN_AUDIO_UNKNOWN);
    assert(!strcmp(stackchan_audio_kind_name(STACKCHAN_AUDIO_OGG), "ogg"));
}

static void test_pcm_to_mono(void)
{
    int16_t out[4];
    const int16_t stereo16[4] = { 1000, 3000, -32768, -32768 };
    assert(stackchan_pcm_to_mono((const uint8_t *)stereo16, sizeof(stereo16), 16, 2, out) == 2);
    assert(out[0] == 2000 && out[1] == -32768);
    const uint8_t u8[3] = { 128, 255, 0 };
    assert(stackchan_pcm_to_mono(u8, 3, 8, 1, out) == 3);
    assert(out[0] == 0 && out[1] == 127 * 256 && out[2] == -32768);
    const uint8_t s24[6] = { 0x00, 0x00, 0x80, 0xFF, 0xFF, 0x7F };   /* min, max */
    assert(stackchan_pcm_to_mono(s24, 6, 24, 1, out) == 2);
    assert(out[0] == -32768 && out[1] == 32767);
    const uint8_t s32[4] = { 0x00, 0x00, 0x00, 0x40 };   /* +0.5 */
    assert(stackchan_pcm_to_mono(s32, 4, 32, 1, out) == 1 && out[0] == 16384);
    assert(stackchan_pcm_to_mono(s32, 3, 16, 2, out) == 0);   /* a partial frame isn't one */
    assert(stackchan_pcm_to_mono(s32, 4, 12, 1, out) == 0);
    assert(stackchan_pcm_to_mono(s32, 4, 16, 0, out) == 0);
}

/* Feeds n samples of a constant in uneven pieces; returns the frames out. */
static size_t resample_all(uint32_t in_rate, uint32_t out_rate, size_t n, int16_t value)
{
    static int16_t in[50000], out[50000];
    for (size_t i = 0; i < n; i++) in[i] = value;
    stackchan_resampler_t r;
    stackchan_resampler_init(&r, in_rate, out_rate);
    size_t total = 0;
    for (size_t off = 0; off < n;) {
        size_t piece = n - off < 777 ? n - off : 777;
        size_t got = stackchan_resample(&r, in + off, piece, out + total);
        assert(got <= stackchan_resample_max(&r, piece));
        for (size_t k = 0; k < got; k++) assert(out[total + k] == value);
        total += got;
        off += piece;
    }
    return total;
}

static void test_resample(void)
{
    assert(resample_all(16000, 16000, 16000, 1234) == 16000);
    assert(resample_all(48000, 16000, 48000, -500) == 16000);
    size_t from_cd = resample_all(44100, 16000, 44100, 300);
    assert(from_cd >= 15999 && from_cd <= 16001);
    size_t from_8k = resample_all(8000, 16000, 8000, 7);
    assert(from_8k >= 15999 && from_8k <= 16001);
    size_t from_22k = resample_all(22050, 16000, 22050, -32768);
    assert(from_22k >= 15999 && from_22k <= 16001);

    /* Down: each output is the mean of the inputs it covers. */
    const int16_t ramp[6] = { 0, 3, 6, 9, 12, 15 };
    int16_t out[8];
    stackchan_resampler_t r;
    stackchan_resampler_init(&r, 48000, 16000);
    assert(stackchan_resample(&r, ramp, 6, out) == 2 && out[0] == 3 && out[1] == 12);
    /* Up: halfway samples are interpolated. */
    const int16_t steps[3] = { 0, 100, 200 };
    stackchan_resampler_init(&r, 8000, 16000);
    size_t n = stackchan_resample(&r, steps, 3, out);
    assert(n == 6 && out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 50 && out[4] == 100 && out[5] == 150);
}

static void test_image_fit(void)
{
    int w = 0, h = 0;
    assert(stackchan_image_fit(320, 240, 320, 240, &w, &h) && w == 320 && h == 240);
    assert(stackchan_image_fit(101, 77, 320, 240, &w, &h) && w == 101 && h == 77);
    assert(stackchan_image_fit(640, 480, 320, 240, &w, &h) && w == 320 && h == 240);
    assert(stackchan_image_fit(1920, 1080, 320, 240, &w, &h) && w == 320 && h == 184);
    assert(stackchan_image_fit(1080, 1920, 320, 240, &w, &h) && w == 136 && h == 240);
    assert(stackchan_image_fit(2560, 1920, 320, 240, &w, &h) && w == 320 && h == 240);
    assert(!stackchan_image_fit(4000, 3000, 320, 240, &w, &h));
    assert(!stackchan_image_fit(5000, 100, 320, 240, &w, &h));
    assert(!stackchan_image_fit(0, 10, 320, 240, &w, &h));
}

static void test_vm_file_url(void)
{
    char *u = stackchan_vm_file_url("workspace/cat pic.jpg");
    assert(u && !strcmp(u, "/fs/raw/workspace/cat%20pic.jpg"));
    free(u);
    u = stackchan_vm_file_url("//a/b~c_d-e.f");
    assert(u && !strcmp(u, "/fs/raw/a/b~c_d-e.f"));
    free(u);
    u = stackchan_vm_file_url("ねこ?#");
    assert(u && !strcmp(u, "/fs/raw/%E3%81%AD%E3%81%93%3F%23"));
    free(u);
}

static void test_help(void)
{
    assert(stackchan_help(NULL) && strstr(stackchan_help(NULL), "stackchan.help"));
    assert(stackchan_help("") == stackchan_help(NULL));
    assert(stackchan_help("sd.read") && strstr(stackchan_help("sd.read"), "## sd.read"));
    assert(strstr(stackchan_help("sd"), "## sd.write") && strstr(stackchan_help("sd"), "## sd.delete"));
    assert(!stackchan_help("sd.format"));
    for (size_t i = 0; i < STACKCHAN_HELP_COUNT; i++) {
        assert(strlen(STACKCHAN_HELP[i].text) < 3000);   /* one reply, well under a message */
    }
}

int main(void)
{
    test_help();
    test_sd_path();
    test_utf8();
    test_audio_kind();
    test_pcm_to_mono();
    test_resample();
    test_image_fit();
    test_vm_file_url();
    test_scs_packets();
    test_angles();
    test_motions();
    test_leds();
    test_touch();
    puts("stackchan proto passed");
    return 0;
}
'''


# This layer's share of link.register, built as the SDK builds it. The SDK
# prints the whole message into at most 8 KB and doesn't register past that.
# On the device (tools/stackchan.py register) the commands were 5284 bytes, the
# SDK's own 2441 of them, and the rest of the message 416: this budget leaves
# the SDK and a firmware on top about 1.2 KB to grow into.
REGISTER_BUDGET = 4096

REGISTER_HARNESS = r"""
#include <cstdio>
#include <string>
#include <vector>

struct cJSON {
    enum Kind { OBJECT, STRING, NUMBER } kind = OBJECT;
    std::string key, text;
    double number = 0;
    std::vector<cJSON *> items;
};

static cJSON *cJSON_CreateObject() { return new cJSON(); }
static cJSON *cJSON_AddItemToObject(cJSON *object, const char *key, cJSON *item) {
    item->key = key;
    object->items.push_back(item);
    return item;
}
static cJSON *cJSON_AddStringToObject(cJSON *object, const char *key, const char *text) {
    cJSON *item = new cJSON();
    item->kind = cJSON::STRING;
    item->text = text;
    return cJSON_AddItemToObject(object, key, item);
}
static cJSON *cJSON_AddNumberToObject(cJSON *object, const char *key, double number) {
    cJSON *item = new cJSON();
    item->kind = cJSON::NUMBER;
    item->number = number;
    return cJSON_AddItemToObject(object, key, item);
}
static cJSON *cJSON_GetObjectItem(const cJSON *object, const char *key) {
    for (cJSON *item : object->items) {
        if (item->key == key) return item;
    }
    return nullptr;
}

/* What cJSON_PrintUnformatted makes of it. */
static void quote(std::string &out, const std::string &text) {
    out += '"';
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20) {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            out += esc;
        } else {
            out += (char)c;
        }
    }
    out += '"';
}
static void print(const cJSON *item, std::string &out) {
    if (item->kind == cJSON::STRING) {
        quote(out, item->text);
    } else if (item->kind == cJSON::NUMBER) {
        char num[32];
        snprintf(num, sizeof(num), "%.17g", item->number);
        out += num;
    } else {
        out += '{';
        for (size_t i = 0; i < item->items.size(); i++) {
            if (i) out += ',';
            quote(out, item->items[i]->key);
            out += ':';
            print(item->items[i], out);
        }
        out += '}';
    }
}

/* The SDK's own (main/noise_control.cpp). */
static cJSON *string_param(const char *description) {
    cJSON *param = cJSON_CreateObject();
    cJSON_AddStringToObject(param, "type", "string");
    if (description) cJSON_AddStringToObject(param, "description", description);
    return param;
}
static void add_command(cJSON *commands, const char *name, const char *description, cJSON *required,
                        cJSON *optional) {
    cJSON *command = cJSON_CreateObject();
    cJSON_AddStringToObject(command, "description", description);
    cJSON_AddItemToObject(command, "required", required ? required : cJSON_CreateObject());
    cJSON_AddItemToObject(command, "optional", optional ? optional : cJSON_CreateObject());
    cJSON_AddItemToObject(commands, name, command);
}

#include "stackchan_register.inc"

int main() {
    cJSON *commands = cJSON_CreateObject();
    stackchan_add_commands(commands);
    std::string empty, out;
    print(cJSON_CreateObject(), empty);
    print(commands, out);
    /* The braces belong to the SDK's object, which ours go into. */
    printf("%zu %zu\n", out.size() - empty.size(), commands->items.size());
    return 0;
}
"""


def compiler():
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    return cc


class StackchanProtoTest(unittest.TestCase):
    def test_proto(self):
        cc = compiler()
        if not cc:
            self.skipTest("no C compiler (set CC)")
        with tempfile.TemporaryDirectory() as name:
            src = Path(name) / "harness.c"
            exe = Path(name) / "harness"
            src.write_text(HARNESS, encoding="utf-8")
            build = subprocess.run(
                [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_DEFAULT_SOURCE", "-fsanitize=address,undefined",
                 "-I", str(COMPONENT / "include"), str(src), str(COMPONENT / "stackchan_proto.c"),
                 str(COMPONENT / "stackchan_help.c"), "-lm",
                 "-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("stackchan proto passed", ran.stdout)

    def test_register_fits_its_budget(self):
        cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not cxx:
            self.skipTest("no C++ compiler (set CXX)")
        with tempfile.TemporaryDirectory() as name:
            src = Path(name) / "register.cpp"
            exe = Path(name) / "register"
            src.write_text(REGISTER_HARNESS, encoding="utf-8")
            build = subprocess.run(
                [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                 "-I", str(COMPONENT / "integration"), str(src), "-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
        size, count = (int(v) for v in ran.stdout.split())
        inc = (COMPONENT / "integration" / "stackchan_register.inc").read_text(encoding="utf-8")
        self.assertEqual(count, len(re.findall(r'add_command\(commands, "', inc)))
        self.assertLessEqual(size, REGISTER_BUDGET,
                             f"this layer's commands take {size} bytes of link.register: shorten descriptions "
                             f"(the details belong in stackchan.help)")

    def test_guides_fit(self):
        for guide in (HERE.parent / "guide.md", EXAMPLE / "guide.md"):
            self.assertLessEqual(len(guide.read_bytes()), 4096, guide)

    def test_commands_advertised_and_dispatched(self):
        registered = (COMPONENT / "integration" / "stackchan_register.inc").read_text(encoding="utf-8")
        inc = (COMPONENT / "integration" / "stackchan_control.inc").read_text(encoding="utf-8")
        for command in ("stackchan.look", "stackchan.motion", "stackchan.leds", "stackchan.status", "stackchan.help",
                        "audio.play", "audio.stop", "camera.capture"):
            self.assertRegex(registered, rf'add_command\(commands,\s+"{re.escape(command)}"', command)
            self.assertIn(f'"{command}"', inc, command)   # the dispatch

    def test_every_command_has_help(self):
        inc = (COMPONENT / "integration" / "stackchan_register.inc").read_text(encoding="utf-8")
        advertised = set(re.findall(r'add_command\(commands, "([a-z_.]+)"', inc)) - {"stackchan.help"}
        self.assertGreaterEqual(len(advertised), 11)
        help_c = (COMPONENT / "stackchan_help.c").read_text(encoding="utf-8")
        topics = set(re.findall(r'^    \{ "([a-z_.]+)",', help_c, re.M))
        self.assertEqual(advertised - topics, set(), "commands without a stackchan.help topic")
        mine = (EXAMPLE / "components" / "my_control" / "integration" / "my_control.inc").read_text(encoding="utf-8")
        self.assertEqual(mine.count('"my.greet"'), 2)


class LayeringTest(unittest.TestCase):
    """A firmware on this layer keeps stackchan's commands and adds its own."""

    def test_layer_leaves_the_hooks_to_a_firmware_on_top(self):
        header = (COMPONENT / "integration" / "stackchan_control.h").read_text(encoding="utf-8")
        for macro in ("PRODUCT_CONTROL_REGISTER_COMMANDS", "PRODUCT_CONTROL_INVOKE"):
            self.assertIn(f"#ifndef {macro}", header)

    def test_example_defines_its_hooks_first_and_chains_to_stackchan(self):
        integration = EXAMPLE / "components" / "my_control" / "integration"
        header = (integration / "my_control.h").read_text(encoding="utf-8")
        self.assertLess(header.index("#define PRODUCT_CONTROL_INVOKE"), header.index('#include "stackchan_control.h"'))
        inc = (integration / "my_control.inc").read_text(encoding="utf-8")
        self.assertTrue(inc.lstrip().startswith('#include "stackchan_control.inc"'))
        self.assertIn("stackchan_register_commands(commands);", inc)
        self.assertIn("if (stackchan_invoke(command, params, generation, request_id))", inc)
        cmake = (EXAMPLE / "components" / "my_control" / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("REQUIRES stackchan_body", cmake)

    def test_overlays_stack_sdk_then_layer_then_firmware(self):
        cmake = (HERE.parent / "stackchan.cmake").read_text(encoding="utf-8")
        cmake = cmake[cmake.index("set(SDKCONFIG_DEFAULTS"):]
        order =["sdkconfig.defaults", "devices/sdkconfig.muse\"", "sdkconfig.muse-m5stack-cores3",
                 "sdkconfig.stackchan\"", "${_stackchan_paths}", "${STACKCHAN_OVERLAYS}"]
        positions = [cmake.index(item) for item in order]
        self.assertEqual(positions, sorted(positions))
        example = (EXAMPLE / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertLess(example.index("STACKCHAN_OVERLAYS"), example.index("include("))
        self.assertLess(example.index("PRODUCT_CONTROL_COMPONENT"), example.index("include("))


if __name__ == "__main__":
    unittest.main()
