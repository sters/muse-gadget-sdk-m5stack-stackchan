/*
 * The StackChan body under the CoreS3: two SCS servos on UART1, and a PY32
 * IO expander (servo power, 12 RGB LEDs) and an Si12T head-touch strip on the
 * CoreS3's internal I2C bus. One task owns all of it; these calls only queue
 * work for it or copy its latest state, so they never block.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "stackchan_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STACKCHAN_LED_COUNT 12
#define STACKCHAN_LED_SIDE_COUNT 6    /* M5's left strip is LEDs 0-5, its right 6-11 */
/* M5's firmware caps each channel here, presumably for the body's supply. */
#define STACKCHAN_LED_MAX 168

#define STACKCHAN_SPEED_MIN 10.0f    /* degrees a second */
#define STACKCHAN_SPEED_MAX 360.0f
#define STACKCHAN_SPEED_DEFAULT 90.0f
#define STACKCHAN_LED_DURATION_MAX_S 3600

typedef enum { STACKCHAN_SIDE_BOTH, STACKCHAN_SIDE_LEFT, STACKCHAN_SIDE_RIGHT } stackchan_side_t;

/* Starts the body task once; later calls do nothing. */
void stackchan_body_start(void);

/* NULL leaves that axis where it's heading. relax releases both servos'
 * torque instead. Either stops a canned motion. False if the body's queue
 * is missing or full. */
bool stackchan_body_look(const float *yaw_deg, const float *pitch_deg, float speed_dps, bool relax);
bool stackchan_body_motion(const stackchan_motion_t *motion);

/* A motion of one's own: the frames are copied, played repeat times (1 or
 * more), and stopped like a canned one. Its status name is "custom". */
#define STACKCHAN_CUSTOM_FRAMES_MAX 64
bool stackchan_body_motion_frames(const stackchan_keyframe_t *frames, int n, int repeat);

/* duration_ms 0 keeps the effect until the next call; otherwise that side
 * goes dark when it ends. */
bool stackchan_body_leds(stackchan_side_t side, uint8_t r, uint8_t g, uint8_t b, stackchan_led_effect_t effect,
                         uint32_t duration_ms);

typedef struct {
    bool started, ready;
    bool servos, leds, touch;     /* which parts answered at start-up */
    bool torque;
    float yaw_deg, pitch_deg;     /* last read from the servos */
    float target_yaw_deg, target_pitch_deg;
    const char *motion;           /* the canned motion playing, or NULL */
    uint8_t zones[3];
    stackchan_gesture_t last_gesture;
    int64_t last_gesture_us;      /* esp_timer time; 0 if none yet */
    uint32_t pats, strokes;       /* presses and swipes since boot */
} stackchan_body_status_t;

void stackchan_body_status(stackchan_body_status_t *out);

#ifdef __cplusplus
}
#endif
