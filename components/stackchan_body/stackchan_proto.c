/*
 * See stackchan_proto.h for where these values come from (M5Stack's StackChan
 * firmware, MIT License, Copyright (c) 2026 M5Stack Technology CO LTD).
 */
#include "stackchan_proto.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SCS_DEG_PER_STEP 0.3125f
#define SWIPE_THRESHOLD 40
/* Reads in a row (at 25 Hz) before a touch counts: the Si12T flickers. */
#define TOUCH_PRESS_READS 3

enum { TOUCH_IDLE, TOUCH_TOUCHED, TOUCH_SWIPING };

const stackchan_axis_t STACKCHAN_YAW = { .id = 1, .zero_raw = 460, .min_deg = -128.0f, .max_deg = 128.0f };
/* M5 keeps pitch 3 degrees off either end of its 0..90 travel. */
const stackchan_axis_t STACKCHAN_PITCH = { .id = 2, .zero_raw = 620, .min_deg = 3.0f, .max_deg = 87.0f };

static uint8_t scs_sum(const uint8_t *p, size_t n)
{
    uint8_t sum = 0;
    for (size_t i = 0; i < n; i++) {
        sum += p[i];
    }
    return (uint8_t)~sum;
}

size_t scs_build(uint8_t *out, uint8_t id, uint8_t inst, const uint8_t *params, size_t n_params)
{
    size_t len = 6 + n_params;
    if (len > SCS_PACKET_MAX) {
        return 0;
    }
    out[0] = 0xFF;
    out[1] = 0xFF;
    out[2] = id;
    out[3] = (uint8_t)(n_params + 2);
    out[4] = inst;
    if (n_params) {
        memcpy(out + 5, params, n_params);
    }
    out[len - 1] = scs_sum(out + 2, len - 3);
    return len;
}

int scs_parse_status(const uint8_t *pkt, size_t len, uint8_t id, size_t n)
{
    if (len != 6 + n || pkt[0] != 0xFF || pkt[1] != 0xFF || pkt[2] != id || pkt[3] != n + 2) {
        return -1;
    }
    if (scs_sum(pkt + 2, len - 3) != pkt[len - 1]) {
        return -1;
    }
    return pkt[4];
}

float stackchan_clamp_deg(const stackchan_axis_t *axis, float deg)
{
    if (!(deg >= axis->min_deg)) {   /* NaN clamps low too */
        return axis->min_deg;
    }
    return deg > axis->max_deg ? axis->max_deg : deg;
}

int stackchan_deg_to_raw(const stackchan_axis_t *axis, float deg)
{
    int raw = axis->zero_raw + (int)lroundf(stackchan_clamp_deg(axis, deg) / SCS_DEG_PER_STEP);
    if (raw < STACKCHAN_RAW_MIN) {
        return STACKCHAN_RAW_MIN;
    }
    return raw > STACKCHAN_RAW_MAX ? STACKCHAN_RAW_MAX : raw;
}

float stackchan_raw_to_deg(const stackchan_axis_t *axis, int raw)
{
    return (float)(raw - axis->zero_raw) * SCS_DEG_PER_STEP;
}

float stackchan_step_toward(float cur, float target, float max_step)
{
    if (target > cur + max_step) {
        return cur + max_step;
    }
    if (target < cur - max_step) {
        return cur - max_step;
    }
    return target;
}

/* Yaw swings and timings are M5's DanceModifier sequences (dance.h), its
 * tenths of a degree in degrees. Their pitch values fall outside the travel
 * that hal_servo.cpp allows, so pitch here is ours, around the 15 degree rest. */
#define KEEP NAN
static const stackchan_keyframe_t NOD[] = {
    { 0, 30, 120, 350 }, { KEEP, 5, 160, 350 }, { KEEP, 28, 160, 350 }, { KEEP, 5, 160, 350 }, { KEEP, 15, 90, 400 },
};
static const stackchan_keyframe_t SHAKE[] = {
    { -25, KEEP, 180, 350 }, { 25, KEEP, 220, 450 }, { -25, KEEP, 220, 450 }, { 25, KEEP, 220, 450 }, { 0, KEEP, 150, 400 },
};
static const stackchan_keyframe_t HAPPY[] = {
    { 0, 15, 60, 500 }, { 30, 20, 60, 800 }, { -30, 20, 60, 800 }, { 30, 20, 60, 800 }, { -30, 20, 60, 800 },
    { 0, 15, 60, 500 },
};
static const stackchan_keyframe_t LOOK_AROUND[] = {
    { 0, 15, 60, 1000 }, { 60, 15, 45, 2000 }, { -60, 15, 45, 2000 }, { 0, 40, 45, 1500 }, { 0, 15, 60, 1000 },
};
static const stackchan_keyframe_t PANIC[] = {
    { 0, 15, 300, 100 }, { 20, 25, 300, 100 }, { -20, 5, 300, 100 }, { 20, 25, 300, 100 }, { -20, 5, 300, 100 },
    { 20, 25, 300, 100 }, { 0, 15, 60, 500 },
};
static const stackchan_keyframe_t ROBOT[] = {
    { 0, 15, 150, 500 }, { 45, 15, 240, 400 }, { 45, 35, 240, 400 }, { -45, 35, 240, 600 }, { -45, 15, 240, 400 },
    { 0, 15, 240, 400 },
};
#undef KEEP

#define MOTION(name, frames) { name, frames, sizeof(frames) / sizeof(frames[0]) }
const stackchan_motion_t STACKCHAN_MOTIONS[] = {
    MOTION("nod", NOD),
    MOTION("shake", SHAKE),
    MOTION("happy", HAPPY),
    MOTION("look_around", LOOK_AROUND),
    MOTION("panic", PANIC),
    MOTION("robot", ROBOT),
};
#undef MOTION
const int STACKCHAN_MOTION_COUNT = sizeof(STACKCHAN_MOTIONS) / sizeof(STACKCHAN_MOTIONS[0]);

const stackchan_motion_t *stackchan_motion_find(const char *name)
{
    for (int i = 0; name && i < STACKCHAN_MOTION_COUNT; i++) {
        if (strcmp(STACKCHAN_MOTIONS[i].name, name) == 0) {
            return &STACKCHAN_MOTIONS[i];
        }
    }
    return NULL;
}

uint16_t stackchan_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static const char *const LED_EFFECTS[STACKCHAN_LED_EFFECT_COUNT] = { "solid", "pulse", "blink", "rainbow" };

const char *stackchan_led_effect_name(stackchan_led_effect_t effect)
{
    return effect < STACKCHAN_LED_EFFECT_COUNT ? LED_EFFECTS[effect] : "solid";
}

int stackchan_led_effect_find(const char *name)
{
    for (int i = 0; name && i < STACKCHAN_LED_EFFECT_COUNT; i++) {
        if (strcmp(LED_EFFECTS[i], name) == 0) {
            return i;
        }
    }
    return -1;
}

static uint8_t scale(uint8_t v, float k)
{
    return (uint8_t)lroundf(v * k);
}

void stackchan_led_effect_color(stackchan_led_effect_t effect, const uint8_t base[3], uint32_t t_ms,
                                uint8_t out[3])
{
    switch (effect) {
    case STACKCHAN_LED_PULSE: {
        /* 10% to 100%, so it never quite goes out. */
        float k = 0.55f - 0.45f * cosf(2.0f * (float)M_PI * (float)(t_ms % 2000) / 2000.0f);
        for (int i = 0; i < 3; i++) {
            out[i] = scale(base[i], k);
        }
        return;
    }
    case STACKCHAN_LED_BLINK: {
        bool on = (t_ms % 1000) < 500;
        for (int i = 0; i < 3; i++) {
            out[i] = on ? base[i] : 0;
        }
        return;
    }
    case STACKCHAN_LED_RAINBOW: {
        uint8_t level = base[0];
        if (base[1] > level) level = base[1];
        if (base[2] > level) level = base[2];
        float h = (float)(t_ms % 3000) / 500.0f;   /* 0..6, one sextant each */
        int sextant = (int)h;
        float f = h - (float)sextant;
        uint8_t up = scale(level, f), down = scale(level, 1.0f - f);
        const uint8_t rgb[6][3] = {
            { level, up, 0 }, { down, level, 0 }, { 0, level, up },
            { 0, down, level }, { up, 0, level }, { level, 0, down },
        };
        memcpy(out, rgb[sextant % 6], 3);
        return;
    }
    default:
        memcpy(out, base, 3);
        return;
    }
}

const char *stackchan_gesture_name(stackchan_gesture_t gesture)
{
    switch (gesture) {
    case STACKCHAN_GESTURE_PRESS:
        return "press";
    case STACKCHAN_GESTURE_RELEASE:
        return "release";
    case STACKCHAN_GESTURE_SWIPE_FORWARD:
        return "swipe_forward";
    case STACKCHAN_GESTURE_SWIPE_BACKWARD:
        return "swipe_backward";
    default:
        return "none";
    }
}

bool stackchan_sd_path(const char *root, const char *rel, char *out, size_t out_size)
{
    if (!root || !rel || !out) {
        return false;
    }
    size_t n = strlen(root);
    if (n + 1 > out_size) {
        return false;
    }
    memcpy(out, root, n + 1);
    const char *p = rel;
    while (*p) {
        while (*p == '/') {
            p++;
        }
        const char *start = p;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c < 0x20 || c == 0x7F || c == '\\') {
                return false;
            }
            p++;
        }
        size_t len = (size_t)(p - start);
        if (len == 0) {
            continue;
        }
        if ((len == 1 && start[0] == '.') || (len == 2 && start[0] == '.' && start[1] == '.')) {
            return false;
        }
        if (n + 1 + len + 1 > out_size) {
            return false;
        }
        out[n++] = '/';
        memcpy(out + n, start, len);
        n += len;
        out[n] = '\0';
    }
    return true;
}

long stackchan_utf8_prefix(const uint8_t *p, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t c = p[i];
        size_t n;
        uint32_t min;
        if (c < 0x80) {
            if (c == 0) {
                return -1;   /* a NUL would end the JSON string early */
            }
            i++;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            n = 2, min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            n = 3, min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            n = 4, min = 0x10000;
        } else {
            return -1;
        }
        if (i + n > len) {
            for (size_t k = i + 1; k < len; k++) {
                if ((p[k] & 0xC0) != 0x80) {
                    return -1;
                }
            }
            return (long)i;   /* cut off at the end */
        }
        uint32_t cp = c & (0x7F >> n);
        for (size_t k = 1; k < n; k++) {
            if ((p[i + k] & 0xC0) != 0x80) {
                return -1;
            }
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return -1;
        }
        i += n;
    }
    return (long)i;
}

void stackchan_touch_zones(uint8_t output, uint8_t zones[3])
{
    for (int i = 0; i < 3; i++) {
        zones[i] = (output >> (2 * i)) & 0x03;
    }
}

/* -100 (zone 0) .. 100 (zone 2), weighted by intensity. */
static int touch_position(const uint8_t zones[3])
{
    int total = zones[0] + zones[1] + zones[2];
    return total ? (zones[2] - zones[0]) * 100 / total : 0;
}

void stackchan_touch_reset(stackchan_touch_tracker_t *t)
{
    t->state = TOUCH_IDLE;
    t->start_pos = 0;
    t->pending = 0;
}

stackchan_gesture_t stackchan_touch_update(stackchan_touch_tracker_t *t, const uint8_t zones[3])
{
    bool touched = zones[0] || zones[1] || zones[2];
    switch (t->state) {
    case TOUCH_IDLE:
        /* Its misreads light every zone at once; a hand lands on one or two first. */
        if (!touched || (t->pending == 0 && stackchan_touch_all_zones(zones))) {
            t->pending = 0;
            break;
        }
        if (t->pending++ == 0) {
            t->start_pos = touch_position(zones);
        }
        if (t->pending >= TOUCH_PRESS_READS) {
            t->state = TOUCH_TOUCHED;
            t->pending = 0;
            return STACKCHAN_GESTURE_PRESS;
        }
        break;
    case TOUCH_TOUCHED: {
        if (!touched) {
            t->state = TOUCH_IDLE;
            return STACKCHAN_GESTURE_RELEASE;
        }
        int delta = touch_position(zones) - t->start_pos;
        if (delta > SWIPE_THRESHOLD || delta < -SWIPE_THRESHOLD) {
            t->state = TOUCH_SWIPING;
            return delta > 0 ? STACKCHAN_GESTURE_SWIPE_FORWARD : STACKCHAN_GESTURE_SWIPE_BACKWARD;
        }
        break;
    }
    case TOUCH_SWIPING:
        if (!touched) {
            t->state = TOUCH_IDLE;
            return STACKCHAN_GESTURE_RELEASE;
        }
        break;
    }
    return STACKCHAN_GESTURE_NONE;
}

void stackchan_touch_resume(stackchan_touch_tracker_t *t, const uint8_t zones[3])
{
    stackchan_touch_reset(t);
    if (zones[0] || zones[1] || zones[2]) {
        t->state = TOUCH_TOUCHED;
        t->start_pos = touch_position(zones);
    }
}

bool stackchan_touch_all_zones(const uint8_t zones[3])
{
    return zones[0] && zones[1] && zones[2];
}

stackchan_audio_kind_t stackchan_audio_kind(const uint8_t *h, size_t len)
{
    if (len >= 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) {
        return STACKCHAN_AUDIO_WAV;
    }
    if (len >= 4 && !memcmp(h, "OggS", 4)) {
        return STACKCHAN_AUDIO_OGG;
    }
    if (len >= 4 && !memcmp(h, "fLaC", 4)) {
        return STACKCHAN_AUDIO_FLAC;
    }
    if (len >= 8 && !memcmp(h + 4, "ftyp", 4)) {
        return STACKCHAN_AUDIO_M4A;
    }
    if (len >= 3 && !memcmp(h, "ID3", 3)) {
        return STACKCHAN_AUDIO_MP3;
    }
    if (len >= 2 && h[0] == 0xFF && (h[1] & 0xE0) == 0xE0) {
        /* Both are frame syncs; ADTS is the one with layer bits 00. */
        if ((h[1] & 0xF6) == 0xF0) {
            return STACKCHAN_AUDIO_AAC;
        }
        if ((h[1] & 0x06) != 0) {
            return STACKCHAN_AUDIO_MP3;
        }
    }
    return STACKCHAN_AUDIO_UNKNOWN;
}

const char *stackchan_audio_kind_name(stackchan_audio_kind_t kind)
{
    switch (kind) {
    case STACKCHAN_AUDIO_WAV: return "wav";
    case STACKCHAN_AUDIO_MP3: return "mp3";
    case STACKCHAN_AUDIO_OGG: return "ogg";
    case STACKCHAN_AUDIO_FLAC: return "flac";
    case STACKCHAN_AUDIO_AAC: return "aac";
    case STACKCHAN_AUDIO_M4A: return "m4a";
    default: return "unknown";
    }
}

static int32_t pcm_sample(const uint8_t *p, unsigned bits)
{
    switch (bits) {
    case 8: return ((int32_t)p[0] - 128) * 256;
    case 16: return (int16_t)(p[0] | p[1] << 8);
    case 24: return (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 16;
    default: return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24) >> 16;
    }
}

size_t stackchan_pcm_to_mono(const uint8_t *in, size_t bytes, unsigned bits, unsigned channels, int16_t *out)
{
    if ((bits != 8 && bits != 16 && bits != 24 && bits != 32) || channels < 1 || channels > 8) {
        return 0;
    }
    size_t width = bits / 8 * channels;
    size_t frames = bytes / width;
    for (size_t i = 0; i < frames; i++) {
        int32_t sum = 0;
        for (unsigned c = 0; c < channels; c++) {
            sum += pcm_sample(in + i * width + c * (bits / 8), bits);
        }
        out[i] = (int16_t)(sum / (int32_t)channels);
    }
    return frames;
}

void stackchan_resampler_init(stackchan_resampler_t *r, uint32_t in_rate, uint32_t out_rate)
{
    memset(r, 0, sizeof(*r));
    r->in_rate = in_rate;
    r->out_rate = out_rate;
}

size_t stackchan_resample_max(const stackchan_resampler_t *r, size_t n)
{
    return (size_t)((uint64_t)n * r->out_rate / r->in_rate) + 2;
}

size_t stackchan_resample(stackchan_resampler_t *r, const int16_t *in, size_t n, int16_t *out)
{
    size_t o = 0;
    if (r->in_rate >= r->out_rate) {
        for (size_t i = 0; i < n; i++) {
            r->sum += in[i];
            r->count++;
            r->phase += r->out_rate;
            if (r->phase >= r->in_rate) {
                r->phase -= r->in_rate;
                out[o++] = (int16_t)(r->sum / (int32_t)r->count);
                r->sum = 0;
                r->count = 0;
            }
        }
        return o;
    }
    for (size_t i = 0; i < n; i++) {
        int16_t cur = in[i];
        if (!r->primed) {
            r->prev = cur;
            r->primed = true;
        }
        /* phase is the next output's place between prev and cur, in 1/out_rate steps. */
        while (r->phase < r->out_rate) {
            out[o++] = (int16_t)(r->prev + ((int32_t)cur - r->prev) * (int32_t)r->phase / (int32_t)r->out_rate);
            r->phase += r->in_rate;
        }
        r->phase -= r->out_rate;
        r->prev = cur;
    }
    return o;
}

bool stackchan_image_fit(int src_w, int src_h, int max_w, int max_h, int *w, int *h)
{
    if (src_w <= 0 || src_h <= 0) {
        return false;
    }
    if (src_w <= max_w && src_h <= max_h) {
        *w = src_w;
        *h = src_h;
        return true;
    }
    long long fw, fh;
    if ((long long)src_w * max_h > (long long)src_h * max_w) {
        fw = max_w;
        fh = (long long)src_h * max_w / src_w;
    } else {
        fh = max_h;
        fw = (long long)src_w * max_h / src_h;
    }
    /* The nearest multiple of 8: rounding down could pass the 1/8 limit. */
    fw = (fw + 4) / 8 * 8;
    fh = (fh + 4) / 8 * 8;
    if (fw > max_w) fw -= 8;
    if (fh > max_h) fh -= 8;
    if (fw < 8 || fh < 8 || src_w > 8 * fw || src_h > 8 * fh) {
        return false;
    }
    *w = (int)fw;
    *h = (int)fh;
    return true;
}

char *stackchan_vm_file_url(const char *path)
{
    static const char prefix[] = "/fs/raw/", hex[] = "0123456789ABCDEF";
    while (*path == '/') {
        path++;
    }
    char *out = malloc(sizeof(prefix) + strlen(path) * 3);
    if (!out) {
        return NULL;
    }
    char *p = out + sizeof(prefix) - 1;
    memcpy(out, prefix, sizeof(prefix) - 1);
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
            strchr("-._~/", *c)) {
            *p++ = (char)*c;
        } else {
            *p++ = '%';
            *p++ = hex[*c >> 4];
            *p++ = hex[*c & 15];
        }
    }
    *p = 0;
    return out;
}
