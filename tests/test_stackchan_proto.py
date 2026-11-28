"""Host checks for the StackChan body's wire formats and conversions."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent / "components" / "stackchan_body"
EXAMPLE = HERE.parent / "examples" / "my-stackchan"

HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "stackchan_proto.h"

static void test_scs_packets(void)
{
    /* WritePos(1, 460, 20, 0) as FTServo's SCSCL sends it. */
    const uint8_t params[7] = { SCS_REG_GOAL_POSITION, 0x01, 0xCC, 0x00, 0x14, 0x00, 0x00 };
    uint8_t pkt[SCS_PACKET_MAX];
    size_t n = scs_build(pkt, 1, SCS_INST_WRITE, params, sizeof(params));
    const uint8_t want[] = { 0xFF, 0xFF, 0x01, 0x09, 0x03, 0x2A, 0x01, 0xCC, 0x00, 0x14, 0x00, 0x00, 0xE7 };
    assert(n == sizeof(want) && memcmp(pkt, want, n) == 0);

    uint8_t too_many[SCS_PACKET_MAX] = { 0 };
    assert(scs_build(pkt, 1, SCS_INST_WRITE, too_many, sizeof(too_many)) == 0);

    /* A status packet with a two-byte position (0x01CC). */
    uint8_t status[] = { 0xFF, 0xFF, 0x02, 0x04, 0x00, 0x01, 0xCC, 0x00 };
    status[7] = (uint8_t)~(0x02 + 0x04 + 0x00 + 0x01 + 0xCC);
    assert(scs_parse_status(status, sizeof(status), 2, 2) == 0);
    assert(scs_parse_status(status, sizeof(status), 1, 2) == -1);   /* another servo */
    assert(scs_parse_status(status, sizeof(status), 2, 1) == -1);   /* wrong length */
    status[6] ^= 1;
    assert(scs_parse_status(status, sizeof(status), 2, 2) == -1);   /* checksum */

    uint8_t ack[] = { 0xFF, 0xFF, 0x01, 0x02, 0x20, 0x00 };
    ack[5] = (uint8_t)~(0x01 + 0x02 + 0x20);
    assert(scs_parse_status(ack, sizeof(ack), 1, 0) == 0x20);        /* the servo's error byte */
}

static void test_angles(void)
{
    /* hal_servo.cpp: raw = zero + tenths * 16 / 50. */
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, 0) == 460);
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, 128) == 460 + 410);
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, -128) == 460 - 410);
    assert(stackchan_deg_to_raw(&STACKCHAN_YAW, 500) == 460 + 410);
    assert(stackchan_deg_to_raw(&STACKCHAN_PITCH, 0) == 620 + 10);   /* clamped to 3 */
    assert(stackchan_deg_to_raw(&STACKCHAN_PITCH, 90) == 620 + 278); /* clamped to 87 */
    assert(stackchan_deg_to_raw(&STACKCHAN_PITCH, NAN) == 630);
    assert(fabsf(stackchan_raw_to_deg(&STACKCHAN_PITCH, 668) - 15.0f) < 1e-4f);
    for (int raw = 0; raw <= 1000; raw += 7) {
        float deg = stackchan_raw_to_deg(&STACKCHAN_YAW, raw);
        if (deg >= -128 && deg <= 128) assert(stackchan_deg_to_raw(&STACKCHAN_YAW, deg) == raw);
    }
    assert(stackchan_step_toward(0, 10, 3) == 3);
    assert(stackchan_step_toward(0, -10, 3) == -3);
    assert(stackchan_step_toward(9, 10, 3) == 10);
}

static void test_motions(void)
{
    assert(stackchan_motion_find("nod") && stackchan_motion_find("shake"));
    assert(!stackchan_motion_find("moonwalk") && !stackchan_motion_find(NULL));
    for (int i = 0; i < STACKCHAN_MOTION_COUNT; i++) {
        const stackchan_motion_t *m = &STACKCHAN_MOTIONS[i];
        assert(m->n_frames > 0);
        uint32_t total = 0;
        for (int f = 0; f < m->n_frames; f++) {
            const stackchan_keyframe_t *k = &m->frames[f];
            assert(k->speed >= 10 && k->speed <= 360 && k->hold_ms > 0);
            assert(isnan(k->yaw) || (k->yaw >= STACKCHAN_YAW.min_deg && k->yaw <= STACKCHAN_YAW.max_deg));
            assert(isnan(k->pitch) || (k->pitch >= STACKCHAN_PITCH.min_deg && k->pitch <= STACKCHAN_PITCH.max_deg));
            total += k->hold_ms;
        }
        assert(total >= 1000 && total <= 8000);   /* what stackchan.motion promises */
    }
}

static void test_leds(void)
{
    assert(stackchan_rgb565(0xFF, 0xFF, 0xFF) == 0xFFFF);
    assert(stackchan_rgb565(0xF8, 0, 0) == 0xF800);
    assert(stackchan_rgb565(0, 0xFC, 0) == 0x07E0);
    assert(stackchan_led_effect_find("rainbow") == STACKCHAN_LED_RAINBOW);
    assert(stackchan_led_effect_find("strobe") == -1);

    const uint8_t base[3] = { 160, 80, 0 };
    uint8_t out[3];
    stackchan_led_effect_color(STACKCHAN_LED_SOLID, base, 12345, out);
    assert(memcmp(out, base, 3) == 0);
    stackchan_led_effect_color(STACKCHAN_LED_BLINK, base, 100, out);
    assert(memcmp(out, base, 3) == 0);
    stackchan_led_effect_color(STACKCHAN_LED_BLINK, base, 600, out);
    assert(out[0] == 0 && out[1] == 0 && out[2] == 0);
    stackchan_led_effect_color(STACKCHAN_LED_PULSE, base, 0, out);
    assert(out[0] == 16);                     /* 10% at the start of a breath */
    stackchan_led_effect_color(STACKCHAN_LED_PULSE, base, 1000, out);
    assert(out[0] == 160 && out[1] == 80);    /* full halfway */
    for (uint32_t t = 0; t < 3000; t += 37) {
        stackchan_led_effect_color(STACKCHAN_LED_RAINBOW, base, t, out);
        int hi = out[0] > out[1] ? out[0] : out[1];
        hi = hi > out[2] ? hi : out[2];
        assert(hi == 160);                    /* never brighter than asked */
    }
}

static stackchan_gesture_t feed(stackchan_touch_tracker_t *t, uint8_t output)
{
    uint8_t zones[3];
    stackchan_touch_zones(output, zones);
    return stackchan_touch_update(t, zones);
}

static void test_touch(void)
{
    uint8_t zones[3];
    stackchan_touch_zones(0x39, zones);   /* 0b00111001: 1, 2, 3 */
    assert(zones[0] == 1 && zones[1] == 2 && zones[2] == 3);

    stackchan_touch_tracker_t t;
    stackchan_touch_reset(&t);
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_NONE);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_PRESS);           /* zone 0 */
    assert(feed(&t, 0x01) == STACKCHAN_GESTURE_NONE);            /* lighter, same place */
    assert(feed(&t, 0x07) == STACKCHAN_GESTURE_NONE);            /* zones 0 and 1: delta 25 */
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_RELEASE);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_PRESS);
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_SWIPE_FORWARD);   /* zone 2 */
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_NONE);
    assert(feed(&t, 0x00) == STACKCHAN_GESTURE_RELEASE);
    assert(feed(&t, 0x30) == STACKCHAN_GESTURE_PRESS);
    assert(feed(&t, 0x03) == STACKCHAN_GESTURE_SWIPE_BACKWARD);
    assert(!strcmp(stackchan_gesture_name(STACKCHAN_GESTURE_SWIPE_BACKWARD), "swipe_backward"));
}

int main(void)
{
    test_scs_packets();
    test_angles();
    test_motions();
    test_leds();
    test_touch();
    puts("stackchan proto passed");
    return 0;
}
'''


def compiler():
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    return cc


class StackchanProtoTest(unittest.TestCase):
    def test_proto(self):
        cc = compiler()
        if not cc:
            self.skipTest("no C compiler (set CC)")
        with tempfile.TemporaryDirectory() as name:
            src = Path(name) / "harness.c"
            exe = Path(name) / "harness"
            src.write_text(HARNESS)
            build = subprocess.run(
                [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_DEFAULT_SOURCE", "-fsanitize=address,undefined",
                 "-I", str(COMPONENT / "include"), str(src), str(COMPONENT / "stackchan_proto.c"), "-lm",
                 "-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("stackchan proto passed", ran.stdout)

    def test_guides_fit(self):
        for guide in (HERE.parent / "guide.md", EXAMPLE / "guide.md"):
            self.assertLessEqual(len(guide.read_bytes()), 4096, guide)

    def test_commands_advertised_and_dispatched(self):
        inc = (COMPONENT / "integration" / "stackchan_control.inc").read_text()
        for command in ("stackchan.look", "stackchan.motion", "stackchan.leds", "stackchan.status"):
            self.assertEqual(inc.count(f'"{command}"'), 2, command)   # add_command and the dispatch
        mine = (EXAMPLE / "components" / "my_control" / "integration" / "my_control.inc").read_text()
        self.assertEqual(mine.count('"my.greet"'), 2)


class LayeringTest(unittest.TestCase):
    """A firmware on this layer keeps stackchan's commands and adds its own."""

    def test_layer_leaves_the_hooks_to_a_firmware_on_top(self):
        header = (COMPONENT / "integration" / "stackchan_control.h").read_text()
        for macro in ("PRODUCT_CONTROL_REGISTER_COMMANDS", "PRODUCT_CONTROL_INVOKE"):
            self.assertIn(f"#ifndef {macro}", header)

    def test_example_defines_its_hooks_first_and_chains_to_stackchan(self):
        integration = EXAMPLE / "components" / "my_control" / "integration"
        header = (integration / "my_control.h").read_text()
        self.assertLess(header.index("#define PRODUCT_CONTROL_INVOKE"), header.index('#include "stackchan_control.h"'))
        inc = (integration / "my_control.inc").read_text()
        self.assertTrue(inc.lstrip().startswith('#include "stackchan_control.inc"'))
        self.assertIn("stackchan_register_commands(commands);", inc)
        self.assertIn("if (stackchan_invoke(command, params, generation, request_id))", inc)
        cmake = (EXAMPLE / "components" / "my_control" / "CMakeLists.txt").read_text()
        self.assertIn("REQUIRES stackchan_body", cmake)

    def test_overlays_stack_sdk_then_layer_then_firmware(self):
        cmake = (HERE.parent / "stackchan.cmake").read_text()
        cmake = cmake[cmake.index("set(SDKCONFIG_DEFAULTS"):]
        order =["sdkconfig.defaults", "devices/sdkconfig.muse\"", "sdkconfig.muse-m5stack-cores3",
                 "sdkconfig.stackchan\"", "${_stackchan_paths}", "${STACKCHAN_OVERLAYS}"]
        positions = [cmake.index(item) for item in order]
        self.assertEqual(positions, sorted(positions))
        example = (EXAMPLE / "CMakeLists.txt").read_text()
        self.assertLess(example.index("STACKCHAN_OVERLAYS"), example.index("include("))
        self.assertLess(example.index("PRODUCT_CONTROL_COMPONENT"), example.index("include("))


if __name__ == "__main__":
    unittest.main()
