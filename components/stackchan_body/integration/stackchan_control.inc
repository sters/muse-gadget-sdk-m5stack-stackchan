/* Included by the SDK's main/noise_control.cpp after queue_result and the
 * JSON builders (the SDK's esp32/docs/product-integration.md). Every command here
 * only queues work for the body task or copies its state, so none blocks the
 * session. */
#pragma once

/* A request from the USB console (the end of this file) has generation 0,
 * which the SDK's queue_result drops: its answer goes back on the console. */
#define STACKCHAN_CONSOLE_ID "console:"

static bool stackchan_from_console(noise_ctrl_session_generation_t generation, const char *request_id) {
    return !generation && request_id && !strncmp(request_id, STACKCHAN_CONSOLE_ID, strlen(STACKCHAN_CONSOLE_ID));
}

static void stackchan_console_print(const char *id, cJSON *result);

/* Every answer goes through here, a firmware's own commands' too. */
static void stackchan_reply(noise_ctrl_session_generation_t generation, const char *request_id, cJSON *result) {
    if (stackchan_from_console(generation, request_id)) {
        stackchan_console_print(request_id + strlen(STACKCHAN_CONSOLE_ID), result);
        return;
    }
    queue_result(generation, request_id, result);
}

/* The camera's stream and the JPEG decoder each take about 15 KB of internal
 * RAM, which the Muse UI leaves barely enough of for one: never both at once. */
static std::mutex stackchan_internal_ram;

/* The console can use the body before Muse has ever connected, so two tasks
 * may be first. */
static void stackchan_body_start_once(void) {
    static std::once_flag once;
    std::call_once(once, stackchan_body_start);
}

#include "stackchan_register.inc"

/* The SDK prints link.register into at most 8 KB and doesn't register at all
 * past that; the rest of the message takes a few hundred bytes. */
#define STACKCHAN_REGISTER_LIMIT 8192
#define STACKCHAN_REGISTER_WARN 7680

static size_t stackchan_register_bytes;   /* commands_v2, at the last registration */

static size_t stackchan_json_bytes(cJSON *json) {
    char *buf = (char *)heap_caps_malloc(STACKCHAN_REGISTER_LIMIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return 0;
    size_t n = cJSON_PrintPreallocated(json, buf, STACKCHAN_REGISTER_LIMIT, false) ? strlen(buf)
                                                                                   : STACKCHAN_REGISTER_LIMIT;
    free(buf);
    return n;
}

static void stackchan_register_commands(cJSON *commands) {
    /* Registration is the first thing a session does, so the body comes up
     * with the first connection. */
    stackchan_body_start_once();
    stackchan_add_commands(commands);
}

/* Wraps the firmware's hook (or this layer's), so the size counts every
 * layer's commands. */
static void stackchan_register_measured(cJSON *commands) {
    size_t sdk = stackchan_json_bytes(commands);
    stackchan_firmware_register(commands);
    stackchan_register_bytes = stackchan_json_bytes(commands);
    if (stackchan_register_bytes >= STACKCHAN_REGISTER_WARN) {
        ESP_LOGE("stackchan", "link.register's commands are %u bytes, the SDK's %u of them: past about %u the "
                 "device can't register; shorten the descriptions", (unsigned)stackchan_register_bytes,
                 (unsigned)sdk, (unsigned)STACKCHAN_REGISTER_WARN);
    } else {
        ESP_LOGI("stackchan", "link.register's commands: %u bytes, the SDK's %u of them",
                 (unsigned)stackchan_register_bytes, (unsigned)sdk);
    }
}

static void stackchan_audio_shutter(void);

/* What the SDK's camera_output_ok() checks: frames go only to a connection
 * that has proven the device's token. */
static bool stackchan_camera_output_ok(void) {
#if CONFIG_MUSE_GADGET_BLE_SESSION
    return mg_ble_output_ok();
#else
    return true;
#endif
}

typedef struct {
    noise_ctrl_session_generation_t generation;
    char *request_id;
    bool console;   /* the frame stays on the USB cable: no token proof needed */
} stackchan_camera_job_t;

static void stackchan_camera_run(stackchan_camera_job_t *job) {
    uint8_t *jpeg = nullptr;
    size_t len = 0;
    const char *error = nullptr;
    bool ok;
    {
        std::lock_guard<std::mutex> hold(stackchan_internal_ram);
        ok = stackchan_camera_capture(&jpeg, &len, &error);
    }
    if (ok) stackchan_audio_shutter();
    if (ok && !job->console && !stackchan_camera_output_ok()) {
        ok = false;
        error = "camera output needs this connection's token proof";
    }
    char *b64 = nullptr;
    if (ok) {
        size_t cap = (len + 2) / 3 * 4 + 1, b64_len = 0;
        b64 = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!b64 || mbedtls_base64_encode((unsigned char *)b64, cap, &b64_len, jpeg, len) != 0) {
            ok = false;
            error = "camera memory allocation failed";
        }
    }
    free(jpeg);
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", ok);
    if (ok) {
        cJSON *payload = cJSON_AddObjectToObject(result, "payload");
        cJSON_AddStringToObject(payload, "format", "jpeg-base64");
        cJSON_AddStringToObject(payload, "data_base64", b64);
    } else {
        cJSON *failure = cJSON_AddObjectToObject(result, "error");
        cJSON_AddStringToObject(failure, "code", "camera_capture_failed");
        cJSON_AddStringToObject(failure, "message", error ? error : "camera capture failed");
    }
    free(b64);
    stackchan_reply(job->generation, job->request_id, result);
}

static QueueHandle_t stackchan_camera_queue;

static void stackchan_camera_task(void *arg) {
    /* Its argument, not the global: the global is set only after this task starts. */
    QueueHandle_t queue = (QueueHandle_t)arg;
    for (;;) {
        stackchan_camera_job_t job;
        xQueueReceive(queue, &job, portMAX_DELAY);
        stackchan_camera_run(&job);
        free(job.request_id);
    }
}

/* Its stack in PSRAM: streaming takes about 16 KB of internal RAM, and on
 * hardware the free internal RAM fell to 1.5 KB with an 8 KB internal stack
 * on top. */
static bool stackchan_camera_worker(void) {
    static std::once_flag once;
    std::call_once(once, [] {
        QueueHandle_t q = xQueueCreate(1, sizeof(stackchan_camera_job_t));
        if (q && xTaskCreatePinnedToCoreWithCaps(stackchan_camera_task, "camera_capture", 8192, q, 4, nullptr,
                                                 tskNO_AFFINITY, MALLOC_CAP_SPIRAM) == pdPASS) {
            stackchan_camera_queue = q;
        } else if (q) {
            vQueueDelete(q);
        }
    });
    return stackchan_camera_queue != nullptr;
}

/* True when the job owns the reply; false means reply with the error now. */
static bool stackchan_camera_start(noise_ctrl_session_generation_t generation, const char *request_id) {
    bool console = stackchan_from_console(generation, request_id);
    if (!console && !stackchan_camera_output_ok()) return false;
    if (!stackchan_camera_worker()) return false;
    stackchan_camera_job_t job = {};
    job.generation = generation;
    job.console = console;
    job.request_id = strdup(request_id);
    if (!job.request_id || xQueueSend(stackchan_camera_queue, &job, 0) != pdTRUE) {
        free(job.request_id);
        return false;
    }
    return true;
}

static cJSON *stackchan_error(const char *message) {
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", false);
    cJSON *error = cJSON_AddObjectToObject(result, "error");
    cJSON_AddStringToObject(error, "message", message);
    return result;
}

static cJSON *stackchan_ok(cJSON **payload) {
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", true);
    *payload = cJSON_AddObjectToObject(result, "payload");
    return result;
}

/* An optional number in [lo, hi]: false if present but not one. */
static bool stackchan_number(cJSON *params, const char *name, double lo, double hi, bool *present, double *out) {
    cJSON *item = params ? cJSON_GetObjectItem(params, name) : nullptr;
    *present = item != nullptr && !cJSON_IsNull(item);
    if (!*present) return true;
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= lo && item->valuedouble <= hi)) return false;
    *out = item->valuedouble;
    return true;
}

static cJSON *stackchan_look(cJSON *params) {
    bool has_yaw, has_pitch, has_speed;
    double yaw = 0, pitch = 0, speed = STACKCHAN_SPEED_DEFAULT;
    if (!stackchan_number(params, "yaw", STACKCHAN_YAW.min_deg, STACKCHAN_YAW.max_deg, &has_yaw, &yaw)) {
        return stackchan_error("yaw must be a number from -128 to 128");
    }
    /* Accept the 0..90 that M5's own tools use; the body clamps to 3..87. */
    if (!stackchan_number(params, "pitch", 0, 90, &has_pitch, &pitch)) {
        return stackchan_error("pitch must be a number from 0 to 90");
    }
    if (!stackchan_number(params, "speed", STACKCHAN_SPEED_MIN, STACKCHAN_SPEED_MAX, &has_speed, &speed)) {
        return stackchan_error("speed must be a number from 10 to 360");
    }
    cJSON *relax_j = params ? cJSON_GetObjectItem(params, "relax") : nullptr;
    if (relax_j && !cJSON_IsBool(relax_j) && !cJSON_IsNull(relax_j)) {
        return stackchan_error("relax must be true or false");
    }
    bool relax = cJSON_IsTrue(relax_j);
    if (!relax && !has_yaw && !has_pitch) {
        return stackchan_error("give yaw, pitch, or both (or relax: true)");
    }
    stackchan_body_status_t st;
    stackchan_body_status(&st);
    if (!st.ready || !st.servos) {
        return stackchan_error(st.ready ? "the servos didn't answer at start-up" : "the body is still starting");
    }
    float y = (float)yaw, p = (float)pitch;
    if (!stackchan_body_look(has_yaw ? &y : nullptr, has_pitch ? &p : nullptr, (float)speed, relax)) {
        return stackchan_error("the body is busy; try again");
    }
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    if (relax) {
        cJSON_AddBoolToObject(payload, "relaxed", true);
    } else {
        cJSON_AddNumberToObject(payload, "yaw", has_yaw ? stackchan_clamp_deg(&STACKCHAN_YAW, y) : st.target_yaw_deg);
        cJSON_AddNumberToObject(payload, "pitch",
                                has_pitch ? stackchan_clamp_deg(&STACKCHAN_PITCH, p) : st.target_pitch_deg);
    }
    return result;
}

#define STACKCHAN_MOTION_MAX_S 120
#define STACKCHAN_MOTION_REPEAT_MAX 20

static const char *stackchan_sd_str(cJSON *params, const char *name);
static uint8_t *stackchan_sd_load(const char *path, size_t *len, const char **error);

/* A motion of one's own: frames [{yaw, pitch, speed, hold_ms}], from the
 * request or a JSON file on the card (the array, or {frames, repeat}). */
static cJSON *stackchan_custom_motion(cJSON *params, const stackchan_body_status_t *st) {
    cJSON *source = nullptr;
    cJSON *frames = cJSON_GetObjectItem(params, "frames");
    cJSON *repeat_item = cJSON_GetObjectItem(params, "repeat");
    const char *path = stackchan_sd_str(params, "path");
    char error[120] = "";
    if (!frames && path) {
        const char *load_error = nullptr;
        size_t len = 0;
        uint8_t *data = stackchan_sd_load(path, &len, &load_error);
        if (!data) {
            snprintf(error, sizeof(error), "%s: %s", path, load_error);
            return stackchan_error(error);
        }
        source = cJSON_ParseWithLength((const char *)data, len);
        free(data);
        frames = cJSON_IsObject(source) ? cJSON_GetObjectItem(source, "frames") : source;
        if (!repeat_item && cJSON_IsObject(source)) repeat_item = cJSON_GetObjectItem(source, "repeat");
    }
    int n = cJSON_IsArray(frames) ? cJSON_GetArraySize(frames) : 0;
    double repeat = cJSON_IsNumber(repeat_item) ? repeat_item->valuedouble : 1;
    stackchan_keyframe_t keys[STACKCHAN_CUSTOM_FRAMES_MAX];
    uint32_t ms = 0;
    if (n < 1 || n > STACKCHAN_CUSTOM_FRAMES_MAX) {
        snprintf(error, sizeof(error), "frames must be an array of 1..%d {yaw, pitch, speed, hold_ms}",
                 STACKCHAN_CUSTOM_FRAMES_MAX);
    } else if (!(repeat >= 1 && repeat <= STACKCHAN_MOTION_REPEAT_MAX) || repeat != (int)repeat) {
        snprintf(error, sizeof(error), "repeat is 1..%d", STACKCHAN_MOTION_REPEAT_MAX);
    }
    int i = 0;
    for (cJSON *f = error[0] ? nullptr : frames->child; f; f = f->next, i++) {
        bool has_yaw = false, has_pitch = false, has_speed = false, has_hold = false;
        double yaw = NAN, pitch = NAN, speed = 90, hold = 0;
        if (!cJSON_IsObject(f) ||
            !stackchan_number(f, "yaw", STACKCHAN_YAW.min_deg, STACKCHAN_YAW.max_deg, &has_yaw, &yaw) ||
            !stackchan_number(f, "pitch", 0, 90, &has_pitch, &pitch) ||
            !stackchan_number(f, "speed", 10, 360, &has_speed, &speed) ||
            !stackchan_number(f, "hold_ms", 0, 10000, &has_hold, &hold) || !has_hold) {
            snprintf(error, sizeof(error),
                     "frame %d: hold_ms (0..10000) is required; yaw -128..128, pitch 3..87, speed 10..360", i);
            break;
        }
        keys[i] = { has_yaw ? (float)yaw : NAN, has_pitch ? (float)pitch : NAN, (float)speed, (uint16_t)hold };
        ms += (uint32_t)hold;
    }
    cJSON_Delete(source);
    if (!error[0] && (uint64_t)ms * (int)repeat > STACKCHAN_MOTION_MAX_S * 1000ULL) {
        snprintf(error, sizeof(error), "the motion runs past %d s (hold_ms times repeat)", STACKCHAN_MOTION_MAX_S);
    }
    if (error[0]) return stackchan_error(error);
    if (!st->ready || !st->servos) {
        return stackchan_error(st->ready ? "the servos didn't answer at start-up" : "the body is still starting");
    }
    if (!stackchan_body_motion_frames(keys, n, (int)repeat)) return stackchan_error("the body is busy; try again");
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "motion", "custom");
    cJSON_AddNumberToObject(payload, "frames", n);
    cJSON_AddNumberToObject(payload, "repeat", (int)repeat);
    cJSON_AddNumberToObject(payload, "duration_s", ms * (int)repeat / 1000.0);
    return result;
}

static cJSON *stackchan_motion(cJSON *params) {
    stackchan_body_status_t st;
    stackchan_body_status(&st);
    cJSON *name = params ? cJSON_GetObjectItem(params, "name") : nullptr;
    if (!name && params && (cJSON_GetObjectItem(params, "frames") || cJSON_GetObjectItem(params, "path"))) {
        return stackchan_custom_motion(params, &st);
    }
    const stackchan_motion_t *motion = cJSON_IsString(name) ? stackchan_motion_find(name->valuestring) : nullptr;
    if (!motion) {
        return stackchan_error("unknown motion name (or give frames, or a path to a motion file)");
    }
    if (!st.ready || !st.servos) {
        return stackchan_error(st.ready ? "the servos didn't answer at start-up" : "the body is still starting");
    }
    if (!stackchan_body_motion(motion)) {
        return stackchan_error("the body is busy; try again");
    }
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "motion", motion->name);
    uint32_t ms = 0;
    for (int i = 0; i < motion->n_frames; i++) ms += motion->frames[i].hold_ms;
    cJSON_AddNumberToObject(payload, "duration_s", ms / 1000.0);
    return result;
}

static cJSON *stackchan_leds(cJSON *params) {
    static const char *const channels[3] = { "red", "green", "blue" };
    uint8_t rgb[3];
    for (int i = 0; i < 3; i++) {
        bool present;
        double v = 0;
        if (!stackchan_number(params, channels[i], 0, STACKCHAN_LED_MAX, &present, &v) || !present ||
            v != (int)v) {
            return stackchan_error("red, green and blue must each be an integer from 0 to 168");
        }
        rgb[i] = (uint8_t)v;
    }
    stackchan_side_t side = STACKCHAN_SIDE_BOTH;
    cJSON *side_j = params ? cJSON_GetObjectItem(params, "side") : nullptr;
    if (side_j && !cJSON_IsNull(side_j)) {
        const char *s = cJSON_IsString(side_j) ? side_j->valuestring : "";
        if (!strcmp(s, "left")) side = STACKCHAN_SIDE_LEFT;
        else if (!strcmp(s, "right")) side = STACKCHAN_SIDE_RIGHT;
        else if (strcmp(s, "both")) return stackchan_error("side must be both, left or right");
    }
    int effect = STACKCHAN_LED_SOLID;
    cJSON *effect_j = params ? cJSON_GetObjectItem(params, "effect") : nullptr;
    if (effect_j && !cJSON_IsNull(effect_j)) {
        effect = cJSON_IsString(effect_j) ? stackchan_led_effect_find(effect_j->valuestring) : -1;
        if (effect < 0) return stackchan_error("effect must be solid, pulse, blink or rainbow");
    }
    bool has_duration;
    double duration = 0;
    if (!stackchan_number(params, "duration_s", 0, STACKCHAN_LED_DURATION_MAX_S, &has_duration, &duration) ||
        duration != (int)duration) {
        return stackchan_error("duration_s must be an integer from 0 to 3600");
    }
    stackchan_body_status_t st;
    stackchan_body_status(&st);
    if (!st.ready || !st.leds) {
        return stackchan_error(st.ready ? "the LEDs didn't answer at start-up" : "the body is still starting");
    }
    if (!stackchan_body_leds(side, rgb[0], rgb[1], rgb[2], (stackchan_led_effect_t)effect,
                             (uint32_t)duration * 1000u)) {
        return stackchan_error("the body is busy; try again");
    }
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "effect", stackchan_led_effect_name((stackchan_led_effect_t)effect));
    return result;
}

static cJSON *stackchan_status_result(void) {
    stackchan_body_status_t st;
    stackchan_body_status(&st);
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddBoolToObject(payload, "ready", st.ready);
    cJSON *parts = cJSON_AddObjectToObject(payload, "parts");
    cJSON_AddBoolToObject(parts, "servos", st.servos);
    cJSON_AddBoolToObject(parts, "leds", st.leds);
    cJSON_AddBoolToObject(parts, "head_touch", st.touch);
    if (st.servos) {
        cJSON *head = cJSON_AddObjectToObject(payload, "head");
        cJSON_AddNumberToObject(head, "yaw", roundf(st.yaw_deg * 10) / 10);
        cJSON_AddNumberToObject(head, "pitch", roundf(st.pitch_deg * 10) / 10);
        cJSON_AddNumberToObject(head, "target_yaw", roundf(st.target_yaw_deg * 10) / 10);
        cJSON_AddNumberToObject(head, "target_pitch", roundf(st.target_pitch_deg * 10) / 10);
        cJSON_AddBoolToObject(head, "torque", st.torque);
        if (st.motion) cJSON_AddStringToObject(head, "motion", st.motion);
        else cJSON_AddNullToObject(head, "motion");
    }
    if (st.touch) {
        cJSON *touch = cJSON_AddObjectToObject(payload, "head_touch");
        cJSON_AddNumberToObject(touch, "pats", st.pats);
        cJSON_AddNumberToObject(touch, "strokes", st.strokes);
        cJSON_AddBoolToObject(touch, "touched_now", st.zones[0] || st.zones[1] || st.zones[2]);
        cJSON *zones = cJSON_AddArrayToObject(touch, "zones");
        for (int i = 0; i < 3; i++) cJSON_AddItemToArray(zones, cJSON_CreateNumber(st.zones[i]));
        if (st.last_gesture_us) {
            cJSON_AddStringToObject(touch, "last_gesture", stackchan_gesture_name(st.last_gesture));
            cJSON_AddNumberToObject(touch, "last_gesture_age_s",
                                    (double)((esp_timer_get_time() - st.last_gesture_us) / 1000000));
        } else {
            cJSON_AddNullToObject(touch, "last_gesture");
        }
    }
    return result;
}

static cJSON *stackchan_help_result(cJSON *params) {
    cJSON *topic_j = params ? cJSON_GetObjectItem(params, "topic") : nullptr;
    if (topic_j && !cJSON_IsString(topic_j) && !cJSON_IsNull(topic_j)) return stackchan_error("topic must be a string");
    const char *topic = cJSON_IsString(topic_j) ? topic_j->valuestring : nullptr;
    const char *text = stackchan_help(topic);
    if (!text) {
        char msg[400];
        int used = snprintf(msg, sizeof(msg), "no such topic; one of:");
        for (size_t i = 0; i < STACKCHAN_HELP_COUNT && used > 0 && used < (int)sizeof(msg); i++) {
            used += snprintf(msg + used, sizeof(msg) - used, "%s %s", i ? "," : "", STACKCHAN_HELP[i].topic);
        }
        return stackchan_error(msg);
    }
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "topic", topic && *topic ? topic : "overview");
    cJSON_AddStringToObject(payload, "format", "markdown");
    cJSON_AddStringToObject(payload, "help", text);
    return result;
}

/* ---- SD card ---- */

/* A read's chunk: its base64 stays well under a control message. */
#define STACKCHAN_SD_READ_MAX 8192
#define STACKCHAN_SD_LIST_MAX 64

enum {
    STACKCHAN_SD_LIST, STACKCHAN_SD_READ, STACKCHAN_SD_WRITE, STACKCHAN_SD_DELETE, STACKCHAN_SD_SHOW_IMAGE,
    STACKCHAN_SD_FETCH,
};
static const char *const stackchan_sd_names[] = {
    "sd.list", "sd.read", "sd.write", "sd.delete", "sd.show_image", "sd.fetch",
};

static int stackchan_sd_command(const char *command) {
    for (int i = 0; i < (int)(sizeof(stackchan_sd_names) / sizeof(stackchan_sd_names[0])); i++) {
        if (!strcmp(command, stackchan_sd_names[i])) return i;
    }
    return -1;
}


static const char *stackchan_sd_str(cJSON *params, const char *name) {
    cJSON *item = params ? cJSON_GetObjectItem(params, name) : nullptr;
    return cJSON_IsString(item) ? item->valuestring : nullptr;
}

static cJSON *stackchan_sd_list_result(cJSON *params) {
    cJSON *path_j = params ? cJSON_GetObjectItem(params, "path") : nullptr;
    if (path_j && !cJSON_IsString(path_j) && !cJSON_IsNull(path_j)) return stackchan_error("path must be a string");
    const char *path = cJSON_IsString(path_j) ? path_j->valuestring : "";
    stackchan_sd_entry_t *entries =
        (stackchan_sd_entry_t *)heap_caps_malloc(STACKCHAN_SD_LIST_MAX * sizeof(*entries), MALLOC_CAP_SPIRAM);
    if (!entries) return stackchan_error("out of memory");
    int count = 0;
    bool more = false;
    const char *error = nullptr;
    if (!stackchan_sd_list(path, entries, STACKCHAN_SD_LIST_MAX, &count, &more, &error)) {
        free(entries);
        return stackchan_error(error);
    }
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "path", path);
    cJSON *list = cJSON_AddArrayToObject(payload, "entries");
    for (int i = 0; i < count; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "name", entries[i].name);
        cJSON_AddBoolToObject(e, "dir", entries[i].dir);
        if (!entries[i].dir) cJSON_AddNumberToObject(e, "size", entries[i].size);
        cJSON_AddItemToArray(list, e);
    }
    free(entries);
    cJSON_AddBoolToObject(payload, "more", more);
    if (cJSON_IsTrue(cJSON_GetObjectItem(params, "space"))) {
        uint64_t total, free_bytes;
        if (stackchan_sd_space(&total, &free_bytes, &error)) {
            cJSON_AddNumberToObject(payload, "total_bytes", (double)total);
            cJSON_AddNumberToObject(payload, "free_bytes", (double)free_bytes);
        }
    }
    return result;
}

static cJSON *stackchan_sd_read_result(cJSON *params) {
    const char *path = stackchan_sd_str(params, "path");
    if (!path) return stackchan_error("path is required");
    bool present;
    double offset = 0, length = STACKCHAN_SD_READ_MAX;
    if (!stackchan_number(params, "offset", 0, 4294967295.0, &present, &offset) || offset != (uint32_t)offset) {
        return stackchan_error("offset must be a whole number of bytes");
    }
    if (!stackchan_number(params, "length", 1, STACKCHAN_SD_READ_MAX, &present, &length) || length != (int)length) {
        return stackchan_error("length must be from 1 to 8192");
    }
    const char *encoding = stackchan_sd_str(params, "encoding");
    bool text = encoding && !strcmp(encoding, "text");
    if (encoding && !text && strcmp(encoding, "base64")) return stackchan_error("encoding must be text or base64");

    uint8_t *buf = (uint8_t *)heap_caps_malloc((size_t)length + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return stackchan_error("out of memory");
    size_t got = 0;
    uint32_t size = 0;
    const char *error = nullptr;
    if (!stackchan_sd_read(path, (uint32_t)offset, buf, (size_t)length, &got, &size, &error)) {
        free(buf);
        return stackchan_error(error);
    }
    if (text) {
        long whole = stackchan_utf8_prefix(buf, got);
        if (whole < 0) {
            free(buf);
            return stackchan_error("not UTF-8 text: read it with encoding base64");
        }
        /* A chunk that ends mid-character stops before it; the next starts there. */
        if ((uint32_t)offset + got < size) got = (size_t)whole;
        else if ((size_t)whole != got) {
            free(buf);
            return stackchan_error("not UTF-8 text: read it with encoding base64");
        }
    }
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "path", path);
    cJSON_AddNumberToObject(payload, "offset", offset);
    cJSON_AddNumberToObject(payload, "length", (double)got);
    cJSON_AddNumberToObject(payload, "size", size);
    cJSON_AddBoolToObject(payload, "eof", (uint32_t)offset + got >= size);
    if (text) {
        buf[got] = '\0';
        cJSON_AddStringToObject(payload, "text", (const char *)buf);
    } else {
        size_t cap = (got + 2) / 3 * 4 + 1, b64_len = 0;
        char *b64 = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
        if (!b64 || mbedtls_base64_encode((unsigned char *)b64, cap, &b64_len, buf, got) != 0) {
            free(b64);
            free(buf);
            cJSON_Delete(result);
            return stackchan_error("out of memory");
        }
        cJSON_AddStringToObject(payload, "data_base64", b64);
        free(b64);
    }
    free(buf);
    return result;
}

static cJSON *stackchan_sd_write_result(cJSON *params) {
    const char *path = stackchan_sd_str(params, "path");
    if (!path) return stackchan_error("path is required");
    const char *text = stackchan_sd_str(params, "text");
    const char *b64 = stackchan_sd_str(params, "data_base64");
    if (!text == !b64) return stackchan_error("give text or data_base64, not both");
    cJSON *append_j = cJSON_GetObjectItem(params, "append");
    if (append_j && !cJSON_IsBool(append_j) && !cJSON_IsNull(append_j)) return stackchan_error("append must be true or false");

    const uint8_t *data = (const uint8_t *)text;
    size_t len = text ? strlen(text) : 0;
    uint8_t *decoded = nullptr;
    if (b64) {
        size_t b64_len = strlen(b64), cap = b64_len / 4 * 3 + 3;
        decoded = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
        if (!decoded) return stackchan_error("out of memory");
        if (mbedtls_base64_decode(decoded, cap, &len, (const unsigned char *)b64, b64_len) != 0) {
            free(decoded);
            return stackchan_error("data_base64 isn't valid base64");
        }
        data = decoded;
    }
    uint32_t size = 0;
    const char *error = nullptr;
    bool ok = stackchan_sd_write(path, data, len, cJSON_IsTrue(append_j), true, &size, &error);
    free(decoded);
    if (!ok) return stackchan_error(error);
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "path", path);
    cJSON_AddNumberToObject(payload, "written", (double)len);
    cJSON_AddNumberToObject(payload, "size", size);
    return result;
}

static cJSON *stackchan_sd_delete_result(cJSON *params) {
    const char *path = stackchan_sd_str(params, "path");
    if (!path) return stackchan_error("path is required");
    const char *error = nullptr;
    if (!stackchan_sd_delete(path, &error)) return stackchan_error(error);
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "deleted", path);
    return result;
}

#define STACKCHAN_SD_LOAD_MAX (2 * 1024 * 1024)
#define STACKCHAN_SD_LOAD_PIECE (64 * 1024)
#define STACKCHAN_IMAGE_SHOW_DEFAULT_S 10

/* A whole file into PSRAM: the card shares the LCD's bus, so a sound or a
 * picture is read once instead of held open while it's used. */
static uint8_t *stackchan_sd_load(const char *path, size_t *len, const char **error) {
    uint8_t head[16];
    size_t got = 0;
    uint32_t size = 0;
    if (!stackchan_sd_read(path, 0, head, sizeof(head), &got, &size, error)) return nullptr;
    if (size > STACKCHAN_SD_LOAD_MAX) {
        *error = "the file is over 2 MB";
        return nullptr;
    }
    if (!size) {
        *error = "the file is empty";
        return nullptr;
    }
    uint8_t *data = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        *error = "out of memory for the file";
        return nullptr;
    }
    uint32_t off = 0;
    while (off < size) {
        size_t want = size - off < STACKCHAN_SD_LOAD_PIECE ? size - off : STACKCHAN_SD_LOAD_PIECE;
        uint32_t now = 0;
        if (!stackchan_sd_read(path, off, data + off, want, &got, &now, error)) {
            free(data);
            return nullptr;
        }
        if (!got) break;   /* it shrank meanwhile */
        off += got;
    }
    *len = off;
    return data;
}

static cJSON *stackchan_sd_show_image_result(cJSON *params) {
    const char *path = stackchan_sd_str(params, "path");
    if (!path) return stackchan_error("path is required");
    bool has_duration = false;
    double duration = STACKCHAN_IMAGE_SHOW_DEFAULT_S;
    if (!stackchan_number(params, "duration_s", 0, 3600, &has_duration, &duration)) {
        return stackchan_error("duration_s is 0..3600 (0 keeps it up)");
    }
    int screen_w = 0, screen_h = 0;
    if (!muse_ui_image_size(&screen_w, &screen_h)) return stackchan_error("the screen isn't ready");
    const char *error = nullptr;
    size_t len = 0;
    uint8_t *data = stackchan_sd_load(path, &len, &error);
    if (!data) return stackchan_error(error);
    stackchan_image_t img;
    bool ok;
    {
        std::lock_guard<std::mutex> hold(stackchan_internal_ram);
        ok = stackchan_image_decode_jpeg(data, len, screen_w, screen_h, &img, &error);
    }
    free(data);
    if (!ok) return stackchan_error(error);
    ok = muse_ui_image_draw((screen_w - img.width) / 2, (screen_h - img.height) / 2, img.width, img.height,
                            img.pixels);
    free(img.pixels);
    if (!ok) return stackchan_error("the screen didn't take the picture");
    muse_ui_image_done();
    muse_ui_image_hide_after((int)(duration * 1000));
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "path", path);
    cJSON_AddNumberToObject(payload, "width", img.src_width);
    cJSON_AddNumberToObject(payload, "height", img.src_height);
    cJSON_AddNumberToObject(payload, "shown_width", img.width);
    cJSON_AddNumberToObject(payload, "shown_height", img.height);
    cJSON_AddNumberToObject(payload, "duration_s", duration);
    return result;
}

/* sd.fetch: a file from Muse's VM onto the card, GET /fs/raw/ over this
 * device's own session in Range requests, as the SDK's display.draw_file
 * reads one, so its bytes never pass through Muse's words as sd.write's do. */
#define STACKCHAN_FETCH_MAX (16 * 1024 * 1024)
#define STACKCHAN_FETCH_RANGE_TIMEOUT_US (20 * 1000000LL)

/* The one range in flight, filled on the session task. A reply to an earlier
 * range, given up on, carries an older token and is dropped. */
static struct {
    std::mutex lock;
    uint32_t token;
    uint8_t *buf;
    size_t cap, len;
    int status;
    bool done, complete, too_large;
} stackchan_fetch;

static void stackchan_fetch_frame(void *ctx, int status, const uint8_t *data, size_t len, bool end) {
    std::lock_guard<std::mutex> hold(stackchan_fetch.lock);
    if ((uint32_t)(uintptr_t)ctx != stackchan_fetch.token || stackchan_fetch.done) return;
    if (status) stackchan_fetch.status = status;
    bool ok = true;
    if (len && (stackchan_fetch.status == 200 || stackchan_fetch.status == 206)) {
        if (len > stackchan_fetch.cap - stackchan_fetch.len) {
            stackchan_fetch.too_large = true;
            ok = false;
        } else {
            memcpy(stackchan_fetch.buf + stackchan_fetch.len, data, len);
            stackchan_fetch.len += len;
        }
    }
    stackchan_fetch.complete = end && status >= 0 && ok;
    stackchan_fetch.done = end || status < 0 || !ok;
}

/* One range into buf: the HTTP status (or a failure below 0, 0 when it
 * couldn't be sent or timed out), *len the bytes that came. */
static int stackchan_fetch_range(const char *url, size_t offset, uint8_t *buf, size_t cap, size_t *len,
                                 bool *complete) {
    char range[48];
    snprintf(range, sizeof(range), "bytes=%u-%u", (unsigned)offset, (unsigned)(offset + cap - 1));
    const char *headers[] = { "Range", range, nullptr };
    uint32_t token;
    {
        std::lock_guard<std::mutex> hold(stackchan_fetch.lock);
        token = ++stackchan_fetch.token;
        stackchan_fetch.buf = buf;
        stackchan_fetch.cap = cap;
        stackchan_fetch.len = 0;
        stackchan_fetch.status = 0;
        stackchan_fetch.done = stackchan_fetch.complete = stackchan_fetch.too_large = false;
    }
    int64_t id = noise_ctrl_req_open("GET", url, headers, true, stackchan_fetch_frame, (void *)(uintptr_t)token);
    int64_t deadline = esp_timer_get_time() + STACKCHAN_FETCH_RANGE_TIMEOUT_US;
    for (;;) {
        {
            std::lock_guard<std::mutex> hold(stackchan_fetch.lock);
            if (!id || stackchan_fetch.done) break;
        }
        if (esp_timer_get_time() >= deadline) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    int status;
    {
        std::lock_guard<std::mutex> hold(stackchan_fetch.lock);
        stackchan_fetch.token++;
        stackchan_fetch.buf = nullptr;
        *len = stackchan_fetch.len;
        *complete = stackchan_fetch.complete;
        status = stackchan_fetch.too_large ? -1 : stackchan_fetch.done ? stackchan_fetch.status : 0;
    }
    if (id && !*complete) noise_ctrl_req_cancel(id);
    return status;
}

static cJSON *stackchan_sd_fetch_result(cJSON *params) {
    const char *vm_path = stackchan_sd_str(params, "vm_path");
    const char *path = stackchan_sd_str(params, "path");
    if (!vm_path || !*vm_path) return stackchan_error("vm_path is required: the file's path on your VM");
    if (!path) return stackchan_error("path is required: where it goes on the card");
    char *url = stackchan_vm_file_url(vm_path);
    size_t chunk = noise_ctrl_req_max_body();
    uint8_t *buf = url ? (uint8_t *)heap_caps_malloc(chunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
    if (!buf) {
        free(url);
        return stackchan_error("out of memory for the download");
    }
    int64_t t0 = esp_timer_get_time();
    const char *error = nullptr;
    size_t total = 0;
    for (;;) {
        size_t len = 0;
        bool complete = false;
        int status = stackchan_fetch_range(url, total, buf, chunk, &len, &complete);
        if (status == 416) {   /* the file ended on a range's edge, or is empty */
            uint32_t size = 0;
            if (!total) stackchan_sd_write(path, buf, 0, false, true, &size, &error);
            break;
        }
        if (status == 404) error = "no such file on your VM";
        else if (status == 0) error = "no answer from your VM (is the device connected to Muse?)";
        else if (status < 0) error = "the connection to your VM dropped";
        else if ((status != 200 && status != 206) || !complete) error = "your VM refused the file";
        else if (total + len > STACKCHAN_FETCH_MAX) error = "the file is over 16 MB";
        if (error) break;
        uint32_t size = 0;
        if (len && !stackchan_sd_write(path, buf, len, total > 0, true, &size, &error)) break;
        total += len;
        /* 200: the VM sent it whole. A short range is the last. */
        if (status == 200 || len < chunk) break;
    }
    free(buf);
    free(url);
    if (error) {
        if (total) {
            const char *ignored = nullptr;
            stackchan_sd_delete(path, &ignored);   /* no half file left behind */
        }
        return stackchan_error(error);
    }
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "path", path);
    cJSON_AddNumberToObject(payload, "bytes", total);
    cJSON_AddNumberToObject(payload, "seconds", roundf(ms / 100.0f) / 10);
    ESP_LOGI("stackchan", "sd.fetch: %u bytes in %d ms", (unsigned)total, ms);
    return result;
}

typedef struct {
    int command;
    cJSON *params;
    noise_ctrl_session_generation_t generation;
    char *request_id;
} stackchan_sd_job_t;

static QueueHandle_t stackchan_sd_queue;

/* One worker, so card operations never overlap. */
static void stackchan_sd_task(void *arg) {
    /* Its argument, not the global: the global is set only after this task starts. */
    QueueHandle_t queue = (QueueHandle_t)arg;
    for (;;) {
        stackchan_sd_job_t job;
        xQueueReceive(queue, &job, portMAX_DELAY);
        cJSON *result = job.command == STACKCHAN_SD_LIST ? stackchan_sd_list_result(job.params)
                      : job.command == STACKCHAN_SD_READ ? stackchan_sd_read_result(job.params)
                      : job.command == STACKCHAN_SD_WRITE ? stackchan_sd_write_result(job.params)
                      : job.command == STACKCHAN_SD_DELETE ? stackchan_sd_delete_result(job.params)
                      : job.command == STACKCHAN_SD_SHOW_IMAGE ? stackchan_sd_show_image_result(job.params)
                                                               : stackchan_sd_fetch_result(job.params);
        stackchan_reply(job.generation, job.request_id, result);
        cJSON_Delete(job.params);
        free(job.request_id);
    }
}

static bool stackchan_sd_start(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                               const char *request_id) {
    static std::once_flag once;
    /* PSRAM stack, as the camera's: internal RAM is what the camera runs short of. */
    std::call_once(once, [] {
        QueueHandle_t q = xQueueCreate(4, sizeof(stackchan_sd_job_t));
        if (q && xTaskCreatePinnedToCoreWithCaps(stackchan_sd_task, "stackchan_sd", 8192, q, 4, nullptr,
                                                 tskNO_AFFINITY, MALLOC_CAP_SPIRAM) == pdPASS) {
            stackchan_sd_queue = q;
        } else if (q) {
            vQueueDelete(q);
        }
    });
    if (!stackchan_sd_queue) return false;
    stackchan_sd_job_t job = {};
    job.command = stackchan_sd_command(command);
    job.generation = generation;
    job.request_id = strdup(request_id);
    job.params = params ? cJSON_Duplicate(params, true) : cJSON_CreateObject();
    if (!job.request_id || !job.params || xQueueSend(stackchan_sd_queue, &job, 0) != pdTRUE) {
        free(job.request_id);
        cJSON_Delete(job.params);
        return false;
    }
    return true;
}

/* ---- Audio ----
 *
 * The SDK's voice task owns the speaker and has no way to take other sound,
 * so this plays with muse_audio_write() only while that task leaves the
 * speaker alone: not while Muse speaks (between a turn's messages it keeps
 * writing silence), not while the user talks, never in a live call. So
 * audio.play answers at once and the sound waits for the turn to end: it
 * always comes after Muse's voice, whenever in the turn Muse asked. With
 * now, it plays at once if the speaker is free and answers when it's over,
 * which also holds Muse's next words back until then. */

#define STACKCHAN_AUDIO_PLAY_MAX_S 60
#define STACKCHAN_AUDIO_WAIT_MAX_S 120
#define STACKCHAN_AUDIO_IDLE_TICKS 5   /* x 100 ms */

extern const uint8_t stackchan_shutter_start[] asm("_binary_camera_shutter_ogg_start");
extern const uint8_t stackchan_shutter_end[] asm("_binary_camera_shutter_ogg_end");

typedef struct {
    char *path;              /* null: data, the shutter's or a timeline's */
    noise_ctrl_session_generation_t generation;
    char *request_id;        /* null: nobody to answer */
    bool now;
    const uint8_t *data;
    size_t len;
    bool owned;              /* data is the job's to free */
} stackchan_audio_job_t;

static QueueHandle_t stackchan_audio_queue;
static std::atomic<bool> stackchan_audio_busy{false};
static std::atomic<bool> stackchan_audio_stop{false};

static bool stackchan_speaker_free(void) {
    muse_mode_t mode = muse_state_mode(nullptr);
    return mode != MUSE_MODE_SPEAKING && mode != MUSE_MODE_LISTENING && !muse_voice_in_call();
}

typedef struct {
    int64_t deadline_us;
} stackchan_play_ctx_t;

static bool stackchan_audio_sink(const int16_t *pcm, size_t frames, void *arg) {
    stackchan_play_ctx_t *ctx = (stackchan_play_ctx_t *)arg;
    while (frames) {
        if (stackchan_audio_stop.load() || esp_timer_get_time() > ctx->deadline_us || !stackchan_speaker_free()) {
            return false;
        }
        size_t n = frames > MUSE_AUDIO_CHUNK ? MUSE_AUDIO_CHUNK : frames;
        muse_audio_write(pcm, n);
        muse_state_poke();   /* playing is activity: no auto-sleep mid-sound */
        pcm += n;
        frames -= n;
    }
    return true;
}

static bool stackchan_audio_play(const uint8_t *data, size_t len, stackchan_audio_info_t *info, const char **error) {
    stackchan_play_ctx_t ctx = { esp_timer_get_time() + (int64_t)STACKCHAN_AUDIO_PLAY_MAX_S * 1000000 };
    stackchan_wake_playback(true);   /* never wake on its own sound */
    bool ok = stackchan_audio_decode(data, len, MUSE_AUDIO_RATE, stackchan_audio_sink, &ctx, info, error);
    if (info->frames_out) muse_audio_write_end();
    stackchan_wake_playback(false);
    return ok;
}

static void stackchan_audio_run(stackchan_audio_job_t *job) {
    stackchan_audio_info_t info = {};
    const char *error = nullptr;
    if (!job->path) {
        if (stackchan_speaker_free() && !muse_voice_resting()) {
            stackchan_audio_play(job->data, job->len, &info, &error);
        }
        if (job->owned) free((void *)job->data);
        return;
    }
    size_t len = 0;
    uint8_t *data = stackchan_sd_load(job->path, &len, &error);
    if (!data) {
        stackchan_reply(job->generation, job->request_id, stackchan_error(error));
        return;
    }
    stackchan_audio_kind_t kind = stackchan_audio_kind(data, len);
    if (muse_voice_in_call() || muse_voice_resting() || kind == STACKCHAN_AUDIO_UNKNOWN) {
        stackchan_reply(job->generation, job->request_id,
                     stackchan_error(muse_voice_in_call()    ? "can't play during a live call"
                                     : muse_voice_resting() ? "the speaker is off while the device sleeps"
                                                            : "not a WAV, MP3, Ogg (Opus or Vorbis), FLAC, AAC or M4A file"));
        free(data);
        return;
    }
    cJSON *payload;
    if (job->now) {
        if (!stackchan_speaker_free()) {
            stackchan_reply(job->generation, job->request_id,
                            stackchan_error("the speaker is in use (you're speaking, or the user is); "
                                            "without now it plays after your reply"));
        } else {
            bool ok = stackchan_audio_play(data, len, &info, &error);
            cJSON *result = ok ? stackchan_ok(&payload) : stackchan_error(error ? error : "playback failed");
            if (ok) {
                cJSON_AddStringToObject(payload, "path", job->path);
                cJSON_AddStringToObject(payload, "format", info.format);
                cJSON_AddNumberToObject(payload, "played_s", roundf(info.frames_out * 10.0f / MUSE_AUDIO_RATE) / 10);
                cJSON_AddBoolToObject(payload, "stopped_early", info.stopped);
            }
            stackchan_reply(job->generation, job->request_id, result);
        }
        free(data);
        return;
    }
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddStringToObject(payload, "path", job->path);
    cJSON_AddStringToObject(payload, "format", stackchan_audio_kind_name(kind));
    cJSON_AddBoolToObject(payload, "queued", true);
    cJSON_AddStringToObject(payload, "plays", "after your reply, when this turn ends");
    stackchan_reply(job->generation, job->request_id, result);
    /* Idle for a moment, not just once: the reply after this answer hasn't
     * necessarily started yet. */
    int64_t until = esp_timer_get_time() + (int64_t)STACKCHAN_AUDIO_WAIT_MAX_S * 1000000;
    int idle_ticks = 0;
    while (!stackchan_audio_stop.load() && esp_timer_get_time() < until && idle_ticks < STACKCHAN_AUDIO_IDLE_TICKS) {
        idle_ticks = muse_state_mode(nullptr) == MUSE_MODE_IDLE && !muse_voice_in_call() ? idle_ticks + 1 : 0;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!stackchan_audio_stop.load() && esp_timer_get_time() < until && !muse_voice_resting()) {
        stackchan_audio_play(data, len, &info, &error);
    }
    free(data);
}

static void stackchan_audio_task(void *arg) {
    (void)arg;
    for (;;) {
        stackchan_audio_job_t job;
        xQueueReceive(stackchan_audio_queue, &job, portMAX_DELAY);
        stackchan_audio_run(&job);
        free(job.path);
        free(job.request_id);
        stackchan_audio_busy.store(false);
    }
}

/* False: a sound is already playing or waiting (or no memory). */
static bool stackchan_audio_enqueue(const char *path, noise_ctrl_session_generation_t generation,
                                    const char *request_id, bool now, const uint8_t *data = nullptr,
                                    size_t len = 0, bool owned = false) {
    bool idle = false;
    if (!stackchan_audio_busy.compare_exchange_strong(idle, true)) return false;
    if (!stackchan_audio_queue) {
        stackchan_audio_queue = xQueueCreate(1, sizeof(stackchan_audio_job_t));
        /* The decoders want a deep stack; PSRAM keeps it off internal RAM. */
        if (!stackchan_audio_queue ||
            xTaskCreatePinnedToCoreWithCaps(stackchan_audio_task, "stackchan_audio", 16384, nullptr, 5, nullptr,
                                            tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
            if (stackchan_audio_queue) vQueueDelete(stackchan_audio_queue);
            stackchan_audio_queue = nullptr;
            stackchan_audio_busy.store(false);
            return false;
        }
    }
    stackchan_audio_job_t job = {};
    job.path = path ? strdup(path) : nullptr;
    job.generation = generation;
    job.request_id = request_id ? strdup(request_id) : nullptr;
    job.now = now;
    job.data = data;
    job.len = len;
    job.owned = owned;
    stackchan_audio_stop.store(false);
    if ((path && !job.path) || (request_id && !job.request_id) ||
        xQueueSend(stackchan_audio_queue, &job, 0) != pdTRUE) {
        free(job.path);
        free(job.request_id);
        stackchan_audio_busy.store(false);
        return false;
    }
    return true;
}

static void stackchan_audio_shutter(void) {
    stackchan_audio_enqueue(nullptr, 0, nullptr, true, stackchan_shutter_start,
                            stackchan_shutter_end - stackchan_shutter_start);
}

/* ---- Timeline ----
 *
 * timeline.play runs commands at set times: [{at, do, ...its params}], from
 * the request itself or a JSON file on the card. Its sounds and pictures are
 * read (and decoded) before it starts, so a step's time isn't spent on the
 * card or the decoder. Its sounds share the speaker as audio.play's do:
 * start "now" runs it before Muse speaks and answers at the end, holding
 * Muse's voice back until then; "after_reply" runs it after the turn. */

#define STACKCHAN_TIMELINE_STEPS_MAX 200
#define STACKCHAN_TIMELINE_AT_MAX_S 120
#define STACKCHAN_TIMELINE_PRELOAD_MAX (3 * 512 * 1024)

typedef struct {
    double at;
    const char *command;     /* in params, which owns it */
    cJSON *params;           /* the step itself: at and do are ignored by the commands */
    uint8_t *sound;          /* audio.play's file */
    size_t sound_len;
    stackchan_image_t image; /* sd.show_image's picture */
    double image_s;
} stackchan_step_t;

typedef struct {
    cJSON *request;          /* a copy of timeline.play's params */
    noise_ctrl_session_generation_t generation;
    char *request_id;
} stackchan_timeline_job_t;

static QueueHandle_t stackchan_timeline_queue;
static std::atomic<bool> stackchan_timeline_busy{false};
static std::atomic<bool> stackchan_timeline_stop{false};

static const char *const stackchan_timeline_commands[] = {
    "stackchan.look", "stackchan.motion", "stackchan.leds", "sd.show_image", "audio.play", "audio.stop",
};

static void stackchan_steps_free(stackchan_step_t *steps, int count) {
    for (int i = 0; i < count; i++) {
        free(steps[i].sound);
        free(steps[i].image.pixels);
    }
    free(steps);
}

/* The steps, sorted by time, their files read; null with *error otherwise.
 * *source is the parsed JSON the steps point into, the caller's to delete. */
static stackchan_step_t *stackchan_timeline_load(cJSON *request, cJSON **source, int *count, char *error,
                                                 size_t error_len) {
    *source = nullptr;
    *count = 0;
    cJSON *steps = cJSON_GetObjectItem(request, "steps");
    const char *path = stackchan_sd_str(request, "path");
    if (cJSON_IsString(steps)) {
        steps = *source = cJSON_Parse(steps->valuestring);
    } else if (!steps && path) {
        const char *load_error = nullptr;
        size_t len = 0;
        uint8_t *data = stackchan_sd_load(path, &len, &load_error);
        if (!data) {
            snprintf(error, error_len, "%s: %s", path, load_error);
            return nullptr;
        }
        *source = cJSON_ParseWithLength((const char *)data, len);
        free(data);
        steps = cJSON_IsObject(*source) ? cJSON_GetObjectItem(*source, "steps") : *source;
    } else if (steps && path) {
        snprintf(error, error_len, "give steps or path, not both");
        return nullptr;
    }
    if (!cJSON_IsArray(steps)) {
        snprintf(error, error_len, "steps must be a JSON array of {at, do, ...}");
        return nullptr;
    }
    int n = cJSON_GetArraySize(steps);
    if (n < 1 || n > STACKCHAN_TIMELINE_STEPS_MAX) {
        snprintf(error, error_len, "a timeline has 1..%d steps", STACKCHAN_TIMELINE_STEPS_MAX);
        return nullptr;
    }
    stackchan_step_t *out = (stackchan_step_t *)heap_caps_calloc(n, sizeof(*out), MALLOC_CAP_SPIRAM);
    if (!out) {
        snprintf(error, error_len, "out of memory for the steps");
        return nullptr;
    }
    size_t preloaded = 0;
    int i = 0;
    for (cJSON *step = steps->child; step; step = step->next, i++) {
        stackchan_step_t *st = &out[i];
        cJSON *at = cJSON_GetObjectItem(step, "at");
        cJSON *what = cJSON_GetObjectItem(step, "do");
        bool known = false;
        for (const char *name : stackchan_timeline_commands) {
            known = known || (cJSON_IsString(what) && !strcmp(what->valuestring, name));
        }
        if (!cJSON_IsObject(step) || !cJSON_IsNumber(at) || !(at->valuedouble >= 0) ||
            at->valuedouble > STACKCHAN_TIMELINE_AT_MAX_S || !known) {
            snprintf(error, error_len,
                     "step %d: needs at (0..%d s) and do (stackchan.look, stackchan.motion, stackchan.leds, "
                     "sd.show_image, audio.play or audio.stop)",
                     i, STACKCHAN_TIMELINE_AT_MAX_S);
            stackchan_steps_free(out, n);
            return nullptr;
        }
        st->at = at->valuedouble;
        st->command = what->valuestring;
        st->params = step;
        const char *file = stackchan_sd_str(step, "path");
        bool sound = !strcmp(st->command, "audio.play"), picture = !strcmp(st->command, "sd.show_image");
        if ((sound || picture) && !file) {
            snprintf(error, error_len, "step %d: %s needs path", i, st->command);
            stackchan_steps_free(out, n);
            return nullptr;
        }
        const char *step_error = nullptr;
        if (sound) {
            st->sound = stackchan_sd_load(file, &st->sound_len, &step_error);
            if (st->sound && stackchan_audio_kind(st->sound, st->sound_len) == STACKCHAN_AUDIO_UNKNOWN) {
                step_error = "not a WAV, MP3, Ogg (Opus or Vorbis), FLAC, AAC or M4A file";
            }
            preloaded += st->sound_len;
        } else if (picture) {
            bool has = false;
            st->image_s = STACKCHAN_IMAGE_SHOW_DEFAULT_S;
            if (!stackchan_number(step, "duration_s", 0, 3600, &has, &st->image_s)) {
                step_error = "duration_s is 0..3600";
            }
            int w = 0, h = 0;
            size_t len = 0;
            uint8_t *data = step_error ? nullptr : stackchan_sd_load(file, &len, &step_error);
            if (data && !muse_ui_image_size(&w, &h)) step_error = "the screen isn't ready";
            if (data && !step_error) {
                std::lock_guard<std::mutex> hold(stackchan_internal_ram);
                stackchan_image_decode_jpeg(data, len, w, h, &st->image, &step_error);
            }
            free(data);
            preloaded += (size_t)st->image.width * st->image.height * 2;
        }
        if (!step_error && preloaded > STACKCHAN_TIMELINE_PRELOAD_MAX) {
            step_error = "the timeline's sounds and pictures pass 1.5 MB";
        }
        if (step_error) {
            snprintf(error, error_len, "step %d (%s %s): %s", i, st->command, file ? file : "", step_error);
            stackchan_steps_free(out, n);
            return nullptr;
        }
    }
    /* Stable, so steps at the same time keep their order. */
    std::stable_sort(out, out + n, [](const stackchan_step_t &a, const stackchan_step_t &b) { return a.at < b.at; });
    *count = n;
    return out;
}

static bool stackchan_timeline_interrupted(void) {
    return stackchan_timeline_stop.load() || muse_state_mode(nullptr) == MUSE_MODE_LISTENING ||
           muse_voice_in_call();
}

/* Waits until us, false when stopped first. */
static bool stackchan_timeline_wait(int64_t us) {
    for (;;) {
        if (stackchan_timeline_interrupted()) return false;
        int64_t left = us - esp_timer_get_time();
        if (left <= 0) return true;
        vTaskDelay(pdMS_TO_TICKS(left > 50000 ? 50 : left / 1000 + 1));
    }
}

typedef struct {
    bool sounded, pictured, lit, moved;
} stackchan_timeline_used_t;

static void stackchan_timeline_step(stackchan_step_t *st, stackchan_timeline_used_t *used, cJSON *errors) {
    const char *error = nullptr;
    cJSON *result = nullptr;
    if (!strcmp(st->command, "stackchan.look")) result = stackchan_look(st->params), used->moved = true;
    else if (!strcmp(st->command, "stackchan.motion")) result = stackchan_motion(st->params), used->moved = true;
    else if (!strcmp(st->command, "stackchan.leds")) result = stackchan_leds(st->params), used->lit = true;
    else if (!strcmp(st->command, "audio.stop")) stackchan_audio_stop.store(true);
    else if (!strcmp(st->command, "sd.show_image")) {
        int w = 0, h = 0;
        if (!muse_ui_image_size(&w, &h) ||
            !muse_ui_image_draw((w - st->image.width) / 2, (h - st->image.height) / 2, st->image.width,
                                st->image.height, st->image.pixels)) {
            error = "the screen didn't take the picture";
        } else {
            muse_ui_image_done();
            muse_ui_image_hide_after((int)(st->image_s * 1000));
            used->pictured = true;
        }
    } else if (!strcmp(st->command, "audio.play")) {
        /* A sound still playing, the timeline's own or not, gives way. */
        if (stackchan_audio_busy.load()) {
            stackchan_audio_stop.store(true);
            int64_t until = esp_timer_get_time() + 300000;
            while (stackchan_audio_busy.load() && esp_timer_get_time() < until) vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!stackchan_speaker_free()) {
            error = "the speaker is in use";
        } else if (stackchan_audio_enqueue(nullptr, 0, nullptr, true, st->sound, st->sound_len, true)) {
            st->sound = nullptr;   /* the audio task frees it */
            used->sounded = true;
        } else {
            error = "another sound is still playing";
        }
    }
    if (result) {
        cJSON *failure = cJSON_IsTrue(cJSON_GetObjectItem(result, "ok")) ? nullptr
                                                                         : cJSON_GetObjectItem(result, "error");
        cJSON *message = failure ? cJSON_GetObjectItem(failure, "message") : nullptr;
        if (failure) error = cJSON_IsString(message) ? message->valuestring : "failed";
    }
    if (error) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "at", st->at);
        cJSON_AddStringToObject(e, "do", st->command);
        cJSON_AddStringToObject(e, "error", error);   /* copied, before result goes */
        cJSON_AddItemToArray(errors, e);
    }
    cJSON_Delete(result);
}

/* Runs the steps; the result's payload gets ran, errors and stopped_early. */
static void stackchan_timeline_run(stackchan_step_t *steps, int count, cJSON *payload) {
    cJSON *errors = cJSON_CreateArray();
    stackchan_timeline_used_t used = {};
    bool stopped = false;
    int ran = 0;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < count; i++) {
        if (!stackchan_timeline_wait(t0 + (int64_t)(steps[i].at * 1000000))) {
            stopped = true;
            break;
        }
        stackchan_timeline_step(&steps[i], &used, errors);
        ran++;
    }
    /* Over when its sound is, so Muse doesn't speak over it. */
    while (!stopped && used.sounded && stackchan_audio_busy.load()) {
        if (stackchan_timeline_interrupted()) stopped = true;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    /* Cut short, its later steps can't undo what it started: undone here. */
    if (stopped) {
        if (used.sounded) stackchan_audio_stop.store(true);
        if (used.pictured) muse_ui_image_hide();
        if (used.lit) stackchan_body_leds(STACKCHAN_SIDE_BOTH, 0, 0, 0, STACKCHAN_LED_SOLID, 0);
        if (used.moved) {
            const float yaw = 0, pitch = 15;
            stackchan_body_look(&yaw, &pitch, 90, false);
        }
    }
    cJSON_AddNumberToObject(payload, "ran", ran);
    cJSON_AddNumberToObject(payload, "elapsed_s", roundf((esp_timer_get_time() - t0) / 100000.0f) / 10);
    cJSON_AddBoolToObject(payload, "stopped_early", stopped);
    cJSON_AddItemToObject(payload, "errors", errors);
}

static void stackchan_timeline_task(void *arg) {
    /* Its argument, not the global: the global is set only after this task starts. */
    QueueHandle_t queue = (QueueHandle_t)arg;
    for (;;) {
        stackchan_timeline_job_t job;
        xQueueReceive(queue, &job, portMAX_DELAY);
        char error[160] = "";
        cJSON *source = nullptr;
        int count = 0;
        stackchan_step_t *steps = stackchan_timeline_load(job.request, &source, &count, error, sizeof(error));
        cJSON *start = cJSON_GetObjectItem(job.request, "start");
        bool now = cJSON_IsString(start) && !strcmp(start->valuestring, "now");
        bool has_sound = false;
        for (int i = 0; i < count; i++) has_sound = has_sound || steps[i].sound;
        if (steps && now && has_sound && !stackchan_speaker_free()) {
            snprintf(error, sizeof(error), "the speaker is in use (you're speaking, or the user is); without "
                                           "start now it runs after your reply");
            stackchan_steps_free(steps, count);
            steps = nullptr;
        }
        if (!steps) {
            stackchan_reply(job.generation, job.request_id, stackchan_error(error));
        } else {
            cJSON *payload;
            cJSON *result = stackchan_ok(&payload);
            cJSON_AddNumberToObject(payload, "steps", count);
            cJSON_AddNumberToObject(payload, "duration_s", steps[count - 1].at);
            if (now) {
                stackchan_timeline_run(steps, count, payload);
                stackchan_reply(job.generation, job.request_id, result);
            } else {
                cJSON_AddBoolToObject(payload, "queued", true);
                cJSON_AddStringToObject(payload, "plays", "after your reply, when this turn ends");
                stackchan_reply(job.generation, job.request_id, result);
                int64_t until = esp_timer_get_time() + (int64_t)STACKCHAN_AUDIO_WAIT_MAX_S * 1000000;
                int idle_ticks = 0;
                while (!stackchan_timeline_stop.load() && esp_timer_get_time() < until &&
                       idle_ticks < STACKCHAN_AUDIO_IDLE_TICKS) {
                    idle_ticks = muse_state_mode(nullptr) == MUSE_MODE_IDLE && !muse_voice_in_call() ? idle_ticks + 1 : 0;
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                if (!stackchan_timeline_stop.load() && esp_timer_get_time() < until && !muse_voice_resting()) {
                    cJSON *after = cJSON_CreateObject();
                    stackchan_timeline_run(steps, count, after);
                    char *log = cJSON_PrintUnformatted(after);
                    ESP_LOGI("stackchan", "timeline after the reply: %s", log ? log : "");
                    cJSON_free(log);
                    cJSON_Delete(after);
                }
            }
            stackchan_steps_free(steps, count);
        }
        cJSON_Delete(source);
        cJSON_Delete(job.request);
        free(job.request_id);
        stackchan_timeline_busy.store(false);
    }
}

/* True when the job owns the reply. */
static bool stackchan_timeline_start(cJSON *params, noise_ctrl_session_generation_t generation,
                                     const char *request_id) {
    static std::once_flag once;
    /* PSRAM stack, as the others': internal RAM is what runs short. */
    std::call_once(once, [] {
        QueueHandle_t q = xQueueCreate(1, sizeof(stackchan_timeline_job_t));
        if (q && xTaskCreatePinnedToCoreWithCaps(stackchan_timeline_task, "stackchan_timeline", 8192, q, 5,
                                                 nullptr, tskNO_AFFINITY, MALLOC_CAP_SPIRAM) == pdPASS) {
            stackchan_timeline_queue = q;
        } else if (q) {
            vQueueDelete(q);
        }
    });
    bool idle = false;
    if (!stackchan_timeline_queue || !stackchan_timeline_busy.compare_exchange_strong(idle, true)) return false;
    stackchan_timeline_job_t job = {};
    job.request = params ? cJSON_Duplicate(params, true) : cJSON_CreateObject();
    job.generation = generation;
    job.request_id = request_id ? strdup(request_id) : nullptr;
    stackchan_timeline_stop.store(false);
    if (!job.request || (request_id && !job.request_id) || xQueueSend(stackchan_timeline_queue, &job, 0) != pdTRUE) {
        cJSON_Delete(job.request);
        free(job.request_id);
        stackchan_timeline_busy.store(false);
        return false;
    }
    return true;
}

static bool stackchan_invoke(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                             const char *request_id) {
    cJSON *result;
    if (!strcmp(command, "stackchan.look")) result = stackchan_look(params);
    else if (!strcmp(command, "stackchan.motion")) result = stackchan_motion(params);
    else if (!strcmp(command, "stackchan.leds")) result = stackchan_leds(params);
    else if (!strcmp(command, "stackchan.status")) result = stackchan_status_result();
    else if (!strcmp(command, "stackchan.help")) result = stackchan_help_result(params);
    else if (!strncmp(command, "sd.", 3) && stackchan_sd_command(command) >= 0) {
        if (stackchan_sd_start(command, params, generation, request_id)) return true;
        result = stackchan_error("the SD card is busy; try again");
    }
    else if (!strcmp(command, "audio.play")) {
        const char *path = stackchan_sd_str(params, "path");
        if (!path) result = stackchan_error("path is required");
        else if (stackchan_audio_enqueue(path, generation, request_id,
                                         cJSON_IsTrue(cJSON_GetObjectItem(params, "now")))) return true;
        else result = stackchan_error("a sound is already playing or waiting; audio.stop ends it");
    }
    else if (!strcmp(command, "audio.stop")) {
        bool was = stackchan_audio_busy.load();
        stackchan_audio_stop.store(true);
        cJSON *payload;
        result = stackchan_ok(&payload);
        cJSON_AddBoolToObject(payload, "stopped", was);
    }
    else if (!strcmp(command, "timeline.play")) {
        if (stackchan_timeline_start(params, generation, request_id)) return true;
        result = stackchan_error("a timeline is running; timeline.stop ends it");
    }
    else if (!strcmp(command, "timeline.stop")) {
        bool was = stackchan_timeline_busy.load();
        stackchan_timeline_stop.store(true);
        cJSON *payload;
        result = stackchan_ok(&payload);
        cJSON_AddBoolToObject(payload, "stopped", was);
    }
    else if (!strcmp(command, "camera.capture")) {
        if (stackchan_camera_start(generation, request_id)) return true;
        result = stackchan_error(stackchan_camera_output_ok() ? "can't start the capture"
                                                              : "camera output needs this connection's token proof");
    }
    else return false;
    stackchan_reply(generation, request_id, result);
    return true;
}

/* ---- USB console ----
 *
 * ">sc <id> <command> [params as JSON]" on the SDK's USB console runs a
 * command as if Muse had asked, Muse or no Muse (tools/stackchan.py); the
 * answer is one line, "@sc <id> <result JSON>". ">sc <id> mem" answers with
 * the heap. The SDK keeps its one console hook to itself, so the link wraps
 * the setter (STACKCHAN_CONSOLE in components/stackchan_body/CMakeLists.txt)
 * and this hook goes in front of the SDK's. */

static void stackchan_console_print(const char *id, cJSON *result) {
    char *json = cJSON_PrintUnformatted(result);
    cJSON_Delete(result);
    const char *body = json ? json : "{\"ok\":false,\"error\":{\"message\":\"out of memory for the answer\"}}";
    size_t len = 4 + strlen(id) + 1 + strlen(body) + 1;
    char *line = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (line) {
        snprintf(line, len + 1, "@sc %s %s\n", id, body);
        /* One write: a log line from another task can't land inside it. */
        fwrite(line, 1, len, stdout);
        fflush(stdout);
        free(line);
    }
    cJSON_free(json);
}

#if STACKCHAN_CONSOLE
static cJSON *stackchan_mem_result(void) {
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    cJSON_AddNumberToObject(payload, "internal_free", heap_caps_get_free_size(internal));
    cJSON_AddNumberToObject(payload, "internal_largest", heap_caps_get_largest_free_block(internal));
    cJSON_AddNumberToObject(payload, "internal_min", heap_caps_get_minimum_free_size(internal));
    cJSON_AddNumberToObject(payload, "dma_free", heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(payload, "dma_largest",
                            heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(payload, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(payload, "psram_min", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(payload, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    return result;
}

static bool (*stackchan_sdk_console_hook)(const char *line);

static void stackchan_console_run(const char *line) {
    char id[24] = "", command[48] = "";
    int used = 0;
    if (sscanf(line, "%23s %47s %n", id, command, &used) < 2) {
        stackchan_console_print(id[0] ? id : "?", stackchan_error("usage: >sc <id> <command> [params as JSON]"));
        return;
    }
    char rid[sizeof(STACKCHAN_CONSOLE_ID) + sizeof(id)];
    snprintf(rid, sizeof(rid), "%s%s", STACKCHAN_CONSOLE_ID, id);
    if (!strcmp(command, "mem")) {
        stackchan_console_print(id, stackchan_mem_result());
        return;
    }
    if (!strcmp(command, "register")) {
        cJSON *payload = nullptr;
        cJSON *result = stackchan_register_bytes ? stackchan_ok(&payload)
                                                 : stackchan_error("not registered with Muse since boot");
        if (stackchan_register_bytes) {
            cJSON_AddNumberToObject(payload, "commands_bytes", stackchan_register_bytes);
            cJSON_AddNumberToObject(payload, "warn_bytes", STACKCHAN_REGISTER_WARN);
            cJSON_AddNumberToObject(payload, "limit_bytes", STACKCHAN_REGISTER_LIMIT);
        }
        stackchan_console_print(id, result);
        return;
    }
    const char *rest = line + used;
    cJSON *params = *rest ? cJSON_Parse(rest) : cJSON_CreateObject();
    if (!cJSON_IsObject(params)) {
        cJSON_Delete(params);
        stackchan_console_print(id, stackchan_error("the params aren't a JSON object"));
        return;
    }
    stackchan_body_start_once();
    if (!PRODUCT_CONTROL_INVOKE(command, params, 0, rid)) {
        stackchan_console_print(id, stackchan_error("no such command"));
    }
    cJSON_Delete(params);
}

static bool stackchan_console_line(const char *line) {
    if (!strncmp(line, "sc ", 3)) {
        stackchan_console_run(line + 3);
        return true;
    }
    return stackchan_sdk_console_hook && stackchan_sdk_console_hook(line);
}

extern "C" void __real_muse_input_set_console_hook(bool (*hook)(const char *line));
extern "C" void __wrap_muse_input_set_console_hook(bool (*hook)(const char *line)) {
    stackchan_sdk_console_hook = hook;
    __real_muse_input_set_console_hook(stackchan_console_line);
}
#endif
