#include "stackchan_audio.h"

#include <stdlib.h>
#include <string.h>

#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "minimp3.h"
#include "stackchan_proto.h"

static const char *TAG = "stackchan_audio";

#define IN_PIECE 4096
#define OUT_START 4096

static esp_audio_simple_dec_type_t dec_type(stackchan_audio_kind_t kind)
{
    switch (kind) {
    case STACKCHAN_AUDIO_WAV: return ESP_AUDIO_SIMPLE_DEC_TYPE_WAV;
    case STACKCHAN_AUDIO_OGG: return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    case STACKCHAN_AUDIO_FLAC: return ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
    case STACKCHAN_AUDIO_AAC: return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    case STACKCHAN_AUDIO_M4A: return ESP_AUDIO_SIMPLE_DEC_TYPE_M4A;
    default: return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    }
}

static void *big_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

typedef struct {
    stackchan_resampler_t rs;
    bool rs_ready;
    unsigned bits, channels;
    int16_t *mono, *res;
    size_t mono_cap, res_cap;
} pcm_stage_t;

/* PCM from the decoder to the sink: false when the sink stops or memory runs out. */
static bool stage_push(pcm_stage_t *st, const uint8_t *pcm, size_t bytes, uint32_t out_rate,
                       stackchan_audio_sink_t sink, void *ctx, stackchan_audio_info_t *info, const char **error)
{
    size_t frames = bytes / (st->bits / 8 * st->channels);
    if (frames > st->mono_cap) {
        free(st->mono);
        st->mono = big_alloc(frames * sizeof(int16_t));
        st->mono_cap = st->mono ? frames : 0;
    }
    size_t need = st->rs_ready ? stackchan_resample_max(&st->rs, frames) : 0;
    if (need > st->res_cap) {
        free(st->res);
        st->res = big_alloc(need * sizeof(int16_t));
        st->res_cap = st->res ? need : 0;
    }
    if (!st->mono || !st->res) {
        *error = "out of memory for the decoded audio";
        return false;
    }
    size_t n = stackchan_pcm_to_mono(pcm, bytes, st->bits, st->channels, st->mono);
    n = stackchan_resample(&st->rs, st->mono, n, st->res);
    info->frames_out += n;
    if (n && !sink(st->res, n, ctx)) {
        info->stopped = true;
        return false;
    }
    return true;
}

/* The SDK's minimp3: esp_audio_codec's MP3 decoder is minimp3 too, and the
 * two can't link together. */
static bool decode_mp3(const uint8_t *data, size_t len, uint32_t out_rate, stackchan_audio_sink_t sink, void *ctx,
                       stackchan_audio_info_t *info, const char **error)
{
    mp3dec_t *dec = big_alloc(sizeof(mp3dec_t));
    int16_t *pcm = big_alloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    pcm_stage_t st = { .bits = 16 };
    bool ok = dec && pcm, started = false;
    if (!ok) {
        *error = "out of memory for the decoder";
    } else {
        mp3dec_init(dec);
    }
    size_t off = 0;
    while (ok && off < len) {
        mp3dec_frame_info_t fi;
        int samples = mp3dec_decode_frame(dec, data + off, (int)(len - off), pcm, &fi);
        if (!fi.frame_bytes) {
            break;   /* the rest isn't MP3 (a trailing tag, say) */
        }
        off += fi.frame_bytes;
        if (!samples) {
            continue;   /* an ID3 tag or a frame it skipped */
        }
        if (!started) {
            if (fi.channels < 1 || fi.channels > 2 || fi.hz <= 0) {
                *error = "unsupported MP3 stream";
                ok = false;
                break;
            }
            info->sample_rate = fi.hz;
            info->channels = fi.channels;
            st.channels = fi.channels;
            stackchan_resampler_init(&st.rs, fi.hz, out_rate);
            st.rs_ready = true;
            started = true;
        }
        if (!stage_push(&st, (const uint8_t *)pcm, (size_t)samples * st.channels * sizeof(int16_t), out_rate, sink,
                        ctx, info, error)) {
            ok = info->stopped;
            break;
        }
    }
    if (ok && !started) {
        *error = "the file didn't decode";
        ok = false;
    }
    free(dec);
    free(pcm);
    free(st.mono);
    free(st.res);
    return ok;
}

bool stackchan_audio_decode(const uint8_t *data, size_t len, uint32_t out_rate, stackchan_audio_sink_t sink,
                            void *ctx, stackchan_audio_info_t *info, const char **error)
{
    static bool registered;
    memset(info, 0, sizeof(*info));
    stackchan_audio_kind_t kind = stackchan_audio_kind(data, len);
    info->format = stackchan_audio_kind_name(kind);
    if (kind == STACKCHAN_AUDIO_UNKNOWN) {
        *error = "not a WAV, MP3, Ogg (Opus or Vorbis), FLAC, AAC or M4A file";
        return false;
    }
    if (kind == STACKCHAN_AUDIO_MP3) {
        return decode_mp3(data, len, out_rate, sink, ctx, info, error);
    }
    if (!registered) {
        esp_audio_dec_register_default();
        esp_audio_simple_dec_register_default();
        registered = true;
    }
    esp_audio_simple_dec_cfg_t cfg = { .dec_type = dec_type(kind) };
    esp_audio_simple_dec_handle_t dec = NULL;
    if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
        *error = "can't open the decoder";
        return false;
    }
    uint32_t out_cap = OUT_START;
    uint8_t *out = big_alloc(out_cap);
    pcm_stage_t st = { 0 };
    bool ok = out != NULL, started = false;
    if (!out) {
        *error = "out of memory for the decoder";
    }
    size_t off = 0;
    while (ok && off < len) {
        size_t piece = len - off < IN_PIECE ? len - off : IN_PIECE;
        esp_audio_simple_dec_raw_t raw = {
            .buffer = (uint8_t *)data + off,
            .len = piece,
            .eos = off + piece == len,
        };
        off += piece;
        while (ok && raw.len) {
            esp_audio_simple_dec_out_t frame = { .buffer = out, .len = out_cap };
            esp_audio_err_t ret = esp_audio_simple_dec_process(dec, &raw, &frame);
            if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                free(out);
                out_cap = frame.needed_size;
                out = big_alloc(out_cap);
                if (!out) {
                    *error = "out of memory for the decoder";
                    ok = false;
                }
                continue;
            }
            if (ret != ESP_AUDIO_ERR_OK) {
                ESP_LOGW(TAG, "%s decode failed (%d) at byte %u", info->format, ret, (unsigned)(off - raw.len));
                /* What played already stands; a file that never decoded is an error. */
                if (!started) {
                    *error = "the file didn't decode";
                    ok = false;
                }
                goto done;
            }
            if (frame.decoded_size) {
                if (!started) {
                    esp_audio_simple_dec_info_t di = { 0 };
                    esp_audio_simple_dec_get_info(dec, &di);
                    info->sample_rate = di.sample_rate;
                    info->channels = di.channel;
                    st.bits = di.bits_per_sample;
                    st.channels = di.channel;
                    if (!di.sample_rate || (st.bits != 8 && st.bits != 16 && st.bits != 24 && st.bits != 32) ||
                        st.channels < 1 || st.channels > 8) {
                        *error = "unsupported sample format";
                        ok = false;
                        break;
                    }
                    stackchan_resampler_init(&st.rs, di.sample_rate, out_rate);
                    st.rs_ready = true;
                    started = true;
                    ESP_LOGI(TAG, "%s: %u Hz, %u bits, %u ch", info->format, (unsigned)di.sample_rate,
                             (unsigned)st.bits, (unsigned)st.channels);
                }
                if (!stage_push(&st, out, frame.decoded_size, out_rate, sink, ctx, info, error)) {
                    ok = info->stopped;
                    goto done;
                }
            }
            if (!raw.consumed && !frame.decoded_size) {
                break;   /* no progress: never spin on a piece the decoder won't take */
            }
            raw.len -= raw.consumed;
            raw.buffer += raw.consumed;
        }
    }
    if (ok && !started) {
        *error = "the file has no audio";
        ok = false;
    }
done:
    free(out);
    free(st.mono);
    free(st.res);
    esp_audio_simple_dec_close(dec);
    return ok;
}
