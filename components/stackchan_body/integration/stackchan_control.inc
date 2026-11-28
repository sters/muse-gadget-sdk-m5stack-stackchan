/* Included by the SDK's main/noise_control.cpp after queue_result and the
 * JSON builders (the SDK's esp32/docs/product-integration.md). Every command here
 * only queues work for the body task or copies its state, so none blocks the
 * session. */
#pragma once

static cJSON *stackchan_param(const char *type, const char *description) {
    cJSON *param = cJSON_CreateObject();
    cJSON_AddStringToObject(param, "type", type);
    cJSON_AddStringToObject(param, "description", description);
    return param;
}

static void stackchan_register_commands(cJSON *commands) {
    /* Registration is the first thing a session does, so the body comes up
     * with the first connection. */
    stackchan_body_start();

    cJSON *look = cJSON_CreateObject();
    cJSON_AddItemToObject(look, "yaw", stackchan_param("number",
        "Degrees, -128 (its own left) to 128; 0 faces forward."));
    cJSON_AddItemToObject(look, "pitch", stackchan_param("number",
        "Degrees, 3 (down) to 87 (up); 15 is its resting tilt."));
    cJSON_AddItemToObject(look, "speed", stackchan_param("number",
        "Degrees a second, 10 to 360; 90 by default."));
    cJSON_AddItemToObject(look, "relax", stackchan_param("boolean",
        "true releases both servos instead of moving."));
    add_command(commands, "stackchan.look",
                "Turn the head to an absolute yaw and/or pitch, or relax it. Returns at once with the targets.",
                nullptr, look);

    char motion_desc[160];
    int used = snprintf(motion_desc, sizeof(motion_desc), "One of:");
    for (int i = 0; i < STACKCHAN_MOTION_COUNT && used > 0 && used < (int)sizeof(motion_desc); i++) {
        used += snprintf(motion_desc + used, sizeof(motion_desc) - used, "%s %s", i ? "," : "",
                         STACKCHAN_MOTIONS[i].name);
    }
    cJSON *motion_required = cJSON_CreateObject();
    cJSON_AddItemToObject(motion_required, "name", string_param(motion_desc));
    add_command(commands, "stackchan.motion",
                "Play a canned head motion (nod = yes, shake = no; each lasts 1-8 s). A look or another motion "
                "stops it.",
                motion_required, nullptr);

    cJSON *leds_required = cJSON_CreateObject();
    cJSON_AddItemToObject(leds_required, "red", stackchan_param("integer", "0 to 168."));
    cJSON_AddItemToObject(leds_required, "green", stackchan_param("integer", "0 to 168."));
    cJSON_AddItemToObject(leds_required, "blue", stackchan_param("integer", "0 to 168."));
    cJSON *leds_optional = cJSON_CreateObject();
    cJSON_AddItemToObject(leds_optional, "side", string_param("both (default), left or right."));
    cJSON_AddItemToObject(leds_optional, "effect", string_param(
        "solid (default), pulse (breathes), blink, or rainbow (cycles hues at that brightness)."));
    cJSON_AddItemToObject(leds_optional, "duration_s", stackchan_param("integer",
        "Go dark after this many seconds, up to 3600; 0 or absent keeps it on."));
    add_command(commands, "stackchan.leds",
                "Light the body's 12 RGB LEDs (6 a side). All 0 turns them off.",
                leds_required, leds_optional);

    add_command(commands, "stackchan.status",
                "The head's yaw and pitch, the motion playing, which body parts answered, and head touches: pats "
                "and strokes since boot, the last gesture and its age in seconds.",
                nullptr, nullptr);

    /* The SDK's own camera.capture is only built for its camera boards, so
     * the CoreS3 takes the same name and result shape. */
    add_command(commands, "camera.capture",
                "Capture one still 320x240 JPEG frame from the camera in the face, above the screen. "
                "The frame is returned as base64 only when this command is explicitly invoked.",
                nullptr, nullptr);
    cJSON_AddNumberToObject(cJSON_GetObjectItem(commands, "camera.capture"), "timeout_ms", 30000);
}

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
} stackchan_camera_job_t;

static void stackchan_camera_task(void *arg) {
    stackchan_camera_job_t *job = (stackchan_camera_job_t *)arg;
    uint8_t *jpeg = nullptr;
    size_t len = 0;
    const char *error = nullptr;
    bool ok = stackchan_camera_capture(&jpeg, &len, &error);
    if (ok && !stackchan_camera_output_ok()) {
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
    queue_result(job->generation, job->request_id, result);
    free(job->request_id);
    free(job);
    vTaskDelete(nullptr);
}

/* True when the job owns the reply; false means reply with the error now. */
static bool stackchan_camera_start(noise_ctrl_session_generation_t generation, const char *request_id) {
    if (!stackchan_camera_output_ok()) return false;
    stackchan_camera_job_t *job = (stackchan_camera_job_t *)calloc(1, sizeof(*job));
    if (!job || !(job->request_id = strdup(request_id))) {
        free(job);
        return false;
    }
    job->generation = generation;
    if (xTaskCreate(stackchan_camera_task, "camera_capture", 8192, job, 4, nullptr) != pdPASS) {
        free(job->request_id);
        free(job);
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

static bool stackchan_invoke(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                             const char *request_id) {
    cJSON *result;
    if (!strcmp(command, "stackchan.look")) result = stackchan_look(params);
    else if (!strcmp(command, "stackchan.motion")) result = stackchan_motion(params);
    else if (!strcmp(command, "stackchan.leds")) result = stackchan_leds(params);
    else if (!strcmp(command, "stackchan.status")) result = stackchan_status_result();
    else if (!strcmp(command, "camera.capture")) {
        if (stackchan_camera_start(generation, request_id)) return true;
        result = stackchan_error(stackchan_camera_output_ok() ? "can't start the capture"
                                                              : "camera output needs this connection's token proof");
    }
    else return false;
    queue_result(generation, request_id, result);
    return true;
}
