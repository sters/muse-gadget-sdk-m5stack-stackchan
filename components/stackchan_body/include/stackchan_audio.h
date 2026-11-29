/*
 * Decodes a whole audio file held in memory (WAV, MP3, Ogg Opus or Vorbis,
 * FLAC, AAC, M4A) with Espressif's esp_audio_codec, to mono 16-bit PCM at
 * out_rate. The speaker side is the caller's: sink gets the PCM in pieces and
 * returns false to stop. error, on failure, is a static string.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*stackchan_audio_sink_t)(const int16_t *pcm, size_t frames, void *ctx);

typedef struct {
    const char *format;      /* stackchan_audio_kind_name() */
    uint32_t sample_rate;    /* the file's */
    uint8_t channels;
    uint32_t frames_out;     /* at out_rate */
    bool stopped;            /* the sink said stop */
} stackchan_audio_info_t;

bool stackchan_audio_decode(const uint8_t *data, size_t len, uint32_t out_rate, stackchan_audio_sink_t sink,
                            void *ctx, stackchan_audio_info_t *info, const char **error);

#ifdef __cplusplus
}
#endif
