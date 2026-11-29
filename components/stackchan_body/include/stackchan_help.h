/*
 * What stackchan.help returns: each command's details, which link.register
 * has no room for (it's sent on every connect, within 8 KB).
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *topic;    /* a command name, or a group such as "sd" */
    const char *text;     /* Markdown */
} stackchan_help_t;

extern const stackchan_help_t STACKCHAN_HELP[];
extern const size_t STACKCHAN_HELP_COUNT;

/* The overview when topic is NULL or "", else the topic's entry, or NULL. */
const char *stackchan_help(const char *topic);

#ifdef __cplusplus
}
#endif
