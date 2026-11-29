/* Included by the SDK's main/noise_control.cpp after queue_result and the
 * JSON builders (the SDK's esp32/docs/product-integration.md). Every command here
 * only queues work for the body task or copies its state, so none blocks the
 * session. */
#pragma once

static void stackchan_register_sd_commands(cJSON *commands);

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

/* description may be null: link.register is sent on every connect within
 * 8 KB, so the details live in stackchan.help and descriptions stay short. */
static cJSON *stackchan_param(const char *type, const char *description) {
    cJSON *param = cJSON_CreateObject();
    cJSON_AddStringToObject(param, "type", type);
    if (description) cJSON_AddStringToObject(param, "description", description);
    return param;
}

static void stackchan_register_commands(cJSON *commands) {
    /* Registration is the first thing a session does, so the body comes up
     * with the first connection. */
    stackchan_body_start_once();

    cJSON *help = cJSON_CreateObject();
    cJSON_AddItemToObject(help, "topic", string_param("A command name, e.g. sd.read; absent lists them."));
    add_command(commands, "stackchan.help",
                "How to use this robot's commands (stackchan.*, sd.*, audio.*, camera.capture): ranges, limits, examples.",
                nullptr, help);

    cJSON *look = cJSON_CreateObject();
    cJSON_AddItemToObject(look, "yaw", stackchan_param("number", "-128 (its left)..128"));
    cJSON_AddItemToObject(look, "pitch", stackchan_param("number", "3 (down)..87 (up)"));
    cJSON_AddItemToObject(look, "speed", stackchan_param("number", "deg/s, 10..360"));
    cJSON_AddItemToObject(look, "relax", stackchan_param("boolean", nullptr));
    add_command(commands, "stackchan.look", "Turn the head, or relax its servos.", nullptr, look);

    cJSON *motion_required = cJSON_CreateObject();
    cJSON_AddItemToObject(motion_required, "name", string_param("nod, shake, happy, look_around, panic, robot"));
    add_command(commands, "stackchan.motion", "Play a canned head motion.", motion_required, nullptr);

    cJSON *leds_required = cJSON_CreateObject();
    cJSON_AddItemToObject(leds_required, "red", stackchan_param("integer", "0..168"));
    cJSON_AddItemToObject(leds_required, "green", stackchan_param("integer", "0..168"));
    cJSON_AddItemToObject(leds_required, "blue", stackchan_param("integer", "0..168"));
    cJSON *leds_optional = cJSON_CreateObject();
    cJSON_AddItemToObject(leds_optional, "side", string_param("both, left, right"));
    cJSON_AddItemToObject(leds_optional, "effect", string_param("solid, pulse, blink, rainbow"));
    cJSON_AddItemToObject(leds_optional, "duration_s", stackchan_param("integer", nullptr));
    add_command(commands, "stackchan.leds", "Light the body's RGB LEDs.", leds_required, leds_optional);

    add_command(commands, "stackchan.status", "Head position, motion, body parts and head pats.", nullptr,
                nullptr);

    /* The SDK's own camera.capture is only built for its camera boards, so
     * the CoreS3 takes the same name and result shape. */
    add_command(commands, "camera.capture",
                "Capture one still 320x240 JPEG frame from the camera in the face, above the screen. "
                "The frame is returned as base64 only when this command is explicitly invoked.",
                nullptr, nullptr);
    cJSON_AddNumberToObject(cJSON_GetObjectItem(commands, "camera.capture"), "timeout_ms", 30000);

    stackchan_register_sd_commands(commands);

    cJSON *play_req = cJSON_CreateObject();
    cJSON_AddItemToObject(play_req, "path", string_param("A sound file on the microSD card"));
    cJSON *play_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(play_opt, "now", stackchan_param("boolean", "play before you speak"));
    add_command(commands, "audio.play", "Play a sound file (WAV, MP3, Ogg Opus/Vorbis, FLAC, AAC) on the speaker.",
                play_req, play_opt);
    /* now waits for the sound: up to 60 s, after the file loads. */
    cJSON_AddNumberToObject(cJSON_GetObjectItem(commands, "audio.play"), "timeout_ms", 90000);
    add_command(commands, "audio.stop", "Stop the sound audio.play is playing.", nullptr, nullptr);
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
    (void)arg;
    for (;;) {
        stackchan_camera_job_t job;
        xQueueReceive(stackchan_camera_queue, &job, portMAX_DELAY);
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
        if (q && xTaskCreatePinnedToCoreWithCaps(stackchan_camera_task, "camera_capture", 8192, nullptr, 4, nullptr,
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

static cJSON *stackchan_motion(cJSON *params) {
    cJSON *name = params ? cJSON_GetObjectItem(params, "name") : nullptr;
    const stackchan_motion_t *motion = cJSON_IsString(name) ? stackchan_motion_find(name->valuestring) : nullptr;
    if (!motion) {
        return stackchan_error("unknown motion name");
    }
    stackchan_body_status_t st;
    stackchan_body_status(&st);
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
/* An inbound frame holds about 12 KB, so a write's data stays near this. */
#define STACKCHAN_SD_WRITE_HINT "8 KB"

enum { STACKCHAN_SD_LIST, STACKCHAN_SD_READ, STACKCHAN_SD_WRITE, STACKCHAN_SD_DELETE, STACKCHAN_SD_SHOW_IMAGE };
static const char *const stackchan_sd_names[] = { "sd.list", "sd.read", "sd.write", "sd.delete", "sd.show_image" };

static int stackchan_sd_command(const char *command) {
    for (int i = 0; i < 5; i++) {
        if (!strcmp(command, stackchan_sd_names[i])) return i;
    }
    return -1;
}

static void stackchan_register_sd_commands(cJSON *commands) {
    cJSON *list_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(list_opt, "path", string_param(nullptr));
    cJSON_AddItemToObject(list_opt, "space", stackchan_param("boolean", nullptr));
    add_command(commands, "sd.list", "List a directory on the microSD card.", nullptr, list_opt);

    cJSON *read_req = cJSON_CreateObject();
    cJSON_AddItemToObject(read_req, "path", string_param(nullptr));
    cJSON *read_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(read_opt, "offset", stackchan_param("integer", nullptr));
    cJSON_AddItemToObject(read_opt, "length", stackchan_param("integer", "up to 8192"));
    cJSON_AddItemToObject(read_opt, "encoding", string_param("text or base64"));
    add_command(commands, "sd.read", "Read part of a file on the microSD card.", read_req, read_opt);

    cJSON *write_req = cJSON_CreateObject();
    cJSON_AddItemToObject(write_req, "path", string_param(nullptr));
    cJSON *write_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(write_opt, "text", string_param(nullptr));
    cJSON_AddItemToObject(write_opt, "data_base64", string_param(nullptr));
    cJSON_AddItemToObject(write_opt, "append", stackchan_param("boolean", nullptr));
    add_command(commands, "sd.write", "Write a file on the microSD card, up to " STACKCHAN_SD_WRITE_HINT " a call.",
                write_req, write_opt);

    cJSON *delete_req = cJSON_CreateObject();
    cJSON_AddItemToObject(delete_req, "path", string_param(nullptr));
    add_command(commands, "sd.delete", "Delete a file or empty directory on the microSD card.", delete_req,
                nullptr);

    cJSON *show_req = cJSON_CreateObject();
    cJSON_AddItemToObject(show_req, "path", string_param(nullptr));
    cJSON *show_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(show_opt, "duration_s", stackchan_param("number", "default 10; 0 keeps it"));
    add_command(commands, "sd.show_image", "Show a JPEG from the microSD card on the screen.", show_req, show_opt);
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

typedef struct {
    int command;
    cJSON *params;
    noise_ctrl_session_generation_t generation;
    char *request_id;
} stackchan_sd_job_t;

static QueueHandle_t stackchan_sd_queue;

/* One worker, so card operations never overlap. */
static void stackchan_sd_task(void *arg) {
    (void)arg;
    for (;;) {
        stackchan_sd_job_t job;
        xQueueReceive(stackchan_sd_queue, &job, portMAX_DELAY);
        cJSON *result = job.command == STACKCHAN_SD_LIST ? stackchan_sd_list_result(job.params)
                      : job.command == STACKCHAN_SD_READ ? stackchan_sd_read_result(job.params)
                      : job.command == STACKCHAN_SD_WRITE ? stackchan_sd_write_result(job.params)
                      : job.command == STACKCHAN_SD_DELETE ? stackchan_sd_delete_result(job.params)
                                                           : stackchan_sd_show_image_result(job.params);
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
        if (q && xTaskCreatePinnedToCoreWithCaps(stackchan_sd_task, "stackchan_sd", 8192, nullptr, 4, nullptr,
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
    char *path;              /* null: the shutter sound */
    noise_ctrl_session_generation_t generation;
    char *request_id;        /* null: nobody to answer */
    bool now;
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
            stackchan_audio_play(stackchan_shutter_start, stackchan_shutter_end - stackchan_shutter_start, &info,
                                 &error);
        }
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
                                    const char *request_id, bool now) {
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
    stackchan_audio_enqueue(nullptr, 0, nullptr, true);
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
