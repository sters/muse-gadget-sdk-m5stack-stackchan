#include "stackchan_image.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "stackchan_proto.h"

static const char *TAG = "stackchan_image";

bool stackchan_image_decode_jpeg(const uint8_t *data, size_t len, int max_w, int max_h, stackchan_image_t *out,
                                 const char **error)
{
    memset(out, 0, sizeof(*out));
    if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) {
        *error = "not a JPEG file";
        return false;
    }
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_BE;
    jpeg_dec_handle_t dec = NULL;
    jpeg_dec_header_info_t head = { 0 };
    jpeg_dec_io_t io = { .inbuf = (uint8_t *)data, .inbuf_len = (int)len };
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) {
        *error = "the JPEG decoder failed to start";
        return false;
    }
    bool ok = false;
    if (jpeg_dec_parse_header(dec, &io, &head) != JPEG_ERR_OK || !head.width || !head.height) {
        /* Progressive, or a colour sampling it lacks (all three components
         * 1x2, say): what a PC opens, this decoder may not. */
        *error = "this JPEG's encoding isn't supported (progressive, or an unusual colour sampling): save it "
                 "again as a plain baseline JPEG, 4:2:0, ideally 320x240";
        goto done;
    }
    out->src_width = head.width;
    out->src_height = head.height;
    int w = head.width, h = head.height;
    if (!stackchan_image_fit(head.width, head.height, max_w, max_h, &w, &h)) {
        *error = "the picture is more than 8 times the screen's size: shrink it first";
        goto done;
    }
    if (w != head.width || h != head.height) {
        /* Reopened: the scale is part of the configuration. */
        jpeg_dec_close(dec);
        dec = NULL;
        cfg.scale.width = (uint16_t)w;
        cfg.scale.height = (uint16_t)h;
        io = (jpeg_dec_io_t){ .inbuf = (uint8_t *)data, .inbuf_len = (int)len };
        if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK || jpeg_dec_parse_header(dec, &io, &head) != JPEG_ERR_OK) {
            *error = "the JPEG decoder failed to start";
            goto done;
        }
    }
    int need = 0;
    if (jpeg_dec_get_outbuf_len(dec, &need) != JPEG_ERR_OK || need < w * h * 2) {
        *error = "the JPEG decoder failed to start";
        goto done;
    }
    /* 16-byte aligned, as the decoder's fast path on the S3 needs. */
    out->pixels = heap_caps_aligned_alloc(16, (size_t)need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out->pixels) {
        *error = "out of memory for the picture";
        goto done;
    }
    io.outbuf = (uint8_t *)out->pixels;
    if (jpeg_dec_process(dec, &io) != JPEG_ERR_OK) {
        *error = "the JPEG didn't decode";
        free(out->pixels);
        out->pixels = NULL;
        goto done;
    }
    out->width = w;
    out->height = h;
    ok = true;
    ESP_LOGI(TAG, "JPEG %dx%d shown at %dx%d", out->src_width, out->src_height, w, h);
done:
    if (dec) {
        jpeg_dec_close(dec);
    }
    return ok;
}
