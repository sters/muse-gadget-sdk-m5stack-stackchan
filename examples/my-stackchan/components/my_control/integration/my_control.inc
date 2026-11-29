#include "stackchan_control.inc"

static void my_register_commands(cJSON *commands) {
    stackchan_register_commands(commands);
    add_command(commands, "my.greet",
                "Greet the person in front of it: a nod and a few seconds of warm pulsing LEDs.",
                nullptr, nullptr);
}

static cJSON *my_greet(void) {
    stackchan_body_status_t st;
    stackchan_body_status(&st);
    if (!st.ready) {
        return stackchan_error("the body is still starting");
    }
    bool nodded = st.servos && stackchan_body_motion(stackchan_motion_find("nod"));
    bool lit = st.leds && stackchan_body_leds(STACKCHAN_SIDE_BOTH, 168, 90, 20, STACKCHAN_LED_PULSE, 4000);
    cJSON *payload;
    cJSON *result = stackchan_ok(&payload);
    cJSON_AddBoolToObject(payload, "nodded", nodded);
    cJSON_AddBoolToObject(payload, "lit", lit);
    return result;
}

static bool my_invoke(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                      const char *request_id) {
    if (stackchan_invoke(command, params, generation, request_id)) {
        return true;
    }
    if (!strcmp(command, "my.greet")) {
        stackchan_reply(generation, request_id, my_greet());
        return true;
    }
    return false;
}
