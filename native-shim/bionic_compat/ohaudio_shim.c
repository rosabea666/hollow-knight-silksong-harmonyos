/*
 * HarmonyOS OHAudio -> Android AAudio ABI Compatibility Shim (libohaudio_shim.so).
 *
 * Bridges Unity 6 FMOD's runtime `dlopen("libaaudio.so")` audio backend directly
 * to HarmonyOS `libohaudio.so` (`OH_AudioStreamBuilder` + `OH_AudioRenderer`),
 * including PCM_FLOAT / PCM_I16 negotiation, fast->normal latency fallback,
 * float->S16 conversion fallback, interrupt handling, and pause/resume lifecycle.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <hilog/log.h>
#include <math.h>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostream_base.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SHIM_EXPORT __attribute__((visibility("default")))
#define ALOG_DOMAIN 0xD001100
#define ALOG_TAG "OHAudioShim"
#define ALOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, ALOG_DOMAIN, ALOG_TAG, fmt, ##__VA_ARGS__)
#define ALOGW(fmt, ...) OH_LOG_Print(LOG_APP, LOG_WARN, ALOG_DOMAIN, ALOG_TAG, fmt, ##__VA_ARGS__)
#define ALOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, ALOG_DOMAIN, ALOG_TAG, fmt, ##__VA_ARGS__)

/* Android NDK AAudio enums / types matching AAudio.h */
#define AAUDIO_UNSPECIFIED 0
#define AAUDIO_DIRECTION_OUTPUT 0
#define AAUDIO_DIRECTION_INPUT 1

#define AAUDIO_FORMAT_INVALID -1
#define AAUDIO_FORMAT_UNSPECIFIED 0
#define AAUDIO_FORMAT_PCM_I16 1
#define AAUDIO_FORMAT_PCM_FLOAT 2
#define AAUDIO_FORMAT_PCM_I24_PACKED 3
#define AAUDIO_FORMAT_PCM_I32 4

#define AAUDIO_OK 0
#define AAUDIO_ERROR_BASE -900
#define AAUDIO_ERROR_ILLEGAL_ARGUMENT (AAUDIO_ERROR_BASE + 2)
#define AAUDIO_ERROR_INTERNAL (AAUDIO_ERROR_ILLEGAL_ARGUMENT + 2)
#define AAUDIO_ERROR_INVALID_STATE (AAUDIO_ERROR_BASE + 5)
#define AAUDIO_ERROR_UNAVAILABLE (AAUDIO_ERROR_BASE + 11)
#define AAUDIO_ERROR_NO_MEMORY (AAUDIO_ERROR_BASE + 13)
#define AAUDIO_ERROR_NULL (AAUDIO_ERROR_BASE + 14)
#define AAUDIO_ERROR_TIMEOUT (AAUDIO_ERROR_BASE + 15)

#define AAUDIO_STREAM_STATE_UNINITIALIZED 0
#define AAUDIO_STREAM_STATE_UNKNOWN 1
#define AAUDIO_STREAM_STATE_OPEN 2
#define AAUDIO_STREAM_STATE_STARTING 3
#define AAUDIO_STREAM_STATE_STARTED 4
#define AAUDIO_STREAM_STATE_PAUSING 5
#define AAUDIO_STREAM_STATE_PAUSED 6
#define AAUDIO_STREAM_STATE_FLUSHING 7
#define AAUDIO_STREAM_STATE_FLUSHED 8
#define AAUDIO_STREAM_STATE_STOPPING 9
#define AAUDIO_STREAM_STATE_STOPPED 10
#define AAUDIO_STREAM_STATE_CLOSING 11
#define AAUDIO_STREAM_STATE_CLOSED 12

#define AAUDIO_CALLBACK_RESULT_CONTINUE 0
#define AAUDIO_CALLBACK_RESULT_STOP 1

typedef struct AAudioStream AAudioStream;
typedef struct AAudioStreamBuilder AAudioStreamBuilder;

typedef int32_t (*AAudioStream_dataCallback)(
    AAudioStream* stream, void* userData, void* audioData, int32_t numFrames);
typedef void (*AAudioStream_errorCallback)(
    AAudioStream* stream, void* userData, int32_t error);

struct AAudioStreamBuilder {
    int32_t device_id;
    int32_t direction;
    int32_t sample_rate;
    int32_t channel_count;
    int32_t format;
    int32_t sharing_mode;
    int32_t perf_mode;
    int32_t buffer_capacity_frames;
    int32_t frames_per_callback;
    int32_t session_id;
    AAudioStream_dataCallback data_cb;
    void* data_user;
    AAudioStream_errorCallback error_cb;
    void* error_user;
};

struct AAudioStream {
    OH_AudioRenderer* renderer;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int32_t state;
    int32_t sample_rate;
    int32_t channel_count;
    int32_t unity_format;
    OH_AudioStream_SampleFormat oh_format;
    int32_t oh_bytes_per_frame;
    bool needs_f32_to_s16;
    bool needs_s16_to_f32;
    int32_t frames_per_burst;
    int32_t buffer_capacity_frames;
    int32_t buffer_size_frames;
    int32_t device_id;
    int32_t session_id;
    AAudioStream_dataCallback data_cb;
    void* data_user;
    AAudioStream_errorCallback error_cb;
    void* error_user;
    atomic_bool stop_requested;
    atomic_bool paused_by_app;
    atomic_int_fast32_t xruns;
    void* scratch_buf;
    size_t scratch_bytes;
    uint64_t cb_count;
    struct AAudioStream* next;
};

static pthread_mutex_t g_streams_mu = PTHREAD_MUTEX_INITIALIZER;
static AAudioStream* g_streams_head = NULL;
static atomic_bool g_app_paused = false;

static void register_stream(AAudioStream* s) {
    pthread_mutex_lock(&g_streams_mu);
    s->next = g_streams_head;
    g_streams_head = s;
    pthread_mutex_unlock(&g_streams_mu);
}

static void unregister_stream(AAudioStream* s) {
    pthread_mutex_lock(&g_streams_mu);
    AAudioStream** cur = &g_streams_head;
    while (*cur) {
        if (*cur == s) {
            *cur = s->next;
            break;
        }
        cur = &(*cur)->next;
    }
    pthread_mutex_unlock(&g_streams_mu);
}

static void set_stream_state(AAudioStream* s, int32_t new_state) {
    pthread_mutex_lock(&s->mu);
    s->state = new_state;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

static int32_t sample_size_for_oh_fmt(OH_AudioStream_SampleFormat fmt) {
    switch (fmt) {
        case AUDIOSTREAM_SAMPLE_U8: return 1;
        case AUDIOSTREAM_SAMPLE_S16LE: return 2;
        case AUDIOSTREAM_SAMPLE_S24LE: return 3;
        case AUDIOSTREAM_SAMPLE_S32LE: return 4;
        case AUDIOSTREAM_SAMPLE_F32LE: return 4;
        default: return 2;
    }
}

static OH_AudioData_Callback_Result on_oh_write_data(
    OH_AudioRenderer* renderer, void* userData, void* audioData, int32_t audioDataSize) {
    (void)renderer;
    AAudioStream* s = (AAudioStream*)userData;
    if (!s || !audioData || audioDataSize <= 0) {
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }
    if (!s->data_cb || atomic_load(&s->stop_requested) || atomic_load(&s->paused_by_app)) {
        memset(audioData, 0, (size_t)audioDataSize);
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }

    int32_t bpf = s->oh_bytes_per_frame > 0 ? s->oh_bytes_per_frame : 4;
    int32_t num_frames = audioDataSize / bpf;
    if (num_frames <= 0) {
        memset(audioData, 0, (size_t)audioDataSize);
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }

    int32_t cb_res = AAUDIO_CALLBACK_RESULT_CONTINUE;
    if (s->needs_f32_to_s16 && s->scratch_buf) {
        size_t need = (size_t)num_frames * (size_t)s->channel_count * sizeof(float);
        if (need <= s->scratch_bytes) {
            cb_res = s->data_cb(s, s->data_user, s->scratch_buf, num_frames);
            const float* src = (const float*)s->scratch_buf;
            int16_t* dst = (int16_t*)audioData;
            int32_t total = num_frames * s->channel_count;
            for (int32_t i = 0; i < total; ++i) {
                float v = src[i];
                if (v > 1.0f) v = 1.0f;
                else if (v < -1.0f) v = -1.0f;
                dst[i] = (int16_t)(v * 32767.0f);
            }
        } else {
            memset(audioData, 0, (size_t)audioDataSize);
        }
    } else if (s->needs_s16_to_f32 && s->scratch_buf) {
        size_t need = (size_t)num_frames * (size_t)s->channel_count * sizeof(int16_t);
        if (need <= s->scratch_bytes) {
            cb_res = s->data_cb(s, s->data_user, s->scratch_buf, num_frames);
            const int16_t* src = (const int16_t*)s->scratch_buf;
            float* dst = (float*)audioData;
            int32_t total = num_frames * s->channel_count;
            for (int32_t i = 0; i < total; ++i) {
                dst[i] = (float)src[i] / 32768.0f;
            }
        } else {
            memset(audioData, 0, (size_t)audioDataSize);
        }
    } else {
        cb_res = s->data_cb(s, s->data_user, audioData, num_frames);
    }

    if (s->cb_count == 0) {
        ALOGI("First OHAudio callback delivered: frames=%{public}d bytes=%{public}d cb_res=%{public}d",
              num_frames, audioDataSize, cb_res);
    }
    s->cb_count++;

    if (cb_res == AAUDIO_CALLBACK_RESULT_STOP) {
        atomic_store(&s->stop_requested, true);
    }
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

static void on_oh_interrupt(
    OH_AudioRenderer* renderer,
    void* userData,
    OH_AudioInterrupt_ForceType type,
    OH_AudioInterrupt_Hint hint) {
    AAudioStream* s = (AAudioStream*)userData;
    ALOGI("OHAudio interrupt type=%{public}d hint=%{public}d", (int)type, (int)hint);
    if (!s || !renderer) return;
    if (hint == AUDIOSTREAM_INTERRUPT_HINT_PAUSE || hint == AUDIOSTREAM_INTERRUPT_HINT_STOP) {
        set_stream_state(s, AAUDIO_STREAM_STATE_PAUSED);
    } else if (hint == AUDIOSTREAM_INTERRUPT_HINT_RESUME) {
        if (!atomic_load(&g_app_paused)) {
            OH_AudioRenderer_Start(renderer);
            set_stream_state(s, AAUDIO_STREAM_STATE_STARTED);
        }
    }
}

static void on_oh_error(OH_AudioRenderer* renderer, void* userData, OH_AudioStream_Result error) {
    (void)renderer;
    AAudioStream* s = (AAudioStream*)userData;
    ALOGW("OHAudio error callback: err=%{public}d", (int)error);
    if (s && s->error_cb) {
        s->error_cb(s, s->error_user, AAUDIO_ERROR_INTERNAL);
    }
}

SHIM_EXPORT int32_t AAudio_createStreamBuilder(AAudioStreamBuilder** builder) {
    if (!builder) return AAUDIO_ERROR_NULL;
    AAudioStreamBuilder* b = (AAudioStreamBuilder*)calloc(1, sizeof(AAudioStreamBuilder));
    if (!b) return AAUDIO_ERROR_NO_MEMORY;
    b->direction = AAUDIO_DIRECTION_OUTPUT;
    b->perf_mode = 12; /* AAUDIO_PERFORMANCE_MODE_LOW_LATENCY */
    *builder = b;
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStreamBuilder_delete(AAudioStreamBuilder* builder) {
    free(builder);
    return AAUDIO_OK;
}

SHIM_EXPORT void AAudioStreamBuilder_setDeviceId(AAudioStreamBuilder* b, int32_t deviceId) {
    if (b) b->device_id = deviceId;
}
SHIM_EXPORT void AAudioStreamBuilder_setDirection(AAudioStreamBuilder* b, int32_t direction) {
    if (b) b->direction = direction;
}
SHIM_EXPORT void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder* b, int32_t sampleRate) {
    if (b) b->sample_rate = sampleRate;
}
SHIM_EXPORT void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder* b, int32_t channelCount) {
    if (b) b->channel_count = channelCount;
}
SHIM_EXPORT void AAudioStreamBuilder_setFormat(AAudioStreamBuilder* b, int32_t format) {
    if (b) b->format = format;
}
SHIM_EXPORT void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder* b, int32_t sharingMode) {
    if (b) b->sharing_mode = sharingMode;
}
SHIM_EXPORT void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder* b, int32_t mode) {
    if (b) b->perf_mode = mode;
}
SHIM_EXPORT void AAudioStreamBuilder_setBufferCapacityInFrames(AAudioStreamBuilder* b, int32_t numFrames) {
    if (b) b->buffer_capacity_frames = numFrames;
}
SHIM_EXPORT void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder* b, int32_t numFrames) {
    if (b) b->frames_per_callback = numFrames;
}
SHIM_EXPORT void AAudioStreamBuilder_setSessionId(AAudioStreamBuilder* b, int32_t sessionId) {
    if (b) b->session_id = sessionId;
}
SHIM_EXPORT void AAudioStreamBuilder_setDataCallback(
    AAudioStreamBuilder* b, AAudioStream_dataCallback cb, void* userData) {
    if (b) {
        b->data_cb = cb;
        b->data_user = userData;
    }
}
SHIM_EXPORT void AAudioStreamBuilder_setErrorCallback(
    AAudioStreamBuilder* b, AAudioStream_errorCallback cb, void* userData) {
    if (b) {
        b->error_cb = cb;
        b->error_user = userData;
    }
}

static OH_AudioStream_Result try_create_renderer(
    AAudioStream* s,
    int32_t rate,
    int32_t ch,
    OH_AudioStream_SampleFormat fmt,
    OH_AudioStream_LatencyMode latency,
    int32_t cb_frames) {
    OH_AudioStreamBuilder* ob = NULL;
    OH_AudioStream_Result r = OH_AudioStreamBuilder_Create(&ob, AUDIOSTREAM_TYPE_RENDERER);
    if (r != AUDIOSTREAM_SUCCESS || !ob) return r;

    OH_AudioStreamBuilder_SetSamplingRate(ob, rate);
    OH_AudioStreamBuilder_SetChannelCount(ob, ch);
    OH_AudioStreamBuilder_SetSampleFormat(ob, fmt);
    OH_AudioStreamBuilder_SetEncodingType(ob, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetLatencyMode(ob, latency);
    OH_AudioStreamBuilder_SetRendererInfo(ob, AUDIOSTREAM_USAGE_GAME);
    OH_AudioStreamBuilder_SetRendererInterruptMode(ob, AUDIOSTREAM_INTERRUPT_MODE_SHARE);
    if (cb_frames > 0) {
        OH_AudioStreamBuilder_SetFrameSizeInCallback(ob, cb_frames);
    }
    OH_AudioStreamBuilder_SetRendererWriteDataCallback(ob, on_oh_write_data, s);
    OH_AudioStreamBuilder_SetRendererInterruptCallback(ob, on_oh_interrupt, s);
    OH_AudioStreamBuilder_SetRendererErrorCallback(ob, on_oh_error, s);

    OH_AudioRenderer* ren = NULL;
    r = OH_AudioStreamBuilder_GenerateRenderer(ob, &ren);
    OH_AudioStreamBuilder_Destroy(ob);
    if (r == AUDIOSTREAM_SUCCESS && ren) {
        s->renderer = ren;
        s->oh_format = fmt;
    }
    return r;
}

SHIM_EXPORT int32_t AAudioStreamBuilder_openStream(AAudioStreamBuilder* b, AAudioStream** stream_out) {
    if (!b || !stream_out) return AAUDIO_ERROR_NULL;
    if (b->direction == AAUDIO_DIRECTION_INPUT) {
        ALOGW("AAudio input stream not supported; rejecting openStream");
        return AAUDIO_ERROR_UNAVAILABLE;
    }

    AAudioStream* s = (AAudioStream*)calloc(1, sizeof(AAudioStream));
    if (!s) return AAUDIO_ERROR_NO_MEMORY;
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    s->state = AAUDIO_STREAM_STATE_OPEN;
    s->data_cb = b->data_cb;
    s->data_user = b->data_user;
    s->error_cb = b->error_cb;
    s->error_user = b->error_user;
    s->device_id = (b->device_id != 0) ? b->device_id : 1;

    int32_t req_rate = (b->sample_rate > 0) ? b->sample_rate : 48000;
    int32_t req_ch = (b->channel_count > 0) ? b->channel_count : 2;
    int32_t req_fmt = (b->format != AAUDIO_FORMAT_UNSPECIFIED) ? b->format : AAUDIO_FORMAT_PCM_FLOAT;
    s->unity_format = req_fmt;

    OH_AudioStream_SampleFormat primary_oh = AUDIOSTREAM_SAMPLE_F32LE;
    switch (req_fmt) {
        case AAUDIO_FORMAT_PCM_I16: primary_oh = AUDIOSTREAM_SAMPLE_S16LE; break;
        case AAUDIO_FORMAT_PCM_I24_PACKED: primary_oh = AUDIOSTREAM_SAMPLE_S24LE; break;
        case AAUDIO_FORMAT_PCM_I32: primary_oh = AUDIOSTREAM_SAMPLE_S32LE; break;
        case AAUDIO_FORMAT_PCM_FLOAT:
        default:
            primary_oh = AUDIOSTREAM_SAMPLE_F32LE;
            break;
    }

    struct Attempt {
        OH_AudioStream_SampleFormat fmt;
        OH_AudioStream_LatencyMode lat;
        int32_t cb_frames;
    } attempts[5] = {
        {primary_oh, AUDIOSTREAM_LATENCY_MODE_FAST, b->frames_per_callback},
        {primary_oh, AUDIOSTREAM_LATENCY_MODE_FAST, 0},
        {primary_oh, AUDIOSTREAM_LATENCY_MODE_NORMAL, 0},
        {AUDIOSTREAM_SAMPLE_S16LE, AUDIOSTREAM_LATENCY_MODE_FAST, 0},
        {AUDIOSTREAM_SAMPLE_S16LE, AUDIOSTREAM_LATENCY_MODE_NORMAL, 0},
    };

    OH_AudioStream_Result last_res = AUDIOSTREAM_ERROR_SYSTEM;
    for (int i = 0; i < 5; ++i) {
        if (i == 2 && b->frames_per_callback == 0 && attempts[1].lat == attempts[0].lat) {
            /* already tried fast+0 */
        }
        last_res = try_create_renderer(s, req_rate, req_ch, attempts[i].fmt, attempts[i].lat, attempts[i].cb_frames);
        if (last_res == AUDIOSTREAM_SUCCESS && s->renderer) break;
    }

    if (!s->renderer) {
        ALOGE("OH_AudioStreamBuilder_GenerateRenderer failed across fallbacks (last=%{public}d)", (int)last_res);
        pthread_cond_destroy(&s->cv);
        pthread_mutex_destroy(&s->mu);
        free(s);
        return AAUDIO_ERROR_UNAVAILABLE;
    }

    int32_t act_rate = req_rate;
    int32_t act_ch = req_ch;
    int32_t cb_frames = 0;
    uint32_t sid = 1;
    OH_AudioRenderer_GetSamplingRate(s->renderer, &act_rate);
    OH_AudioRenderer_GetChannelCount(s->renderer, &act_ch);
    OH_AudioRenderer_GetFrameSizeInCallback(s->renderer, &cb_frames);
    OH_AudioRenderer_GetStreamId(s->renderer, &sid);

    s->sample_rate = act_rate > 0 ? act_rate : req_rate;
    s->channel_count = act_ch > 0 ? act_ch : req_ch;
    s->session_id = (int32_t)(sid ? sid : 1);
    s->oh_bytes_per_frame = s->channel_count * sample_size_for_oh_fmt(s->oh_format);

    if (req_fmt == AAUDIO_FORMAT_PCM_FLOAT && s->oh_format == AUDIOSTREAM_SAMPLE_S16LE) {
        s->needs_f32_to_s16 = true;
        s->scratch_bytes = 8192u * (size_t)s->channel_count * sizeof(float);
        s->scratch_buf = calloc(1, s->scratch_bytes);
    } else if (req_fmt == AAUDIO_FORMAT_PCM_I16 && s->oh_format == AUDIOSTREAM_SAMPLE_F32LE) {
        s->needs_s16_to_f32 = true;
        s->scratch_bytes = 8192u * (size_t)s->channel_count * sizeof(int16_t);
        s->scratch_buf = calloc(1, s->scratch_bytes);
    }

    s->frames_per_burst = cb_frames > 0 ? cb_frames : (b->frames_per_callback > 0 ? b->frames_per_callback : 512);
    s->buffer_capacity_frames =
        (b->buffer_capacity_frames > s->frames_per_burst * 2) ? b->buffer_capacity_frames : (s->frames_per_burst * 4);
    s->buffer_size_frames = s->frames_per_burst * 2;

    register_stream(s);
    ALOGI("Opened OHAudio renderer: rate=%{public}d ch=%{public}d unityFmt=%{public}d ohFmt=%{public}d burst=%{public}d cap=%{public}d f32_to_s16=%{public}d",
          s->sample_rate, s->channel_count, s->unity_format, (int)s->oh_format,
          s->frames_per_burst, s->buffer_capacity_frames, (int)s->needs_f32_to_s16);

    *stream_out = s;
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStream_close(AAudioStream* s) {
    if (!s) return AAUDIO_ERROR_NULL;
    unregister_stream(s);
    atomic_store(&s->stop_requested, true);
    if (s->renderer) {
        OH_AudioRenderer_Stop(s->renderer);
        OH_AudioRenderer_Release(s->renderer);
        s->renderer = NULL;
    }
    set_stream_state(s, AAUDIO_STREAM_STATE_CLOSED);
    free(s->scratch_buf);
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mu);
    free(s);
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStream_requestStart(AAudioStream* s) {
    if (!s || !s->renderer) return AAUDIO_ERROR_NULL;
    atomic_store(&s->stop_requested, false);
    if (atomic_load(&g_app_paused)) {
        atomic_store(&s->paused_by_app, true);
        set_stream_state(s, AAUDIO_STREAM_STATE_STARTED);
        return AAUDIO_OK;
    }
    set_stream_state(s, AAUDIO_STREAM_STATE_STARTING);
    OH_AudioStream_Result r = OH_AudioRenderer_Start(s->renderer);
    if (r != AUDIOSTREAM_SUCCESS) {
        ALOGE("OH_AudioRenderer_Start failed: %{public}d", (int)r);
        set_stream_state(s, AAUDIO_STREAM_STATE_STOPPED);
        return AAUDIO_ERROR_INVALID_STATE;
    }
    set_stream_state(s, AAUDIO_STREAM_STATE_STARTED);
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStream_requestStop(AAudioStream* s) {
    if (!s || !s->renderer) return AAUDIO_ERROR_NULL;
    atomic_store(&s->stop_requested, true);
    set_stream_state(s, AAUDIO_STREAM_STATE_STOPPING);
    OH_AudioRenderer_Stop(s->renderer);
    set_stream_state(s, AAUDIO_STREAM_STATE_STOPPED);
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStream_requestPause(AAudioStream* s) {
    if (!s || !s->renderer) return AAUDIO_ERROR_NULL;
    set_stream_state(s, AAUDIO_STREAM_STATE_PAUSING);
    OH_AudioRenderer_Pause(s->renderer);
    set_stream_state(s, AAUDIO_STREAM_STATE_PAUSED);
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStream_requestFlush(AAudioStream* s) {
    if (!s || !s->renderer) return AAUDIO_ERROR_NULL;
    OH_AudioRenderer_Flush(s->renderer);
    set_stream_state(s, AAUDIO_STREAM_STATE_FLUSHED);
    return AAUDIO_OK;
}

SHIM_EXPORT int32_t AAudioStream_waitForStateChange(
    AAudioStream* s, int32_t inputState, int32_t* nextState, int64_t timeoutNanoseconds) {
    if (!s) return AAUDIO_ERROR_NULL;
    pthread_mutex_lock(&s->mu);
    if (s->state == inputState && timeoutNanoseconds > 0) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        int64_t add_ns = ts.tv_nsec + timeoutNanoseconds;
        ts.tv_sec += (time_t)(add_ns / 1000000000LL);
        ts.tv_nsec = (long)(add_ns % 1000000000LL);
        while (s->state == inputState) {
            if (pthread_cond_timedwait(&s->cv, &s->mu, &ts) == ETIMEDOUT) break;
        }
    }
    int32_t cur = s->state;
    pthread_mutex_unlock(&s->mu);
    if (nextState) *nextState = cur;
    return (cur != inputState) ? AAUDIO_OK : AAUDIO_ERROR_TIMEOUT;
}

SHIM_EXPORT int32_t AAudioStream_getState(AAudioStream* s) {
    if (!s) return AAUDIO_STREAM_STATE_UNKNOWN;
    pthread_mutex_lock(&s->mu);
    int32_t st = s->state;
    pthread_mutex_unlock(&s->mu);
    return st;
}

SHIM_EXPORT int32_t AAudioStream_getSampleRate(AAudioStream* s) { return s ? s->sample_rate : 0; }
SHIM_EXPORT int32_t AAudioStream_getChannelCount(AAudioStream* s) { return s ? s->channel_count : 0; }
SHIM_EXPORT int32_t AAudioStream_getFormat(AAudioStream* s) { return s ? s->unity_format : AAUDIO_FORMAT_INVALID; }
SHIM_EXPORT int32_t AAudioStream_getFramesPerBurst(AAudioStream* s) { return s ? s->frames_per_burst : 512; }
SHIM_EXPORT int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream* s) { return s ? s->buffer_capacity_frames : 2048; }
SHIM_EXPORT int32_t AAudioStream_getBufferSizeInFrames(AAudioStream* s) { return s ? s->buffer_size_frames : 1024; }
SHIM_EXPORT int32_t AAudioStream_getDeviceId(AAudioStream* s) { return s ? s->device_id : 1; }
SHIM_EXPORT int32_t AAudioStream_getSessionId(AAudioStream* s) { return s ? s->session_id : 1; }
SHIM_EXPORT int32_t AAudioStream_getXRunCount(AAudioStream* s) { return s ? (int32_t)atomic_load(&s->xruns) : 0; }
SHIM_EXPORT bool AAudioStream_isMMapUsed(AAudioStream* s) { (void)s; return false; }

SHIM_EXPORT int32_t AAudioStream_setBufferSizeInFrames(AAudioStream* s, int32_t numFrames) {
    if (!s) return AAUDIO_ERROR_NULL;
    if (numFrames <= 0) numFrames = s->frames_per_burst;
    if (numFrames > s->buffer_capacity_frames) numFrames = s->buffer_capacity_frames;
    s->buffer_size_frames = numFrames;
    return numFrames;
}

SHIM_EXPORT void ohaudio_set_app_paused(bool paused) {
    atomic_store(&g_app_paused, paused);
    pthread_mutex_lock(&g_streams_mu);
    for (AAudioStream* s = g_streams_head; s; s = s->next) {
        if (!s->renderer) continue;
        if (paused) {
            atomic_store(&s->paused_by_app, true);
            OH_AudioRenderer_Pause(s->renderer);
        } else {
            atomic_store(&s->paused_by_app, false);
            if (AAudioStream_getState(s) == AAUDIO_STREAM_STATE_STARTED && !atomic_load(&s->stop_requested)) {
                OH_AudioRenderer_Start(s->renderer);
            }
        }
    }
    pthread_mutex_unlock(&g_streams_mu);
}
