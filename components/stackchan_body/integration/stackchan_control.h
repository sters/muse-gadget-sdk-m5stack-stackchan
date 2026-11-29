/* Included by the SDK's main/noise_control.cpp (the SDK's esp32/docs/product-integration.md).
 *
 * A firmware built on this layer keeps these commands and adds its own: its
 * header defines PRODUCT_CONTROL_REGISTER_COMMANDS and PRODUCT_CONTROL_INVOKE
 * to its functions and then includes this one, its .inc includes
 * stackchan_control.inc, and its functions call stackchan_register_commands()
 * and stackchan_invoke() first. examples/my-stackchan does exactly that. */
#pragma once

#include <math.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
/* These have no extern "C" of their own. */
extern "C" {
#include "muse_audio.h"
#include "muse_ui.h"
#include "muse_voice.h"
}
#include "muse_state.h"
#include "stackchan_audio.h"
#include "stackchan_body.h"
#include "stackchan_camera.h"
#include "stackchan_help.h"
#include "stackchan_image.h"
#include "stackchan_sd.h"
#if CONFIG_MUSE_GADGET_BLE_SESSION
#include "mg_ble.h"
#endif

/* muse_wakeword_glue.h doesn't compile as C++ with the wake word off. */
#if CONFIG_MUSE_WAKEWORD_ENABLE
extern "C" void muse_wakeword_set_playback(bool on);
#define stackchan_wake_playback(on) muse_wakeword_set_playback(on)
#else
#define stackchan_wake_playback(on) ((void)0)
#endif

static void stackchan_register_commands(cJSON *commands);
static bool stackchan_invoke(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                             const char *request_id);

#ifndef PRODUCT_CONTROL_REGISTER_COMMANDS
#define PRODUCT_CONTROL_REGISTER_COMMANDS stackchan_register_commands
#endif
/* The SDK calls the one hook; it becomes a wrapper that measures what the
 * firmware's hook (or this layer's) adds to link.register. */
static void (*const stackchan_firmware_register)(cJSON *commands) = PRODUCT_CONTROL_REGISTER_COMMANDS;
static void stackchan_register_measured(cJSON *commands);
#undef PRODUCT_CONTROL_REGISTER_COMMANDS
#define PRODUCT_CONTROL_REGISTER_COMMANDS stackchan_register_measured
#ifndef PRODUCT_CONTROL_INVOKE
#define PRODUCT_CONTROL_INVOKE stackchan_invoke
#endif
