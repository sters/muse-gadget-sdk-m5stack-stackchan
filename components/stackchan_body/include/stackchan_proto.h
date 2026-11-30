/*
 * The StackChan body's wire formats and conversions, free of ESP-IDF so the
 * host tests can run them. Servo positions, register maps and the head-touch
 * gesture rules follow M5Stack's StackChan firmware (MIT License, Copyright
 * (c) 2026 M5Stack Technology CO LTD): hal/hal_servo.cpp, hal/hal_head_touch.cpp
 * and the FTServo SCSCL driver it carries.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Feetech SCS bus (SCS0009-class servos): big-endian words, sum checksum. */
#define SCS_INST_READ  0x02
#define SCS_INST_WRITE 0x03

#define SCS_REG_MIN_ANGLE_LIMIT 9
#define SCS_REG_MAX_ANGLE_LIMIT 11
#define SCS_REG_TORQUE_ENABLE   40
#define SCS_REG_GOAL_POSITION   42   /* position, time, speed: three words */
#define SCS_REG_PRESENT_POS     56

#define SCS_PACKET_MAX 16

/* A request packet into out (SCS_PACKET_MAX bytes): its length, or 0 if the
 * parameters don't fit. */
size_t scs_build(uint8_t *out, uint8_t id, uint8_t inst, const uint8_t *params, size_t n_params);

/* Checks a status packet (from its 0xFF 0xFF header on) from servo id that
 * carries n data bytes. Returns the servo's error byte (0 is fine), or -1 if
 * the packet is malformed or from another servo. */
int scs_parse_status(const uint8_t *pkt, size_t len, uint8_t id, size_t n);

/* One servo's mapping between degrees and raw positions: 0.3125 degrees a
 * step, from the servo's zero position. */
typedef struct {
    uint8_t id;
    int zero_raw;
    float min_deg, max_deg;
} stackchan_axis_t;

extern const stackchan_axis_t STACKCHAN_YAW;     /* -128 (its left) .. 128 */
extern const stackchan_axis_t STACKCHAN_PITCH;   /* 3 .. 87, 90 is up */

#define STACKCHAN_RAW_MIN 0
#define STACKCHAN_RAW_MAX 1000

float stackchan_clamp_deg(const stackchan_axis_t *axis, float deg);
int stackchan_deg_to_raw(const stackchan_axis_t *axis, float deg);
float stackchan_raw_to_deg(const stackchan_axis_t *axis, int raw);

/* One step of at most max_step degrees from cur toward target. */
float stackchan_step_toward(float cur, float target, float max_step);

/* Canned head motions. Each frame sets new targets (NAN keeps an axis) and
 * the next frame starts hold_ms later, as M5's animation timelines do. */
typedef struct {
    float yaw, pitch;
    float speed;        /* degrees a second */
    uint16_t hold_ms;
} stackchan_keyframe_t;

typedef struct {
    const char *name;
    const stackchan_keyframe_t *frames;
    uint8_t n_frames;
} stackchan_motion_t;

extern const stackchan_motion_t STACKCHAN_MOTIONS[];
extern const int STACKCHAN_MOTION_COUNT;
const stackchan_motion_t *stackchan_motion_find(const char *name);

/* The LEDs take RGB565, little-endian. */
uint16_t stackchan_rgb565(uint8_t r, uint8_t g, uint8_t b);

typedef enum {
    STACKCHAN_LED_SOLID = 0,
    STACKCHAN_LED_PULSE,     /* breathes, 2 s a cycle */
    STACKCHAN_LED_BLINK,     /* 0.5 s on, 0.5 s off */
    STACKCHAN_LED_RAINBOW,   /* cycles the hues every 3 s at the color's brightness */
    STACKCHAN_LED_EFFECT_COUNT,
} stackchan_led_effect_t;

const char *stackchan_led_effect_name(stackchan_led_effect_t effect);
/* -1 for an unknown name. */
int stackchan_led_effect_find(const char *name);

/* The color an effect shows t_ms after it started. */
void stackchan_led_effect_color(stackchan_led_effect_t effect, const uint8_t base[3], uint32_t t_ms,
                                uint8_t out[3]);

/* Head touch: the Si12T reports three zones, two bits each, 0 (none) to 3. */
typedef enum {
    STACKCHAN_GESTURE_NONE = 0,
    STACKCHAN_GESTURE_PRESS,
    STACKCHAN_GESTURE_RELEASE,
    STACKCHAN_GESTURE_SWIPE_FORWARD,
    STACKCHAN_GESTURE_SWIPE_BACKWARD,
} stackchan_gesture_t;

const char *stackchan_gesture_name(stackchan_gesture_t gesture);

/* A path on the SD card as Muse gives it ("notes/a.txt", "/notes", "" for
 * the root) joined to root, into out: false for anything that could leave
 * root (".." parts), backslashes, control characters, or a path too long.
 * Repeated and trailing slashes are dropped. */
bool stackchan_sd_path(const char *root, const char *rel, char *out, size_t out_size);

/* How much of p[0..len) is whole UTF-8 characters: a sequence cut off at the
 * end (a read that stopped mid-character) is left out. -1 if p holds bytes
 * that aren't UTF-8 at all. */
long stackchan_utf8_prefix(const uint8_t *p, size_t len);

/* audio.play: a file's format from its first bytes (12 are enough). */
typedef enum {
    STACKCHAN_AUDIO_UNKNOWN = 0,
    STACKCHAN_AUDIO_WAV,
    STACKCHAN_AUDIO_MP3,
    STACKCHAN_AUDIO_OGG,   /* Opus or Vorbis */
    STACKCHAN_AUDIO_FLAC,
    STACKCHAN_AUDIO_AAC,   /* ADTS */
    STACKCHAN_AUDIO_M4A,
} stackchan_audio_kind_t;

stackchan_audio_kind_t stackchan_audio_kind(const uint8_t *head, size_t len);
const char *stackchan_audio_kind_name(stackchan_audio_kind_t kind);

/* Interleaved little-endian PCM of 8 (unsigned, as WAV has it), 16, 24 or 32
 * bits mixed down to mono 16-bit. Returns the frames written to out, 0 for
 * an unsupported layout. */
size_t stackchan_pcm_to_mono(const uint8_t *in, size_t bytes, unsigned bits, unsigned channels, int16_t *out);

/* Streaming rate conversion for the speaker's 16 kHz: down by averaging the
 * input samples each output covers, up by linear interpolation. */
typedef struct {
    uint32_t in_rate, out_rate;
    uint32_t phase;
    int32_t sum;
    uint32_t count;
    int16_t prev;
    bool primed;
} stackchan_resampler_t;

void stackchan_resampler_init(stackchan_resampler_t *r, uint32_t in_rate, uint32_t out_rate);
/* The most frames stackchan_resample() writes for n in. */
size_t stackchan_resample_max(const stackchan_resampler_t *r, size_t n);
size_t stackchan_resample(stackchan_resampler_t *r, const int16_t *in, size_t n, int16_t *out);

void stackchan_touch_zones(uint8_t output, uint8_t zones[3]);

typedef struct {
    int state;
    int start_pos;
    int pending;
} stackchan_touch_tracker_t;

void stackchan_touch_reset(stackchan_touch_tracker_t *t);
stackchan_gesture_t stackchan_touch_update(stackchan_touch_tracker_t *t, const uint8_t zones[3]);
/* After readings were ignored as the head moved: a hand already on the head
 * carries on as the same touch, not a new press. */
void stackchan_touch_resume(stackchan_touch_tracker_t *t, const uint8_t zones[3]);
/* Every zone at once: what a fast head move leaves the Si12T reading, stuck
 * there for seconds, until its reference is reset. */
bool stackchan_touch_all_zones(const uint8_t zones[3]);

/* A picture's size on a max_w x max_h screen: as it is when it fits, else
 * shrunk about proportionally to multiples of 8 (the JPEG decoder's scale
 * steps). False when that's more than 8 times smaller, its limit. */
bool stackchan_image_fit(int src_w, int src_h, int max_w, int max_h, int *w, int *h);

/* "/fs/raw/" and a VM file's path, leading slashes dropped and percent-
 * encoded but for its slashes, as the SDK's own VM downloads ask for one.
 * malloc'd; null when out of memory. */
char *stackchan_vm_file_url(const char *path);

#ifdef __cplusplus
}
#endif
