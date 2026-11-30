/*
 * Pins, addresses and start-up order follow M5Stack's StackChan firmware (MIT
 * License, Copyright (c) 2026 M5Stack Technology CO LTD): hal/hal.cpp,
 * hal/hal_io_expander.cpp, hal/hal_servo.cpp and hal/hal_head_touch.cpp.
 */
#include "stackchan_body.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/m5stack_core_s3.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "stackchan";

#define SERVO_UART UART_NUM_1
#define SERVO_TX_GPIO 6
#define SERVO_RX_GPIO 7
#define SERVO_BAUD 1000000
#define SERVO_REPLY_MS 10

#define IOE_ADDR 0x6F
#define IOE_REG_VERSION 0x02
#define IOE_REG_MODE_L 0x03       /* each register pair: pins 0-7, then 8-13 */
#define IOE_REG_OUT_L 0x05
#define IOE_REG_PU_L 0x09
#define IOE_REG_PD_L 0x0B
#define IOE_REG_DRV_L 0x13
#define IOE_REG_LED_CFG 0x24
#define IOE_REG_LED_RAM 0x30
#define IOE_LED_REFRESH 0x40
#define IOE_PIN_SERVO_POWER 0
#define IOE_PIN_LEDS 13
#define IOE_BOOT_MS 1200          /* the PY32 can take this long to answer */

#define TOUCH_ADDR 0x68
#define TOUCH_REG_SENSITIVITY 0x02   /* five registers */
#define TOUCH_REG_CTRL1 0x08
#define TOUCH_REG_CTRL2 0x09
#define TOUCH_REG_REF_RST1 0x0A      /* through CAL_HOLD2 at 0x0F */
#define TOUCH_REG_OUTPUT1 0x10
#define TOUCH_SENSITIVITY_LOW_3 0x33

#define TICK_MS 20                /* M5 drives the servos at 50 Hz */
#define TOUCH_EVERY 2             /* ticks: 25 Hz */
/* The Si12T misreads while the head moves fast (every zone on, for seconds),
 * so readings count only once the head has been still this long. */
#define TOUCH_SETTLE_MS 300
#define READBACK_EVERY 10         /* ticks: present positions at 5 Hz */
#define REST_PITCH_DEG 15.0f

#define LED_EVERY 2               /* ticks: effects at 25 Hz */
#define PAT_GLOW_MS 3000

typedef enum { REQ_LOOK, REQ_MOTION, REQ_LEDS } req_kind_t;

typedef struct {
    req_kind_t kind;
    bool has_yaw, has_pitch, relax;
    float yaw, pitch, speed;
    const stackchan_motion_t *motion;
    bool owned;                   /* motion is malloc'd, frames and all: the task frees it */
    int repeat;
    stackchan_side_t side;
    uint8_t rgb[3];
    stackchan_led_effect_t effect;
    uint32_t duration_ms;
} body_req_t;

typedef struct {
    stackchan_led_effect_t effect;
    uint8_t rgb[3];
    int64_t start_us, end_us;     /* end_us 0: until changed */
} led_side_t;

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_lock;
static stackchan_body_status_t s_status;
static i2c_master_dev_handle_t s_ioe, s_touch;

/* ---- I2C helpers ---- */

static esp_err_t reg_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = { reg, value };
    return i2c_master_transmit(dev, buf, sizeof(buf), 100);
}

static esp_err_t reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(dev, &reg, 1, value, 1, 100);
}

static esp_err_t ioe_bit(uint8_t reg_l, int pin, bool on)
{
    uint8_t reg = reg_l + (pin >= 8), mask = 1 << (pin % 8), val;
    esp_err_t err = reg_read(s_ioe, reg, &val);
    if (err == ESP_OK) {
        err = reg_write(s_ioe, reg, on ? (val | mask) : (val & ~mask));
    }
    return err;
}

static esp_err_t add_device(i2c_master_bus_handle_t bus, uint8_t addr, i2c_master_dev_handle_t *dev)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    return i2c_master_bus_add_device(bus, &cfg, dev);
}

/* ---- IO expander: servo power and LEDs ---- */

static bool ioe_init(i2c_master_bus_handle_t bus)
{
    if (add_device(bus, IOE_ADDR, &s_ioe) != ESP_OK) {
        return false;
    }
    uint8_t version = 0;
    int64_t until = esp_timer_get_time() + IOE_BOOT_MS * 1000LL;
    while (reg_read(s_ioe, IOE_REG_VERSION, &version) != ESP_OK || version == 0 || version == 0xFF) {
        if (esp_timer_get_time() > until) {
            ESP_LOGW(TAG, "IO expander not answering: no servo power or LEDs");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    esp_err_t err = ESP_OK;
    /* Servo power: an output with pull-up, then on. */
    err |= ioe_bit(IOE_REG_MODE_L, IOE_PIN_SERVO_POWER, true);
    err |= ioe_bit(IOE_REG_PD_L, IOE_PIN_SERVO_POWER, false);
    err |= ioe_bit(IOE_REG_PU_L, IOE_PIN_SERVO_POWER, true);
    err |= ioe_bit(IOE_REG_OUT_L, IOE_PIN_SERVO_POWER, true);
    vTaskDelay(pdMS_TO_TICKS(200));
    /* The LED data line: a push-pull output with pull-up. */
    err |= ioe_bit(IOE_REG_MODE_L, IOE_PIN_LEDS, true);
    err |= ioe_bit(IOE_REG_PD_L, IOE_PIN_LEDS, false);
    err |= ioe_bit(IOE_REG_PU_L, IOE_PIN_LEDS, true);
    err |= ioe_bit(IOE_REG_DRV_L, IOE_PIN_LEDS, false);
    err |= reg_write(s_ioe, IOE_REG_LED_CFG, STACKCHAN_LED_COUNT);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "IO expander setup failed");
        return false;
    }
    ESP_LOGI(TAG, "IO expander v%u: servo power on", version);
    return true;
}

static esp_err_t led_set(int index, uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t c = stackchan_rgb565(r, g, b);
    const uint8_t buf[3] = { IOE_REG_LED_RAM + index * 2, c & 0xFF, c >> 8 };
    return i2c_master_transmit(s_ioe, buf, sizeof(buf), 100);
}

/* ---- Head touch ---- */

static bool touch_init(i2c_master_bus_handle_t bus)
{
    if (add_device(bus, TOUCH_ADDR, &s_touch) != ESP_OK) {
        return false;
    }
    esp_err_t err = ESP_OK;
    for (uint8_t reg = TOUCH_REG_REF_RST1; reg <= TOUCH_REG_REF_RST1 + 5; reg++) {
        err |= reg_write(s_touch, reg, 0x00);   /* every channel on, calibrating */
    }
    /* M5 writes CTRL2 twice, 0x0F then 0x07. */
    err |= reg_write(s_touch, TOUCH_REG_CTRL2, 0x0F);
    err |= reg_write(s_touch, TOUCH_REG_CTRL2, 0x07);
    err |= reg_write(s_touch, TOUCH_REG_CTRL1, 0x22);
    for (uint8_t i = 0; i < 5; i++) {
        err |= reg_write(s_touch, TOUCH_REG_SENSITIVITY + i, TOUCH_SENSITIVITY_LOW_3);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "head touch not answering");
        return false;
    }
    return true;
}

/* Recalibrates every channel to what it reads now. */
static void touch_reset_reference(void)
{
    reg_write(s_touch, TOUCH_REG_REF_RST1, 0xFF);
    reg_write(s_touch, TOUCH_REG_REF_RST1 + 1, 0xFF);
    vTaskDelay(pdMS_TO_TICKS(5));
    reg_write(s_touch, TOUCH_REG_REF_RST1, 0x00);
    reg_write(s_touch, TOUCH_REG_REF_RST1 + 1, 0x00);
}

/* ---- Servos ---- */

static bool scs_transact(uint8_t id, uint8_t inst, const uint8_t *params, size_t n_params, uint8_t *data,
                         size_t n_data)
{
    uint8_t pkt[SCS_PACKET_MAX];
    size_t len = scs_build(pkt, id, inst, params, n_params);
    if (!len || 6 + n_data > SCS_PACKET_MAX) {
        return false;
    }
    uart_flush_input(SERVO_UART);
    uart_write_bytes(SERVO_UART, pkt, len);
    if (uart_wait_tx_done(SERVO_UART, pdMS_TO_TICKS(SERVO_REPLY_MS)) != ESP_OK) {
        return false;
    }
    /* Find the 0xFF 0xFF header, then read the rest of the status packet. */
    uint8_t reply[SCS_PACKET_MAX] = { 0 };
    size_t got = 0;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(SERVO_REPLY_MS) + 1;
    while (got < 2) {
        uint8_t b;
        TickType_t now = xTaskGetTickCount();
        if (now >= deadline || uart_read_bytes(SERVO_UART, &b, 1, deadline - now) != 1) {
            return false;
        }
        if (b == 0xFF) {
            reply[got++] = b;
        } else {
            got = 0;
        }
    }
    size_t want = 6 + n_data;
    while (got < want) {
        TickType_t now = xTaskGetTickCount();
        int n = now < deadline ? uart_read_bytes(SERVO_UART, reply + got, want - got, deadline - now) : 0;
        if (n <= 0) {
            return false;
        }
        got += n;
    }
    if (scs_parse_status(reply, want, id, n_data) < 0) {
        return false;
    }
    if (n_data) {
        memcpy(data, reply + 5, n_data);
    }
    return true;
}

static bool scs_write(uint8_t id, uint8_t reg, const uint8_t *bytes, size_t n)
{
    uint8_t params[SCS_PACKET_MAX];
    if (n + 1 > sizeof(params) - 6) {
        return false;
    }
    params[0] = reg;
    memcpy(params + 1, bytes, n);
    return scs_transact(id, SCS_INST_WRITE, params, n + 1, NULL, 0);
}

static bool scs_read_word(uint8_t id, uint8_t reg, int *out)
{
    const uint8_t params[2] = { reg, 2 };
    uint8_t data[2];
    if (!scs_transact(id, SCS_INST_READ, params, sizeof(params), data, sizeof(data))) {
        return false;
    }
    *out = (data[0] << 8) | data[1];
    return true;
}

static bool servo_goal(const stackchan_axis_t *axis, float deg)
{
    int raw = stackchan_deg_to_raw(axis, deg);
    /* Position, then a 20 ms move time and no speed limit, as M5 sends it. */
    const uint8_t words[6] = { raw >> 8, raw & 0xFF, 0, 20, 0, 0 };
    return scs_write(axis->id, SCS_REG_GOAL_POSITION, words, sizeof(words));
}

static bool servo_torque(const stackchan_axis_t *axis, bool on)
{
    const uint8_t v = on;
    return scs_write(axis->id, SCS_REG_TORQUE_ENABLE, &v, 1);
}

/* M5's firmware turns the yaw servo continuous by zeroing both angle limits;
 * position commands do nothing until they're back. */
static void servo_position_mode(const stackchan_axis_t *axis)
{
    int lo, hi;
    if (!scs_read_word(axis->id, SCS_REG_MIN_ANGLE_LIMIT, &lo) || !scs_read_word(axis->id, SCS_REG_MAX_ANGLE_LIMIT, &hi)) {
        return;
    }
    if (lo == 0 && hi == 0) {
        const uint8_t limits[4] = { 0, 0, STACKCHAN_RAW_MAX >> 8, STACKCHAN_RAW_MAX & 0xFF };
        ESP_LOGW(TAG, "servo %u was in PWM mode: limits back to 0..%d", axis->id, STACKCHAN_RAW_MAX);
        scs_write(axis->id, SCS_REG_MIN_ANGLE_LIMIT, limits, sizeof(limits));
    }
}

static bool servos_init(float *yaw, float *pitch)
{
    const uart_config_t cfg = {
        .baud_rate = SERVO_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(SERVO_UART, 256, 0, 0, NULL, 0) != ESP_OK ||
        uart_param_config(SERVO_UART, &cfg) != ESP_OK ||
        uart_set_pin(SERVO_UART, SERVO_TX_GPIO, SERVO_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        ESP_LOGW(TAG, "servo UART setup failed");
        return false;
    }
    int yaw_raw, pitch_raw;
    if (!scs_read_word(STACKCHAN_YAW.id, SCS_REG_PRESENT_POS, &yaw_raw) ||
        !scs_read_word(STACKCHAN_PITCH.id, SCS_REG_PRESENT_POS, &pitch_raw)) {
        ESP_LOGW(TAG, "servos not answering");
        return false;
    }
    servo_position_mode(&STACKCHAN_YAW);
    servo_position_mode(&STACKCHAN_PITCH);
    /* Start from where the head is, so the first move doesn't jump. */
    *yaw = stackchan_clamp_deg(&STACKCHAN_YAW, stackchan_raw_to_deg(&STACKCHAN_YAW, yaw_raw));
    *pitch = stackchan_clamp_deg(&STACKCHAN_PITCH, stackchan_raw_to_deg(&STACKCHAN_PITCH, pitch_raw));
    ESP_LOGI(TAG, "servos at yaw %.1f, pitch %.1f", *yaw, *pitch);
    return true;
}

/* ---- The body task ---- */

typedef struct {
    bool servos, leds, touch;
    float cmd_yaw, cmd_pitch, target_yaw, target_pitch, speed;
    bool torque;
    const stackchan_motion_t *motion;
    bool motion_owned;
    int repeat_left;
    int frame;
    int64_t next_frame_us;
    stackchan_keyframe_t pat_frames[4];
    stackchan_motion_t pat;
    led_side_t led[2];
    int64_t glow_until_us;
    uint8_t shown[2][3];
    bool shown_valid;
} body_t;

static void set_targets(body_t *b, float yaw, float pitch, float speed)
{
    if (!isnan(yaw)) {
        b->target_yaw = stackchan_clamp_deg(&STACKCHAN_YAW, yaw);
    }
    if (!isnan(pitch)) {
        b->target_pitch = stackchan_clamp_deg(&STACKCHAN_PITCH, pitch);
    }
    b->speed = speed;
    if (!b->torque) {
        /* Torque was off, so the head may have been moved since. */
        b->cmd_yaw = s_status.yaw_deg;
        b->cmd_pitch = s_status.pitch_deg;
    }
}

static void motion_clear(body_t *b)
{
    if (b->motion_owned) {
        free((void *)b->motion);
    }
    b->motion = NULL;
    b->motion_owned = false;
}

static void motion_start(body_t *b, const stackchan_motion_t *m, bool owned, int repeat)
{
    motion_clear(b);
    b->motion = m;
    b->motion_owned = owned;
    b->repeat_left = repeat > 1 ? repeat - 1 : 0;
    b->frame = 0;
    b->next_frame_us = 0;
}

static void motion_step(body_t *b, int64_t now)
{
    if (!b->motion || now < b->next_frame_us) {
        return;
    }
    if (b->frame >= b->motion->n_frames) {
        if (b->repeat_left > 0) {
            b->repeat_left--;
            b->frame = 0;
        } else {
            motion_clear(b);
            return;
        }
    }
    const stackchan_keyframe_t *f = &b->motion->frames[b->frame++];
    set_targets(b, f->yaw, f->pitch, f->speed);
    b->next_frame_us = now + f->hold_ms * 1000LL;
}

/* Answering a stroke: a small wiggle around wherever the head is, and a pink glow. */
static void head_pat(body_t *b, int64_t now)
{
    if (b->servos && !b->motion) {
        float y = b->target_yaw, p = b->target_pitch;
        const stackchan_keyframe_t frames[4] = {
            { y + 10, p + 8, 120, 250 }, { y - 10, p + 8, 120, 300 }, { y + 6, p + 4, 120, 250 }, { y, p, 90, 300 },
        };
        memcpy(b->pat_frames, frames, sizeof(frames));
        b->pat = (stackchan_motion_t){ "pat", b->pat_frames, 4 };
        motion_start(b, &b->pat, false, 1);
    }
    b->glow_until_us = now + PAT_GLOW_MS * 1000LL;
}

static void handle(body_t *b, const body_req_t *req, int64_t now)
{
    switch (req->kind) {
    case REQ_LOOK:
        if (!b->servos) {
            return;
        }
        motion_clear(b);
        if (req->relax) {
            servo_torque(&STACKCHAN_YAW, false);
            servo_torque(&STACKCHAN_PITCH, false);
            b->torque = false;
            b->target_yaw = b->cmd_yaw;
            b->target_pitch = b->cmd_pitch;
            return;
        }
        set_targets(b, req->has_yaw ? req->yaw : NAN, req->has_pitch ? req->pitch : NAN, req->speed);
        return;
    case REQ_MOTION:
        if (b->servos) {
            motion_start(b, req->motion, req->owned, req->repeat);
        } else if (req->owned) {
            free((void *)req->motion);
        }
        return;
    case REQ_LEDS:
        for (int side = 0; side < 2; side++) {
            if (req->side == STACKCHAN_SIDE_BOTH || req->side == side + 1) {
                led_side_t *l = &b->led[side];
                l->effect = req->effect;
                memcpy(l->rgb, req->rgb, 3);
                l->start_us = now;
                l->end_us = req->duration_ms ? now + req->duration_ms * 1000LL : 0;
            }
        }
        b->glow_until_us = 0;
        return;
    }
}

static void servos_step(body_t *b)
{
    if (!b->servos || (b->cmd_yaw == b->target_yaw && b->cmd_pitch == b->target_pitch)) {
        return;
    }
    float step = b->speed * TICK_MS / 1000.0f;
    float next_yaw = stackchan_step_toward(b->cmd_yaw, b->target_yaw, step);
    float next_pitch = stackchan_step_toward(b->cmd_pitch, b->target_pitch, step);
    if (next_yaw != b->cmd_yaw && !servo_goal(&STACKCHAN_YAW, next_yaw)) {
        ESP_LOGD(TAG, "yaw write unanswered");
    }
    if (next_pitch != b->cmd_pitch && !servo_goal(&STACKCHAN_PITCH, next_pitch)) {
        ESP_LOGD(TAG, "pitch write unanswered");
    }
    b->cmd_yaw = next_yaw;
    b->cmd_pitch = next_pitch;
    b->torque = true;   /* a goal position switches torque on */
}

/* True if it changed any LED, which then needs a refresh. */
static bool leds_step(body_t *b, int64_t now)
{
    uint8_t want[2][3];
    for (int side = 0; side < 2; side++) {
        led_side_t *l = &b->led[side];
        if (l->end_us && now >= l->end_us) {
            *l = (led_side_t){ 0 };
        }
        if (now < b->glow_until_us) {
            const uint8_t pink[3] = { 168, 40, 90 };
            stackchan_led_effect_color(STACKCHAN_LED_PULSE, pink, (uint32_t)((PAT_GLOW_MS * 1000LL - (b->glow_until_us - now)) / 1000), want[side]);
        } else {
            stackchan_led_effect_color(l->effect, l->rgb, (uint32_t)((now - l->start_us) / 1000), want[side]);
        }
    }
    bool changed = false;
    for (int side = 0; side < 2; side++) {
        if (b->shown_valid && memcmp(want[side], b->shown[side], 3) == 0) {
            continue;
        }
        esp_err_t err = ESP_OK;
        for (int i = 0; i < STACKCHAN_LED_SIDE_COUNT; i++) {
            err |= led_set(side * STACKCHAN_LED_SIDE_COUNT + i, want[side][0], want[side][1], want[side][2]);
        }
        if (err != ESP_OK) {
            b->shown_valid = false;   /* write them all again next time */
            return false;
        }
        memcpy(b->shown[side], want[side], 3);
        changed = true;
    }
    b->shown_valid = true;
    return changed;
}

static void leds_refresh(void)
{
    uint8_t cfg;
    if (reg_read(s_ioe, IOE_REG_LED_CFG, &cfg) == ESP_OK) {
        reg_write(s_ioe, IOE_REG_LED_CFG, cfg | IOE_LED_REFRESH);
    }
}

static void body_task(void *arg)
{
    (void)arg;
    body_t b = { .speed = STACKCHAN_SPEED_DEFAULT };
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    b.touch = bus && touch_init(bus);
    b.leds = bus && ioe_init(bus);
    float yaw = 0, pitch = REST_PITCH_DEG;
    b.servos = b.leds && servos_init(&yaw, &pitch);
    b.cmd_yaw = b.target_yaw = yaw;
    b.cmd_pitch = b.target_pitch = pitch;
    stackchan_touch_tracker_t tracker;
    int64_t still_since_us = 0;
    bool touch_ignored = false;
    stackchan_touch_reset(&tracker);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.ready = true;
    s_status.servos = b.servos;
    s_status.leds = b.leds;
    s_status.touch = b.touch;
    s_status.yaw_deg = s_status.target_yaw_deg = yaw;
    s_status.pitch_deg = s_status.target_pitch_deg = pitch;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "body up: servos %d, leds %d, touch %d", b.servos, b.leds, b.touch);

    for (uint32_t tick = 0;; tick++) {
        body_req_t req;
        TickType_t wait = pdMS_TO_TICKS(TICK_MS);
        while (xQueueReceive(s_queue, &req, wait) == pdTRUE) {
            wait = 0;
            handle(&b, &req, esp_timer_get_time());
        }
        int64_t now = esp_timer_get_time();

        if (b.motion || b.cmd_yaw != b.target_yaw || b.cmd_pitch != b.target_pitch) {
            still_since_us = 0;
        } else if (!still_since_us) {
            still_since_us = now;
        }
        uint8_t zones[3] = { 0 };
        stackchan_gesture_t gesture = STACKCHAN_GESTURE_NONE;
        bool touch_read = false;
        if (b.touch && tick % TOUCH_EVERY == 0) {
            uint8_t out;
            if (reg_read(s_touch, TOUCH_REG_OUTPUT1, &out) == ESP_OK) {
                stackchan_touch_zones(out, zones);
                touch_read = true;
                if (!still_since_us || now - still_since_us < TOUCH_SETTLE_MS * 1000LL) {
                    memset(zones, 0, sizeof(zones));
                    touch_ignored = true;
                } else if (touch_ignored) {
                    touch_ignored = false;
                    if (stackchan_touch_all_zones(zones)) {
                        ESP_LOGI(TAG, "touch reads every zone after a move: resetting its reference");
                        touch_reset_reference();
                        memset(zones, 0, sizeof(zones));
                    }
                    stackchan_touch_resume(&tracker, zones);
                } else {
                    gesture = stackchan_touch_update(&tracker, zones);
                }
                if (gesture != STACKCHAN_GESTURE_NONE) {
                    ESP_LOGD(TAG, "touch 0x%02x -> %s (motion %s)", out, stackchan_gesture_name(gesture),
                             b.motion ? b.motion->name : "none");
                }
            }
        }
        /* A stroke, not a touch: the Si12T's misreads stay in one place. */
        if (gesture == STACKCHAN_GESTURE_SWIPE_FORWARD || gesture == STACKCHAN_GESTURE_SWIPE_BACKWARD) {
            head_pat(&b, now);
        }

        motion_step(&b, now);
        servos_step(&b);
        if (b.leds && tick % LED_EVERY == 0 && leds_step(&b, now)) {
            leds_refresh();
        }

        float read_yaw = NAN, read_pitch = NAN;
        if (b.servos && tick % READBACK_EVERY == 0) {
            int raw;
            if (scs_read_word(STACKCHAN_YAW.id, SCS_REG_PRESENT_POS, &raw)) {
                read_yaw = stackchan_raw_to_deg(&STACKCHAN_YAW, raw);
            }
            if (scs_read_word(STACKCHAN_PITCH.id, SCS_REG_PRESENT_POS, &raw)) {
                read_pitch = stackchan_raw_to_deg(&STACKCHAN_PITCH, raw);
            }
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_status.torque = b.torque;
        s_status.target_yaw_deg = b.target_yaw;
        s_status.target_pitch_deg = b.target_pitch;
        s_status.motion = b.motion ? b.motion->name : NULL;
        if (!isnan(read_yaw)) {
            s_status.yaw_deg = read_yaw;
        }
        if (!isnan(read_pitch)) {
            s_status.pitch_deg = read_pitch;
        }
        if (touch_read) {
            memcpy(s_status.zones, zones, sizeof(zones));
        }
        if (gesture != STACKCHAN_GESTURE_NONE) {
            s_status.last_gesture = gesture;
            s_status.last_gesture_us = now;
            if (gesture == STACKCHAN_GESTURE_PRESS) {
                s_status.pats++;
            } else if (gesture != STACKCHAN_GESTURE_RELEASE) {
                s_status.strokes++;
            }
        }
        xSemaphoreGive(s_lock);
    }
}

void stackchan_body_start(void)
{
    static bool started;
    if (started) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(8, sizeof(body_req_t));
    if (!s_lock || !s_queue) {
        ESP_LOGE(TAG, "can't start the body task");
        return;
    }
    started = true;
    s_status.started = true;
    if (xTaskCreate(body_task, "stackchan", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "can't start the body task");
        s_status.started = false;
    }
}

static bool body_send(const body_req_t *req)
{
    return s_queue && xQueueSend(s_queue, req, 0) == pdTRUE;
}

bool stackchan_body_look(const float *yaw_deg, const float *pitch_deg, float speed_dps, bool relax)
{
    body_req_t req = {
        .kind = REQ_LOOK,
        .has_yaw = yaw_deg != NULL,
        .has_pitch = pitch_deg != NULL,
        .relax = relax,
        .yaw = yaw_deg ? *yaw_deg : 0,
        .pitch = pitch_deg ? *pitch_deg : 0,
        .speed = speed_dps,
    };
    return body_send(&req);
}

bool stackchan_body_motion(const stackchan_motion_t *motion)
{
    body_req_t req = { .kind = REQ_MOTION, .motion = motion, .repeat = 1 };
    return motion && body_send(&req);
}

bool stackchan_body_motion_frames(const stackchan_keyframe_t *frames, int n, int repeat)
{
    if (!frames || n < 1 || n > STACKCHAN_CUSTOM_FRAMES_MAX) {
        return false;
    }
    /* One block, freed by the body task once the motion ends or gives way. */
    stackchan_motion_t *m = malloc(sizeof(*m) + (size_t)n * sizeof(*frames));
    if (!m) {
        return false;
    }
    stackchan_keyframe_t *copy = (stackchan_keyframe_t *)(m + 1);
    memcpy(copy, frames, (size_t)n * sizeof(*frames));
    *m = (stackchan_motion_t){ "custom", copy, (uint8_t)n };
    body_req_t req = { .kind = REQ_MOTION, .motion = m, .owned = true, .repeat = repeat };
    if (!body_send(&req)) {
        free(m);
        return false;
    }
    return true;
}

bool stackchan_body_leds(stackchan_side_t side, uint8_t r, uint8_t g, uint8_t b, stackchan_led_effect_t effect,
                         uint32_t duration_ms)
{
    body_req_t req = {
        .kind = REQ_LEDS,
        .side = side,
        .rgb = { r, g, b },
        .effect = effect,
        .duration_ms = duration_ms,
    };
    return body_send(&req);
}

void stackchan_body_status(stackchan_body_status_t *out)
{
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}
