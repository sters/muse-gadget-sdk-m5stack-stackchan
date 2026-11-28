#pragma once

static void my_register_commands(cJSON *commands);
static bool my_invoke(const char *command, cJSON *params, noise_ctrl_session_generation_t generation,
                      const char *request_id);

/* Before the include, so the StackChan layer leaves these to us. */
#define PRODUCT_CONTROL_REGISTER_COMMANDS my_register_commands
#define PRODUCT_CONTROL_INVOKE my_invoke
#include "stackchan_control.h"
