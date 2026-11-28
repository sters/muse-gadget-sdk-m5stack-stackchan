/* Included by the SDK's main/noise_control.cpp (the SDK's esp32/docs/product-integration.md).
 *
 * A firmware built on this layer keeps these commands and adds its own: its
 * header defines PRODUCT_CONTROL_REGISTER_COMMANDS and PRODUCT_CONTROL_INVOKE
 * to its functions and then includes this one, its .inc includes
 * stackchan_control.inc, and its functions call stackchan_register_commands()
 * and stackchan_invoke() first. examples/my-stackchan does exactly that. */
#pragma once

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "stackchan_body.h"

static void stackchan_register_commands(cJSON *commands);
static bool stackchan_invoke(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                             const char *request_id);

#ifndef PRODUCT_CONTROL_REGISTER_COMMANDS
#define PRODUCT_CONTROL_REGISTER_COMMANDS stackchan_register_commands
#endif
#ifndef PRODUCT_CONTROL_INVOKE
#define PRODUCT_CONTROL_INVOKE stackchan_invoke
#endif
