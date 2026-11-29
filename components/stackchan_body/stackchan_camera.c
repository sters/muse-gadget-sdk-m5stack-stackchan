#include "stackchan_camera.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bsp/m5stack_core_s3.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_enc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "linux/videodev2.h"

static const char *TAG = "stackchan.camera";

#define WIDTH 320
#define HEIGHT 240
#define BUFFERS 2
#define SETTLE_US 1500000   /* auto exposure and white balance catch up */
#define GRAB_LIMIT_US (SETTLE_US + 3000000)
#define JPEG_QUALITY 80
#define JPEG_MAX_BYTES (150 * 1024)

static atomic_flag s_busy = ATOMIC_FLAG_INIT;
static bool s_started;

static const char *encode(const uint8_t *yuyv, size_t len, uint8_t **jpeg, size_t *jpeg_len)
{
    jpeg_enc_config_t cfg = DEFAULT_JPEG_ENC_CONFIG();
    cfg.width = WIDTH;
    cfg.height = HEIGHT;
    cfg.src_type = JPEG_PIXEL_FORMAT_YCbYCr;
    cfg.subsampling = JPEG_SUBSAMPLE_420;
    cfg.quality = JPEG_QUALITY;
    jpeg_enc_handle_t enc = NULL;
    if (jpeg_enc_open(&cfg, &enc) != JPEG_ERR_OK) {
        return "JPEG encoder failed to start";
    }
    uint8_t *out = heap_caps_malloc(JPEG_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int out_len = 0;
    const char *error = NULL;
    if (!out) {
        error = "camera memory allocation failed";
    } else if (jpeg_enc_process(enc, yuyv, (int)len, out, JPEG_MAX_BYTES, &out_len) != JPEG_ERR_OK || out_len <= 0) {
        error = "JPEG encoding failed";
    }
    jpeg_enc_close(enc);
    if (error) {
        free(out);
        return error;
    }
    *jpeg = out;
    *jpeg_len = (size_t)out_len;
    return NULL;
}

static const char *grab(uint8_t **jpeg, size_t *jpeg_len)
{
    if (!s_started) {
        const bsp_camera_cfg_t cfg = { 0 };
        esp_err_t err = bsp_camera_start(&cfg);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "camera start: %s", esp_err_to_name(err));
            return "no camera";
        }
        s_started = true;
    }
    int fd = open(ESP_VIDEO_DVP_DEVICE_NAME, O_RDONLY);
    if (fd < 0) {
        return "no camera";
    }
    const char *error = NULL;
    uint8_t *buf[BUFFERS] = { 0 };
    size_t buf_len[BUFFERS] = { 0 };
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    bool streaming = false;
    uint8_t *frame = NULL;
    size_t frame_len = 0;

    struct v4l2_format fmt = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .fmt.pix = { .width = WIDTH, .height = HEIGHT, .pixelformat = V4L2_PIX_FMT_YUYV },
    };
    struct v4l2_requestbuffers req = { .count = BUFFERS, .type = type, .memory = V4L2_MEMORY_MMAP };
    if (ioctl(fd, VIDIOC_S_FMT, &fmt) != 0 || fmt.fmt.pix.width != WIDTH || fmt.fmt.pix.height != HEIGHT ||
        fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        error = "camera doesn't offer 320x240 YUYV";
        goto out;
    }
    if (ioctl(fd, VIDIOC_REQBUFS, &req) != 0) {
        error = "camera memory allocation failed";
        goto out;
    }
    for (int i = 0; i < BUFFERS; i++) {
        struct v4l2_buffer b = { .type = type, .memory = V4L2_MEMORY_MMAP, .index = i };
        if (ioctl(fd, VIDIOC_QUERYBUF, &b) != 0) {
            error = "camera memory allocation failed";
            goto out;
        }
        buf[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
        buf_len[i] = b.length;
        if (!buf[i] || ioctl(fd, VIDIOC_QBUF, &b) != 0) {
            error = "camera memory allocation failed";
            goto out;
        }
    }
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) {
        /* ENOMEM is the DVP's DMA buffer: see CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE. */
        error = errno == ENOMEM ? "camera stream failed to start: out of internal memory"
                                : "camera stream failed to start";
        goto out;
    }
    streaming = true;

    /* Let exposure settle, then encode the first good frame after it. */
    int64_t start = esp_timer_get_time();
    error = "camera sent no frame";
    while (esp_timer_get_time() - start < GRAB_LIMIT_US) {
        struct v4l2_buffer b = { .type = type, .memory = V4L2_MEMORY_MMAP };
        if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) {
            break;
        }
        bool good = (b.flags & V4L2_BUF_FLAG_DONE) && b.index < BUFFERS && b.bytesused >= WIDTH * HEIGHT * 2 &&
                    b.bytesused <= buf_len[b.index];
        if (good && esp_timer_get_time() - start >= SETTLE_US) {
            /* Encoded after the stream stops: the encoder's work memory is
             * internal, and the stream's DMA buffer leaves too little of it. */
            /* 16-byte aligned: the encoder's fast path on the S3 needs it. */
            frame = heap_caps_aligned_alloc(16, b.bytesused, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (frame) {
                memcpy(frame, buf[b.index], b.bytesused);
                frame_len = b.bytesused;
                error = NULL;
            } else {
                error = "camera memory allocation failed";
            }
            ioctl(fd, VIDIOC_QBUF, &b);
            break;
        }
        if (ioctl(fd, VIDIOC_QBUF, &b) != 0) {
            break;
        }
    }

out:
    if (streaming) {
        ioctl(fd, VIDIOC_STREAMOFF, &type);
    }
    for (int i = 0; i < BUFFERS; i++) {
        if (buf[i]) {
            munmap(buf[i], buf_len[i]);
        }
    }
    close(fd);
    if (frame) {
        error = encode(frame, frame_len, jpeg, jpeg_len);
        free(frame);
    }
    return error;
}

bool stackchan_camera_capture(uint8_t **jpeg, size_t *len, const char **error)
{
    *jpeg = NULL;
    *len = 0;
    if (atomic_flag_test_and_set(&s_busy)) {
        *error = "camera busy";
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    *error = grab(jpeg, len);
    atomic_flag_clear(&s_busy);
    if (*error) {
        ESP_LOGW(TAG, "capture failed: %s", *error);
        return false;
    }
    ESP_LOGI(TAG, "captured %ux%u JPEG, %u bytes, in %lld ms", WIDTH, HEIGHT, (unsigned)*len,
             (esp_timer_get_time() - t0) / 1000);
    return true;
}
