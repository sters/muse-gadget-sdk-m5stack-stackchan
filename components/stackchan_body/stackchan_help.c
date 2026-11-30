#include "stackchan_help.h"

#include <string.h>

static const char OVERVIEW[] =
    "# StackChan commands\n"
    "Call stackchan.help with a topic for its details.\n"
    "- stackchan.look: turn the head to a yaw and pitch, or relax it\n"
    "- stackchan.motion: canned head motions (nod, shake, ...)\n"
    "- stackchan.leds: the body's 12 RGB LEDs\n"
    "- stackchan.status: head position, body parts, head pats\n"
    "- camera.capture: a photo from the face's camera\n"
    "- sd.list, sd.read, sd.write, sd.delete: files on the microSD card (topic \"sd\" for all four)\n"
    "- sd.fetch: copy a file from your VM onto the card, fast (use it, not sd.write, for pictures and sounds)\n"
    "- sd.show_image: show a JPEG from the microSD card on the screen\n"
    "- audio.play, audio.stop: play a sound file from the microSD card on the speaker\n"
    "- timeline.play, timeline.stop: a show of pictures, sounds, head moves and LEDs at set times\n";

#define SD_PATHS \
    "Paths are from the card's root, e.g. notes/today.txt; \"\" or \"/\" is the root. Names are ASCII " \
    "(no Japanese file names); no \"..\", \".\" parts or backslashes; at most 128 characters. Errors say " \
    "what's wrong, e.g. \"no such file or directory\", \"no SD card, or it isn't FAT formatted\".\n"

#define SD_LIST \
    "## sd.list\n" \
    "path (optional, default the root), space (optional boolean).\n" \
    "Returns entries: [{name, dir, size}] (no size for directories), up to 64; more is true when the " \
    "directory has others. space: true adds total_bytes and free_bytes, which can take seconds on a " \
    "large card.\n"

#define SD_READ \
    "## sd.read\n" \
    "path (required), offset (bytes, default 0), length (1..8192, default 8192), encoding (text or " \
    "base64, default base64).\n" \
    "Returns text or data_base64, length (bytes read), size (the whole file's), eof. For a larger file, " \
    "read again with offset + length until eof. text needs UTF-8: binary data fails, so use base64; a " \
    "chunk that would end inside a character stops before it, so use the returned length for the next " \
    "offset.\n"

#define SD_WRITE \
    "## sd.write\n" \
    "path (required), text or data_base64 (exactly one), append (default false: replace the file).\n" \
    "Creates the file and any missing directories. Send at most about 8 KB per call (the message limit): " \
    "write a larger file as a first call, then calls with append: true. Returns written (bytes) and size " \
    "(the file's size after). For anything but a short text, use sd.fetch instead: it's far faster, and " \
    "base64 you write out by hand can go wrong without changing its length, so a matching size doesn't " \
    "prove a binary file arrived intact.\n"

#define SD_FETCH \
    "## sd.fetch\n" \
    "vm_path (required): a file on your VM, relative to its home folder, e.g. workspace/cat.jpg. path " \
    "(required): where it goes on the card; an existing file is replaced, missing directories made.\n" \
    "The device downloads it over its own connection, so its bytes don't pass through your words as " \
    "sd.write's do: save a picture, a sound or a long timeline on your VM (make it, download it, write " \
    "it), then fetch it. Up to 16 MB. Returns path, bytes and seconds. Fails with \"no such file on your " \
    "VM\" for a wrong vm_path; a download cut short leaves no file.\n"

#define SD_DELETE \
    "## sd.delete\n" \
    "path (required). Deletes a file, or a directory that is empty; not the root.\n"

#define SD_SHOW_IMAGE \
    "## sd.show_image\n" \
    "path (required): a baseline JPEG on the card, up to 2 MB (not progressive, not PNG; one with an " \
    "unusual colour sampling fails too). duration_s (0..3600, default 10; 0 keeps it up).\n" \
    "The screen is only 320x240, so a bigger picture shows no more detail: it just takes longer to " \
    "fetch, read and decode. Before putting a picture on the card, shrink it on your VM to fit 320x240 " \
    "and save it as a baseline 4:2:0 JPEG, quality about 75 (a few tens of KB at most). " \
    "A smaller picture is shown as it is, " \
    "centered on black; a larger one is shrunk to fit, down to 1/8 of its size, so one more than 8 times " \
    "the screen fails. It covers the face until the time is up, a tap, a talk or display.show_animation. " \
    "Returns width and height (the file's), shown_width and shown_height. It doesn't wait for your " \
    "voice, so it shows as you speak, and audio.play's sound and the head can move with it.\n"

const stackchan_help_t STACKCHAN_HELP[] = {
    { "stackchan.look",
      "## stackchan.look\n"
      "yaw (-128..128 degrees, negative is the robot's own left, 0 faces forward), pitch (3..87, 87 looks up, "
      "15 is its resting tilt), speed (10..360 degrees a second, default 90), relax (true releases the servos "
      "instead of moving). Give yaw, pitch or both; the other stays where it's heading.\n"
      "Returns at once with the targets; the head gets there at that speed. A look stops a canned motion. "
      "Stay within 45 degrees of center unless asked to look further. relax lets the head be moved by hand "
      "and saves power; the next look takes over from wherever the head is.\n" },
    { "stackchan.motion",
      "## stackchan.motion\n"
      "name (required): nod (yes, about 2 s), shake (no, 2 s), happy (sways, 4 s), look_around (8 s), "
      "panic (quick shakes, 1 s), robot (stiff turns, 3 s).\n"
      "Returns the motion and its duration_s at once. A look or another motion stops it. Each ends at yaw 0 "
      "and pitch 15, except shake, which keeps the pitch it started with.\n"
      "Your own motion, instead of name: frames, up to 64 of {yaw, pitch, speed, hold_ms}, or path, a JSON "
      "file on the card holding that array (or {\"frames\": [...], \"repeat\": n}); repeat (1..20, default 1) "
      "plays it that many times. Each frame heads for its yaw and pitch (leave one out to keep that axis) "
      "at speed degrees a second (10..360, default 90), and the next frame starts hold_ms (required, "
      "0..10000) later: give a frame long enough to get there, angle over speed. Up to 120 s in all. "
      "Example, a happy wiggle: [{\"yaw\": 20, \"pitch\": 30, \"speed\": 200, \"hold_ms\": 250}, {\"yaw\": "
      "-20, \"speed\": 200, \"hold_ms\": 250}, {\"yaw\": 0, \"pitch\": 15, \"speed\": 120, \"hold_ms\": "
      "300}] with repeat 3. Save one you like with sd.write to call it again by path; timeline.play takes "
      "the same frames in a stackchan.motion step.\n" },
    { "stackchan.leds",
      "## stackchan.leds\n"
      "red, green, blue (required, 0..168 each; all 0 turns them off), side (both, left or right; default "
      "both: 6 LEDs a side), effect (solid, pulse: breathes every 2 s, blink: every second, rainbow: cycles "
      "the hues every 3 s at that brightness), duration_s (0..3600; 0 or absent keeps it on, otherwise that "
      "side goes dark after).\n"
      "The LEDs are the robot's own, for mood or a signal; they aren't room lights. A stroke on the head glows "
      "pink for 3 s over whatever is set, then it comes back.\n" },
    { "stackchan.status",
      "## stackchan.status\n"
      "No parameters. Returns ready, parts (servos, leds, head_touch: whether each answered at start-up), "
      "head (yaw, pitch, target_yaw, target_pitch, torque, motion), and head_touch (pats and strokes since "
      "boot, touched_now, zones: the three zones' strengths 0..3, last_gesture: press, release, "
      "swipe_forward or swipe_backward, and last_gesture_age_s).\n"
      "A stroke along the head is answered on the device itself (a wiggle and a pink glow); a touch alone "
      "isn't. The counts tell you it happened. Touches don't count while the head moves: the sensor "
      "misreads then.\n" },
    { "camera.capture",
      "## camera.capture\n"
      "No parameters. Takes one 320x240 JPEG from the camera in the face, above the screen, in about 2 s, "
      "and returns it as format jpeg-base64 in data_base64. It sees what the robot faces: turn the head "
      "with stackchan.look first to aim it. Only one capture runs at a time (\"camera busy\"). A shutter "
      "sound plays as it's taken, unless the speaker is in use.\n" },
    { "audio.play",
      "## audio.play\n"
      "path (required): a sound file on the microSD card, as the sd.* commands take it, up to 2 MB: WAV, "
      "MP3, Ogg Opus (.opus/.ogg), Ogg Vorbis, FLAC, AAC (ADTS) or M4A, any sample rate, mono or stereo "
      "(mixed down; the speaker is mono 16 kHz). The format comes from the file's contents, not its name.\n"
      "Muse's voice shares the speaker, so the sound plays after your reply, when the turn ends, at most "
      "60 s of it. It returns at once with queued: true and the format, before anything is heard: say it's "
      "coming, not that it played. now: true plays it at once instead and returns when it's over "
      "(played_s, stopped_early): call it before you say anything, as it fails while your voice is "
      "playing. It stops early when the user starts talking. One sound at a time; audio.stop ends it. To "
      "put a file on the card, use sd.write.\n" },
    { "audio.stop",
      "## audio.stop\n"
      "No parameters. Stops what audio.play is playing, or a sound waiting for the turn to end. stopped "
      "says whether there was one.\n" },
    { "timeline.play",
      "## timeline.play\n"
      "A show: commands run at set times, so a picture, a sound, the head and the LEDs move together. "
      "steps (an array) or path (a JSON file on the card holding the array, or {\"steps\": [...]}), and "
      "start (after_reply, the default, or now).\n"
      "Each step is {\"at\": seconds from the start (0..120), \"do\": a command, then that command's own "
      "parameters}. do is stackchan.look, stackchan.motion, stackchan.leds, sd.show_image, audio.play or "
      "audio.stop. Up to 200 steps; their order doesn't matter. Example: [{\"at\": 0, \"do\": "
      "\"sd.show_image\", \"path\": \"pictures/cat.jpg\", \"duration_s\": 6}, {\"at\": 0, \"do\": "
      "\"audio.play\", \"path\": \"sounds/meow.opus\"}, {\"at\": 1.5, \"do\": \"stackchan.look\", \"yaw\": 40, "
      "\"speed\": 120}, {\"at\": 3, \"do\": \"stackchan.look\", \"yaw\": -40}, {\"at\": 5, \"do\": "
      "\"stackchan.look\", \"yaw\": 0, \"pitch\": 15}].\n"
      "The pictures and sounds (up to 1.5 MB together) are read before it starts, so they must be on the "
      "card already: check with sd.list. A missing file or a bad step fails the whole call, naming the "
      "step. start after_reply returns at once (queued: true) and runs it when your reply is over. "
      "start now runs it at once and returns when it's over, its last sound included (ran, elapsed_s, "
      "stopped_early, errors: steps that failed as they ran): call it before you say anything, as its "
      "sounds can't play over your voice. It stops when the user starts talking or on timeline.stop, "
      "and then puts things back: its sound and picture end, its LEDs go dark and the head returns to "
      "yaw 0, pitch 15. A sound in a step stops the one before it. One timeline at a time.\n" },
    { "timeline.stop",
      "## timeline.stop\n"
      "No parameters. Stops the running timeline, or one waiting for your reply to end, and puts its "
      "sound, picture, LEDs and head back. stopped says whether there was one.\n" },
    { "sd", "# microSD card\n" SD_PATHS SD_LIST SD_READ SD_WRITE SD_FETCH SD_DELETE
            "To show a picture from the card, see topic sd.show_image.\n" },
    { "sd.list", SD_LIST SD_PATHS },
    { "sd.read", SD_READ SD_PATHS },
    { "sd.write", SD_WRITE SD_PATHS },
    { "sd.delete", SD_DELETE SD_PATHS },
    { "sd.show_image", SD_SHOW_IMAGE SD_PATHS },
    { "sd.fetch", SD_FETCH SD_PATHS },
};

const size_t STACKCHAN_HELP_COUNT = sizeof(STACKCHAN_HELP) / sizeof(STACKCHAN_HELP[0]);

const char *stackchan_help(const char *topic)
{
    if (!topic || !*topic) {
        return OVERVIEW;
    }
    for (size_t i = 0; i < STACKCHAN_HELP_COUNT; i++) {
        if (strcmp(STACKCHAN_HELP[i].topic, topic) == 0) {
            return STACKCHAN_HELP[i].text;
        }
    }
    return NULL;
}
