/*
 * The CoreS3's own camera (GC0308, 320x240) as a JPEG: the BSP brings it up
 * through esp_video, and esp_new_jpeg encodes the frame in software, since
 * the S3 has no JPEG encoder. It blocks for a couple of seconds, so call it
 * from a task of your own.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One JPEG into *jpeg (free() it), or false and why in *error. Only one
 * capture runs at a time; another gets "camera busy". */
bool stackchan_camera_capture(uint8_t **jpeg, size_t *len, const char **error);

#ifdef __cplusplus
}
#endif
