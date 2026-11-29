/* Registration only, apart so the host tests build it too
 * (tests/test_stackchan_proto.py): it needs cJSON, add_command and
 * string_param. */
#pragma once

/* An inbound frame holds about 12 KB, so a write's data stays near this. */
#define STACKCHAN_SD_WRITE_HINT "8 KB"

static void stackchan_add_sd_commands(cJSON *commands);

/* description may be null: link.register is sent on every connect within
 * 8 KB, so the details live in stackchan.help and descriptions stay short. */
static cJSON *stackchan_param(const char *type, const char *description) {
    cJSON *param = cJSON_CreateObject();
    cJSON_AddStringToObject(param, "type", type);
    if (description) cJSON_AddStringToObject(param, "description", description);
    return param;
}

static void stackchan_add_commands(cJSON *commands) {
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

    cJSON *motion_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(motion_opt, "name", string_param("nod, shake, happy, look_around, panic, robot"));
    cJSON_AddItemToObject(motion_opt, "frames", stackchan_param("array", "your own: [{yaw, pitch, speed, hold_ms}]"));
    cJSON_AddItemToObject(motion_opt, "path", string_param("a motion file on the card"));
    cJSON_AddItemToObject(motion_opt, "repeat", stackchan_param("integer", nullptr));
    add_command(commands, "stackchan.motion", "Play a canned head motion, or one of your own.", nullptr, motion_opt);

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

    stackchan_add_sd_commands(commands);

    cJSON *play_req = cJSON_CreateObject();
    cJSON_AddItemToObject(play_req, "path", string_param("A sound file on the microSD card"));
    cJSON *play_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(play_opt, "now", stackchan_param("boolean", "play before you speak"));
    add_command(commands, "audio.play", "Play a sound file (WAV, MP3, Ogg Opus/Vorbis, FLAC, AAC) on the speaker.",
                play_req, play_opt);
    /* now waits for the sound: up to 60 s, after the file loads. */
    cJSON_AddNumberToObject(cJSON_GetObjectItem(commands, "audio.play"), "timeout_ms", 90000);
    add_command(commands, "audio.stop", "Stop the sound audio.play is playing.", nullptr, nullptr);

    cJSON *timeline_opt = cJSON_CreateObject();
    cJSON_AddItemToObject(timeline_opt, "steps", stackchan_param("array", "[{at: seconds, do: a command, its params}]"));
    cJSON_AddItemToObject(timeline_opt, "path", string_param("a JSON file of steps on the card"));
    cJSON_AddItemToObject(timeline_opt, "start", string_param("after_reply (default) or now"));
    add_command(commands, "timeline.play", "Run pictures, sounds, head moves and LEDs at set times.", nullptr,
                timeline_opt);
    /* start now answers at the end: up to 120 s of steps, then a sound's 60. */
    cJSON_AddNumberToObject(cJSON_GetObjectItem(commands, "timeline.play"), "timeout_ms", 200000);
    add_command(commands, "timeline.stop", "Stop the timeline that's running.", nullptr, nullptr);
}

static void stackchan_add_sd_commands(cJSON *commands) {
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

    cJSON *fetch_req = cJSON_CreateObject();
    cJSON_AddItemToObject(fetch_req, "vm_path", string_param("on your VM, e.g. workspace/cat.jpg"));
    cJSON_AddItemToObject(fetch_req, "path", string_param("on the card"));
    add_command(commands, "sd.fetch", "Copy a file from your VM onto the microSD card, much faster than sd.write.",
                fetch_req, nullptr);
    cJSON_AddNumberToObject(cJSON_GetObjectItem(commands, "sd.fetch"), "timeout_ms", 300000);
}
