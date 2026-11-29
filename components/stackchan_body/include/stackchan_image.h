#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t *pixels;   /* RGB565, high byte first, in PSRAM: free() it */
    int width, height;  /* of pixels */
    int src_width, src_height;
} stackchan_image_t;

/* Decodes a baseline JPEG to fit in max_w x max_h, shrunk (never grown) with
 * its proportions kept. False with *error when it can't. */
bool stackchan_image_decode_jpeg(const uint8_t *data, size_t len, int max_w, int max_h, stackchan_image_t *out,
                                 const char **error);

#ifdef __cplusplus
}
#endif
