/*
 * HarmonyOS AVCodecKit -> Android MediaNDK bridge (`AMedia*`).
 *
 * Bridges Unity 6 AndroidVideoMedia calls (`AMediaDataSource`, `AMediaExtractor`,
 * `AMediaFormat`, `AMediaCodec`) to HarmonyOS 7 `<multimedia/player_framework/...>`
 * (`OH_AVSource`, `OH_AVDemuxer`, `OH_VideoDecoder`, `OH_AudioDecoder`).
 */

#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avbuffer_info.h>
#include <multimedia/player_framework/native_avcapability.h>
#include <multimedia/player_framework/native_avcodec_audiocodec.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avdemuxer.h>
#include <multimedia/player_framework/native_averrors.h>
#include <multimedia/player_framework/native_avformat.h>
#include <multimedia/player_framework/native_avmemory.h>
#include <multimedia/player_framework/native_avsource.h>
#include <native_window/external_window.h>

#include <hilog/log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define SHIM_EXPORT __attribute__((visibility("default")))
#define MLOG_DOMAIN 0xD001100
#define MLOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, MLOG_DOMAIN, "OHOSMedia", fmt, ##__VA_ARGS__)
#define MLOGW(fmt, ...) OH_LOG_Print(LOG_APP, LOG_WARN, MLOG_DOMAIN, "OHOSMedia", fmt, ##__VA_ARGS__)
#define MLOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, MLOG_DOMAIN, "OHOSMedia", fmt, ##__VA_ARGS__)

namespace {

constexpr int32_t AMEDIA_OK = 0;
constexpr int32_t AMEDIA_ERR_UNKNOWN = -10000;
constexpr ssize_t AMEDIA_INFO_OUTPUT_BUFFERS_CHANGED = -3;
constexpr ssize_t AMEDIA_INFO_OUTPUT_FORMAT_CHANGED = -2;
constexpr ssize_t AMEDIA_INFO_TRY_AGAIN_LATER = -1;

constexpr uint32_t AMEDIA_FLAG_CODEC_CONFIG = 2;
constexpr uint32_t AMEDIA_FLAG_EOS = 4;

constexpr int32_t ANDROID_COLOR_YUV420_PLANAR = 19;
constexpr int32_t ANDROID_COLOR_YUV420_SEMIPLANAR = 21;
constexpr int32_t ANDROID_COLOR_RGBA = 0x7F00A088;

static void log_media_capabilities_once() {
    static std::once_flag once;
    std::call_once(once, []() {
        const char* mimes[] = {
            OH_AVCODEC_MIMETYPE_VIDEO_VP8,
            OH_AVCODEC_MIMETYPE_VIDEO_VP9,
            OH_AVCODEC_MIMETYPE_VIDEO_AVC,
            OH_AVCODEC_MIMETYPE_AUDIO_VORBIS,
            OH_AVCODEC_MIMETYPE_AUDIO_AAC,
        };
        for (const char* m : mimes) {
            OH_AVCapability* hw = OH_AVCodec_GetCapabilityByCategory(m, false, HARDWARE);
            OH_AVCapability* sw = OH_AVCodec_GetCapabilityByCategory(m, false, SOFTWARE);
            OH_AVCapability* def = OH_AVCodec_GetCapability(m, false);
            MLOGI("CodecCap mime=%{public}s: def=%{public}s hw=%{public}s sw=%{public}s",
                  m,
                  def ? OH_AVCapability_GetName(def) : "none",
                  hw ? OH_AVCapability_GetName(hw) : "none",
                  sw ? OH_AVCapability_GetName(sw) : "none");
        }
    });
}

}  // namespace

extern "C" {

SHIM_EXPORT const char* AMEDIAFORMAT_KEY_CHANNEL_COUNT = "channel-count";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_COLOR_FORMAT = "color-format";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_COLOR_RANGE = "color-range";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_COLOR_STANDARD = "color-standard";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_DURATION = "durationUs";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_ENCODER_DELAY = "encoder-delay";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_FRAME_RATE = "frame-rate";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_HEIGHT = "height";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_LANGUAGE = "language";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_MIME = "mime";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_ROTATION = "rotation-degrees";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_SAMPLE_RATE = "sample-rate";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_SLICE_HEIGHT = "slice-height";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_STRIDE = "stride";
SHIM_EXPORT const char* AMEDIAFORMAT_KEY_WIDTH = "width";

struct AMediaCodecBufferInfo {
    int32_t offset;
    int32_t size;
    int64_t presentationTimeUs;
    uint32_t flags;
};

using DataSourceReadAtFn = ssize_t (*)(void* userdata, int64_t offset, void* buffer, size_t size);
using DataSourceGetSizeFn = ssize_t (*)(void* userdata);
using DataSourceCloseFn = void (*)(void* userdata);

struct AMediaDataSource {
    void* userdata{nullptr};
    DataSourceReadAtFn read_at{nullptr};
    DataSourceGetSizeFn get_size{nullptr};
    DataSourceCloseFn close_cb{nullptr};
};

struct AMediaFormat {
    OH_AVFormat* av_fmt{nullptr};
    std::string cached_mime;
    std::string cached_lang;
    std::string fallback_mime;
    std::unordered_map<std::string, int32_t> i32_overrides;
};

static const char* map_key_i32(const char* name) {
    if (!name) return nullptr;
    if (strcmp(name, "width") == 0) return OH_MD_KEY_WIDTH;
    if (strcmp(name, "height") == 0) return OH_MD_KEY_HEIGHT;
    if (strcmp(name, "sample-rate") == 0) return OH_MD_KEY_AUD_SAMPLE_RATE;
    if (strcmp(name, "channel-count") == 0) return OH_MD_KEY_AUD_CHANNEL_COUNT;
    if (strcmp(name, "color-format") == 0) return OH_MD_KEY_PIXEL_FORMAT;
    if (strcmp(name, "stride") == 0) return OH_MD_KEY_VIDEO_STRIDE;
    if (strcmp(name, "slice-height") == 0) return OH_MD_KEY_VIDEO_SLICE_HEIGHT;
    if (strcmp(name, "rotation-degrees") == 0) return OH_MD_KEY_ROTATION;
    if (strcmp(name, "color-range") == 0) return OH_MD_KEY_RANGE_FLAG;
    if (strcmp(name, "crop-left") == 0) return OH_MD_KEY_VIDEO_CROP_LEFT;
    if (strcmp(name, "crop-top") == 0) return OH_MD_KEY_VIDEO_CROP_TOP;
    if (strcmp(name, "crop-right") == 0) return OH_MD_KEY_VIDEO_CROP_RIGHT;
    if (strcmp(name, "crop-bottom") == 0) return OH_MD_KEY_VIDEO_CROP_BOTTOM;
    return name;
}

static AMediaFormat* wrap_avformat_copy(OH_AVFormat* src) {
    if (!src) return nullptr;
    auto* f = new AMediaFormat();
    f->av_fmt = OH_AVFormat_Create();
    OH_AVFormat_Copy(f->av_fmt, src);
    return f;
}

SHIM_EXPORT int AMediaFormat_delete(void* pf) {
    auto* f = reinterpret_cast<AMediaFormat*>(pf);
    if (f) {
        if (f->av_fmt) OH_AVFormat_Destroy(f->av_fmt);
        delete f;
    }
    return AMEDIA_OK;
}

SHIM_EXPORT bool AMediaFormat_getInt32(void* pf, const char* name, int32_t* out) {
    auto* f = reinterpret_cast<AMediaFormat*>(pf);
    if (!f || !name || !out) return false;
    auto it = f->i32_overrides.find(name);
    if (it != f->i32_overrides.end()) {
        *out = it->second;
        return true;
    }
    if (!f->av_fmt) return false;

    const char* key = map_key_i32(name);
    int32_t v = 0;
    if (strcmp(name, "pcm-encoding") == 0) {
        if (OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &v)) {
            if (v == SAMPLE_F32LE || v == SAMPLE_F32P) *out = 4;      /* ENCODING_PCM_FLOAT */
            else if (v == SAMPLE_U8) *out = 3;                         /* ENCODING_PCM_8BIT */
            else *out = 2;                                             /* ENCODING_PCM_16BIT */
            return true;
        }
        *out = 2;
        return true;
    }
    if (strcmp(name, "color-format") == 0) {
        if (OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_PIXEL_FORMAT, &v)) {
            if (v == AV_PIXEL_FORMAT_YUVI420) *out = ANDROID_COLOR_YUV420_PLANAR;
            else if (v == AV_PIXEL_FORMAT_NV12 || v == AV_PIXEL_FORMAT_NV21) *out = ANDROID_COLOR_YUV420_SEMIPLANAR;
            else if (v == AV_PIXEL_FORMAT_RGBA) *out = ANDROID_COLOR_RGBA;
            else *out = v;
            return true;
        }
        return false;
    }
    if (strcmp(name, "color-range") == 0) {
        if (OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_RANGE_FLAG, &v)) {
            /* HarmonyOS RANGE_FLAG: 0 = limited, 1 = full; Android COLOR_RANGE: 2 = limited, 1 = full */
            *out = (v == 1) ? 1 : 2;
            return true;
        }
        return false;
    }
    if (strcmp(name, "width") == 0) {
        if (OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_VIDEO_PIC_WIDTH, &v) && v > 0) {
            *out = v;
            return true;
        }
    }
    if (strcmp(name, "height") == 0) {
        if (OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_VIDEO_PIC_HEIGHT, &v) && v > 0) {
            *out = v;
            return true;
        }
    }
    if (OH_AVFormat_GetIntValue(f->av_fmt, key, &v)) {
        *out = v;
        return true;
    }
    if (strcmp(name, "stride") == 0 && OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_WIDTH, &v)) {
        *out = v;
        return true;
    }
    if (strcmp(name, "slice-height") == 0 && OH_AVFormat_GetIntValue(f->av_fmt, OH_MD_KEY_HEIGHT, &v)) {
        *out = v;
        return true;
    }
    if (strcmp(name, "frame-rate") == 0) {
        double d = 0.0;
        if (OH_AVFormat_GetDoubleValue(f->av_fmt, OH_MD_KEY_FRAME_RATE, &d) && d > 0.0) {
            *out = static_cast<int32_t>(d + 0.5);
            return true;
        }
        float fv = 0.0f;
        if (OH_AVFormat_GetFloatValue(f->av_fmt, OH_MD_KEY_FRAME_RATE, &fv) && fv > 0.0f) {
            *out = static_cast<int32_t>(fv + 0.5f);
            return true;
        }
    }
    return false;
}

SHIM_EXPORT bool AMediaFormat_getInt64(void* pf, const char* name, int64_t* out) {
    auto* f = reinterpret_cast<AMediaFormat*>(pf);
    if (!f || !f->av_fmt || !name || !out) return false;
    const char* key = (strcmp(name, "durationUs") == 0) ? OH_MD_KEY_DURATION : name;
    int64_t v = 0;
    if (OH_AVFormat_GetLongValue(f->av_fmt, key, &v)) {
        *out = v;
        return true;
    }
    return false;
}

SHIM_EXPORT bool AMediaFormat_getFloat(void* pf, const char* name, float* out) {
    auto* f = reinterpret_cast<AMediaFormat*>(pf);
    if (!f || !f->av_fmt || !name || !out) return false;
    const char* key = (strcmp(name, "frame-rate") == 0) ? OH_MD_KEY_FRAME_RATE : name;
    double dv = 0.0;
    if (OH_AVFormat_GetDoubleValue(f->av_fmt, key, &dv)) {
        *out = static_cast<float>(dv);
        return true;
    }
    float fv = 0.0f;
    if (OH_AVFormat_GetFloatValue(f->av_fmt, key, &fv)) {
        *out = fv;
        return true;
    }
    int32_t iv = 0;
    if (OH_AVFormat_GetIntValue(f->av_fmt, key, &iv)) {
        *out = static_cast<float>(iv);
        return true;
    }
    return false;
}

SHIM_EXPORT bool AMediaFormat_getString(void* pf, const char* name, const char** out) {
    if (out) *out = "";
    auto* f = reinterpret_cast<AMediaFormat*>(pf);
    if (!f || !f->av_fmt || !name || !out) return false;
    const char* key = (strcmp(name, "mime") == 0) ? OH_MD_KEY_CODEC_MIME
                    : (strcmp(name, "language") == 0) ? OH_MD_KEY_LANGUAGE
                                                      : name;
    const char* tmp = nullptr;
    if (OH_AVFormat_GetStringValue(f->av_fmt, key, &tmp) && tmp) {
        if (strcmp(name, "mime") == 0) {
            f->cached_mime = tmp;
            *out = f->cached_mime.c_str();
        } else {
            f->cached_lang = tmp;
            *out = f->cached_lang.c_str();
        }
        return true;
    }
    if (strcmp(name, "mime") == 0 && !f->fallback_mime.empty()) {
        f->cached_mime = f->fallback_mime;
        *out = f->cached_mime.c_str();
        return true;
    }
    return false;
}

SHIM_EXPORT void AMediaFormat_setInt32(void* pf, const char* name, int32_t val) {
    auto* f = reinterpret_cast<AMediaFormat*>(pf);
    if (!f || !name) return;
    f->i32_overrides[name] = val;
    if (!f->av_fmt) return;
    if (strcmp(name, "color-format") == 0) {
        int32_t pf_val = AV_PIXEL_FORMAT_YUVI420;
        if (val == ANDROID_COLOR_YUV420_SEMIPLANAR) pf_val = AV_PIXEL_FORMAT_NV12;
        else if (val == ANDROID_COLOR_RGBA) pf_val = AV_PIXEL_FORMAT_RGBA;
        OH_AVFormat_SetIntValue(f->av_fmt, OH_MD_KEY_PIXEL_FORMAT, pf_val);
        return;
    }
    OH_AVFormat_SetIntValue(f->av_fmt, map_key_i32(name), val);
}

/* --------------------------------------------------------------------------
 * AMediaDataSource
 * -------------------------------------------------------------------------- */
SHIM_EXPORT void* AMediaDataSource_new(void) {
    log_media_capabilities_once();
    return new AMediaDataSource();
}

SHIM_EXPORT void AMediaDataSource_delete(void* pds) {
    auto* ds = reinterpret_cast<AMediaDataSource*>(pds);
    if (ds) {
        if (ds->close_cb && ds->userdata) {
            ds->close_cb(ds->userdata);
        }
        delete ds;
    }
}

SHIM_EXPORT void AMediaDataSource_setUserdata(void* pds, void* ud) {
    if (auto* ds = reinterpret_cast<AMediaDataSource*>(pds)) ds->userdata = ud;
}
SHIM_EXPORT void AMediaDataSource_setReadAt(void* pds, void* cb) {
    if (auto* ds = reinterpret_cast<AMediaDataSource*>(pds)) ds->read_at = reinterpret_cast<DataSourceReadAtFn>(cb);
}
SHIM_EXPORT void AMediaDataSource_setGetSize(void* pds, void* cb) {
    if (auto* ds = reinterpret_cast<AMediaDataSource*>(pds)) ds->get_size = reinterpret_cast<DataSourceGetSizeFn>(cb);
}
SHIM_EXPORT void AMediaDataSource_setClose(void* pds, void* cb) {
    if (auto* ds = reinterpret_cast<AMediaDataSource*>(pds)) ds->close_cb = reinterpret_cast<DataSourceCloseFn>(cb);
}

/* --------------------------------------------------------------------------
 * AMediaExtractor (OH_AVSource + OH_AVDemuxer with 1-sample PTS lookahead)
 * -------------------------------------------------------------------------- */
struct TrackCursor {
    uint32_t track_idx{0};
    bool selected{false};
    bool has_sample{false};
    bool eos{false};
    OH_AVBuffer* av_buf{nullptr};
    OH_AVCodecBufferAttr attr{};
};

struct AMediaExtractor {
    OH_AVSource* source{nullptr};
    OH_AVDemuxer* demuxer{nullptr};
    OH_AVDataSourceExt data_src_ext{};
    AMediaDataSource* custom_ds{nullptr};
    int32_t track_count{0};
    std::vector<TrackCursor> tracks;
    int32_t current_track{-1};
};

static int32_t oh_datasource_read_at(OH_AVBuffer* data, int32_t length, int64_t pos, void* userData) {
    auto* ds = reinterpret_cast<AMediaDataSource*>(userData);
    if (!ds || !ds->read_at || !data || length <= 0 || pos < 0) return 0;
    uint8_t* addr = OH_AVBuffer_GetAddr(data);
    int32_t cap = OH_AVBuffer_GetCapacity(data);
    if (!addr || cap <= 0) return 0;
    int32_t want = std::min(length, cap);
    ssize_t n = ds->read_at(ds->userdata, pos, addr, static_cast<size_t>(want));
    if (n <= 0) return 0;
    return static_cast<int32_t>(n);
}

static void extractor_reset_source(AMediaExtractor* ex) {
    for (auto& t : ex->tracks) {
        if (t.av_buf) OH_AVBuffer_Destroy(t.av_buf);
    }
    ex->tracks.clear();
    ex->track_count = 0;
    ex->current_track = -1;
    if (ex->demuxer) {
        OH_AVDemuxer_Destroy(ex->demuxer);
        ex->demuxer = nullptr;
    }
    if (ex->source) {
        OH_AVSource_Destroy(ex->source);
        ex->source = nullptr;
    }
}

static void extractor_refill_track(AMediaExtractor* ex, size_t ti) {
    if (!ex || !ex->demuxer || ti >= ex->tracks.size()) return;
    TrackCursor& tc = ex->tracks[ti];
    if (!tc.selected || tc.eos || tc.has_sample) return;
    constexpr int32_t kInitialBufCap = 2 * 1024 * 1024;
    constexpr int32_t kMaxBufCap = 8 * 1024 * 1024;
    if (!tc.av_buf) {
        tc.av_buf = OH_AVBuffer_Create(kInitialBufCap);
        if (!tc.av_buf) {
            tc.eos = true;
            return;
        }
    }
    OH_AVErrCode err = OH_AVDemuxer_ReadSampleBuffer(ex->demuxer, tc.track_idx, tc.av_buf);
    if (err == AV_ERR_NO_MEMORY) {
        int32_t cur_cap = OH_AVBuffer_GetCapacity(tc.av_buf);
        if (cur_cap > 0 && cur_cap < kMaxBufCap) {
            int32_t new_cap = std::min(cur_cap * 2, kMaxBufCap);
            OH_AVBuffer* bigger = OH_AVBuffer_Create(new_cap);
            if (bigger) {
                OH_AVBuffer_Destroy(tc.av_buf);
                tc.av_buf = bigger;
                MLOGW("ReadSampleBuffer(track=%{public}zu) AV_ERR_NO_MEMORY; grew buffer %{public}d -> %{public}d",
                      ti, cur_cap, new_cap);
                err = OH_AVDemuxer_ReadSampleBuffer(ex->demuxer, tc.track_idx, tc.av_buf);
            }
        }
    }
    if (err != AV_ERR_OK) {
        if (err != AV_ERR_UNKNOWN && err != AV_ERR_IO) {
            MLOGW("ReadSampleBuffer(track=%{public}zu) err=%{public}d -> eos", ti, (int)err);
        }
        tc.eos = true;
        tc.has_sample = false;
        return;
    }
    OH_AVBuffer_GetBufferAttr(tc.av_buf, &tc.attr);
    if ((tc.attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0 && tc.attr.size <= 0) {
        tc.eos = true;
        tc.has_sample = false;
        return;
    }
    tc.has_sample = true;
}

static void extractor_pick_earliest(AMediaExtractor* ex) {
    int32_t best = -1;
    int64_t best_pts = INT64_MAX;
    for (size_t i = 0; i < ex->tracks.size(); ++i) {
        if (!ex->tracks[i].selected) continue;
        if (!ex->tracks[i].has_sample && !ex->tracks[i].eos) {
            extractor_refill_track(ex, i);
        }
        if (ex->tracks[i].has_sample && ex->tracks[i].attr.pts < best_pts) {
            best_pts = ex->tracks[i].attr.pts;
            best = static_cast<int32_t>(i);
        }
    }
    ex->current_track = best;
}

static int extractor_init_demuxer(AMediaExtractor* ex) {
    if (!ex || !ex->source) return -1;
    ex->demuxer = OH_AVDemuxer_CreateWithSource(ex->source);
    if (!ex->demuxer) {
        MLOGE("OH_AVDemuxer_CreateWithSource failed");
        return -1;
    }
    OH_AVFormat* sf = OH_AVSource_GetSourceFormat(ex->source);
    int32_t cnt = 0;
    if (sf) {
        OH_AVFormat_GetIntValue(sf, OH_MD_KEY_TRACK_COUNT, &cnt);
        OH_AVFormat_Destroy(sf);
    }
    ex->track_count = std::max(0, cnt);
    ex->tracks.resize(static_cast<size_t>(ex->track_count));
    for (int32_t i = 0; i < ex->track_count; ++i) {
        ex->tracks[static_cast<size_t>(i)].track_idx = static_cast<uint32_t>(i);
    }
    MLOGI("OH_AVSource opened: track_count=%{public}d", ex->track_count);
    return AMEDIA_OK;
}

SHIM_EXPORT void* AMediaExtractor_new(void) {
    log_media_capabilities_once();
    return new AMediaExtractor();
}

SHIM_EXPORT int AMediaExtractor_delete(void* pex) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (ex) {
        extractor_reset_source(ex);
        delete ex;
    }
    return AMEDIA_OK;
}

SHIM_EXPORT int AMediaExtractor_setDataSource(void* pex, const char* loc) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || !loc) return -1;
    extractor_reset_source(ex);
    ex->source = OH_AVSource_CreateWithURI(const_cast<char*>(loc));
    if (!ex->source) {
        MLOGW("OH_AVSource_CreateWithURI(%{public}s) failed", loc);
        return -1;
    }
    return extractor_init_demuxer(ex);
}

SHIM_EXPORT int AMediaExtractor_setDataSourceFd(void* pex, int fd, int64_t off, int64_t len) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || fd < 0) return -1;
    extractor_reset_source(ex);
    ex->source = OH_AVSource_CreateWithFD(fd, off, len);
    if (!ex->source) {
        MLOGW("OH_AVSource_CreateWithFD(fd=%{public}d) failed", fd);
        return -1;
    }
    return extractor_init_demuxer(ex);
}

SHIM_EXPORT int AMediaExtractor_setDataSourceCustom(void* pex, void* pds) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    auto* ds = reinterpret_cast<AMediaDataSource*>(pds);
    if (!ex || !ds || !ds->read_at || !ds->get_size) return -1;
    extractor_reset_source(ex);
    ex->custom_ds = ds;
    ssize_t sz = ds->get_size(ds->userdata);
    ex->data_src_ext.size = static_cast<int64_t>(sz > 0 ? sz : 0);
    ex->data_src_ext.readAt = oh_datasource_read_at;
    ex->source = OH_AVSource_CreateWithDataSourceExt(&ex->data_src_ext, ds);
    if (!ex->source) {
        MLOGW("OH_AVSource_CreateWithDataSourceExt(size=%{public}lld) failed",
              (long long)ex->data_src_ext.size);
        return -1;
    }
    return extractor_init_demuxer(ex);
}

SHIM_EXPORT size_t AMediaExtractor_getTrackCount(void* pex) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    return ex ? static_cast<size_t>(ex->track_count) : 0;
}

SHIM_EXPORT void* AMediaExtractor_getTrackFormat(void* pex, size_t idx) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || !ex->source || idx >= static_cast<size_t>(ex->track_count)) return nullptr;
    OH_AVFormat* tf = OH_AVSource_GetTrackFormat(ex->source, static_cast<uint32_t>(idx));
    if (!tf) return nullptr;
    AMediaFormat* wrap = wrap_avformat_copy(tf);
    int64_t dur_us = 0;
    if (!OH_AVFormat_GetLongValue(tf, OH_MD_KEY_DURATION, &dur_us) || dur_us <= 0) {
        OH_AVFormat* sf = OH_AVSource_GetSourceFormat(ex->source);
        if (sf) {
            if (OH_AVFormat_GetLongValue(sf, OH_MD_KEY_DURATION, &dur_us) && dur_us > 0) {
                OH_AVFormat_SetLongValue(wrap->av_fmt, OH_MD_KEY_DURATION, dur_us);
            }
            OH_AVFormat_Destroy(sf);
        }
    }
    const char* mime = nullptr;
    int32_t w = 0, h = 0, sr = 0, ch = 0;
    OH_AVFormat_GetStringValue(tf, OH_MD_KEY_CODEC_MIME, &mime);
    OH_AVFormat_GetIntValue(tf, OH_MD_KEY_WIDTH, &w);
    OH_AVFormat_GetIntValue(tf, OH_MD_KEY_HEIGHT, &h);
    OH_AVFormat_GetIntValue(tf, OH_MD_KEY_AUD_SAMPLE_RATE, &sr);
    OH_AVFormat_GetIntValue(tf, OH_MD_KEY_AUD_CHANNEL_COUNT, &ch);
    const char* dump = OH_AVFormat_DumpInfo(wrap->av_fmt);
    MLOGI("Track[%{public}zu] mime=%{public}s %{public}dx%{public}d audio=%{public}dHz/%{public}dch dur=%{public}lldus info=%{public}s",
          idx, mime ? mime : "?", w, h, sr, ch, (long long)dur_us, dump ? dump : "");
    OH_AVFormat_Destroy(tf);
    return wrap;
}

SHIM_EXPORT int AMediaExtractor_selectTrack(void* pex, size_t idx) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || !ex->demuxer || idx >= ex->tracks.size()) return -1;
    TrackCursor& tc = ex->tracks[idx];
    if (tc.selected) {
        // Android AMediaExtractor.selectTrack() is idempotent when the track is
        // already selected (Unity calls seekTo(0) -> selectTrack(0) between its
        // format-probe pass and playback pass). Never discard the buffered
        // lookahead sample (e.g. keyframe at pts=0) or advance the demuxer.
        if ((!tc.has_sample && !tc.eos) || ex->current_track < 0) {
            extractor_pick_earliest(ex);
        }
        return AMEDIA_OK;
    }
    OH_AVErrCode err = OH_AVDemuxer_SelectTrackByID(ex->demuxer, static_cast<uint32_t>(idx));
    if (err != AV_ERR_OK) {
        MLOGW("SelectTrackByID(%{public}zu) -> %{public}d", idx, static_cast<int>(err));
        return -1;
    }
    tc.selected = true;
    tc.eos = false;
    tc.has_sample = false;
    extractor_pick_earliest(ex);
    return AMEDIA_OK;
}

SHIM_EXPORT ssize_t AMediaExtractor_readSampleData(void* pex, uint8_t* buf, size_t cap) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || !buf || ex->current_track < 0 ||
        static_cast<size_t>(ex->current_track) >= ex->tracks.size()) {
        return -1;
    }
    const TrackCursor& tc = ex->tracks[static_cast<size_t>(ex->current_track)];
    if (!tc.has_sample || !tc.av_buf || tc.attr.size <= 0) return -1;
    uint8_t* src = OH_AVBuffer_GetAddr(tc.av_buf);
    if (!src) return -1;
    size_t n = std::min(cap, static_cast<size_t>(tc.attr.size));
    memcpy(buf, src + tc.attr.offset, n);
    return static_cast<ssize_t>(n);
}

SHIM_EXPORT bool AMediaExtractor_advance(void* pex) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || ex->current_track < 0 ||
        static_cast<size_t>(ex->current_track) >= ex->tracks.size()) {
        return false;
    }
    TrackCursor& tc = ex->tracks[static_cast<size_t>(ex->current_track)];
    tc.has_sample = false;
    extractor_pick_earliest(ex);
    return ex->current_track >= 0;
}

SHIM_EXPORT int64_t AMediaExtractor_getSampleTime(void* pex) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || ex->current_track < 0 ||
        static_cast<size_t>(ex->current_track) >= ex->tracks.size()) {
        return -1;
    }
    return ex->tracks[static_cast<size_t>(ex->current_track)].attr.pts;
}

SHIM_EXPORT int AMediaExtractor_getSampleTrackIndex(void* pex) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    return ex ? ex->current_track : -1;
}

SHIM_EXPORT int AMediaExtractor_seekTo(void* pex, int64_t timeUs, int mode) {
    auto* ex = reinterpret_cast<AMediaExtractor*>(pex);
    if (!ex || !ex->demuxer) return -1;
    OH_AVSeekMode oh_mode = SEEK_MODE_PREVIOUS_SYNC;
    if (mode == 1) oh_mode = SEEK_MODE_NEXT_SYNC;
    else if (mode == 2) oh_mode = SEEK_MODE_CLOSEST_SYNC;
    int64_t target_ms = timeUs > 0 ? (timeUs / 1000) : 0;
    OH_AVErrCode err = OH_AVDemuxer_SeekToTime(ex->demuxer, target_ms, oh_mode);
    if (err != AV_ERR_OK && oh_mode != SEEK_MODE_PREVIOUS_SYNC) {
        MLOGW("SeekToTime(ms=%{public}lld, mode=%{public}d) -> %{public}d; retrying PREVIOUS_SYNC",
              (long long)target_ms, (int)oh_mode, (int)err);
        err = OH_AVDemuxer_SeekToTime(ex->demuxer, target_ms, SEEK_MODE_PREVIOUS_SYNC);
    }
    if (err != AV_ERR_OK) {
        MLOGW("SeekToTime(ms=%{public}lld) failed: %{public}d", (long long)target_ms, (int)err);
        return -1;
    }
    bool any_selected = false;
    for (auto& tc : ex->tracks) {
        if (tc.selected) any_selected = true;
        tc.has_sample = false;
        tc.eos = false;
    }
    extractor_pick_earliest(ex);
    if (any_selected && ex->current_track < 0) {
        MLOGW("SeekTo(timeUs=%{public}lld, mode=%{public}d) -> empty/EOS (cur_track=-1)",
              (long long)timeUs, mode);
        if (target_ms == 0) {
            return -1;
        }
        return AMEDIA_OK;
    }
    MLOGI("SeekTo(timeUs=%{public}lld, mode=%{public}d) -> ok (cur_track=%{public}d)",
          (long long)timeUs, mode, ex->current_track);
    return AMEDIA_OK;
}

/* --------------------------------------------------------------------------
 * AMediaCodec (OH_VideoDecoder Sync Mode + OH_AudioDecoder Async-to-Sync Queue)
 * -------------------------------------------------------------------------- */
struct CodecBufferSlot {
    uint32_t index{0};
    OH_AVBuffer* av_buf{nullptr};
    OH_AVCodecBufferAttr attr{};
};

struct AMediaCodec {
    bool is_video{true};
    bool has_surface{false};
    std::atomic<bool> started{false};
    std::atomic<bool> flushing{false};
    std::atomic<bool> codec_error{false};
    bool format_emitted{false};
    std::string mime;
    OH_AVCodec* codec{nullptr};

    // Serializes lifecycle calls (start/stop/flush/delete)
    std::mutex api_mu;

    // Audio async queue state (API 11+ OH_AudioCodec + OH_AVBuffer)
    std::mutex mu;
    std::condition_variable cv;
    std::deque<CodecBufferSlot> audio_in_q;
    std::deque<CodecBufferSlot> audio_out_q;
    bool stream_changed_pending{false};
    std::unordered_map<uint32_t, OH_AVBuffer*> active_in_buf;
    std::unordered_map<uint32_t, OH_AVBuffer*> active_out_buf;

    // Video sync current buffers
    std::mutex v_mu;
    std::unordered_map<uint32_t, OH_AVBuffer*> v_in_bufs;
    std::unordered_map<uint32_t, OH_AVBuffer*> v_out_bufs;
    int32_t logged_ofmt{0};
    std::atomic<int32_t> logged_qerr{0};
};

static bool is_fatal_codec_err(OH_AVErrCode err) {
    return err == AV_ERR_INVALID_STATE ||
           err == AV_ERR_SERVICE_DIED ||
           err == AV_ERR_OPERATE_NOT_PERMIT ||
           err == AV_ERR_INVALID_VAL ||
           err == AV_ERR_NO_MEMORY;
}

static void acodec_on_error(OH_AVCodec* c, int32_t err, void* ud) {
    (void)c;
    auto* mc = reinterpret_cast<AMediaCodec*>(ud);
    MLOGE("OH_AudioCodec error %{public}d (mime=%{public}s)", err, mc ? mc->mime.c_str() : "?");
    if (mc) {
        {
            std::lock_guard<std::mutex> lk(mc->mu);
            mc->codec_error.store(true);
        }
        mc->cv.notify_all();
    }
}

static void acodec_on_stream_changed(OH_AVCodec* c, OH_AVFormat* fmt, void* ud) {
    (void)c;
    auto* mc = reinterpret_cast<AMediaCodec*>(ud);
    if (!mc) return;
    const char* dump = fmt ? OH_AVFormat_DumpInfo(fmt) : nullptr;
    MLOGI("OH_AudioCodec onStreamChanged: %{public}s", dump ? dump : "");
    std::lock_guard<std::mutex> lk(mc->mu);
    mc->stream_changed_pending = true;
    mc->cv.notify_all();
}

static void acodec_on_need_input_buffer(OH_AVCodec* c, uint32_t index, OH_AVBuffer* data, void* ud) {
    (void)c;
    auto* mc = reinterpret_cast<AMediaCodec*>(ud);
    if (!mc) return;
    std::lock_guard<std::mutex> lk(mc->mu);
    mc->active_in_buf[index] = data;
    mc->audio_in_q.push_back({index, data, {}});
    mc->cv.notify_all();
}

static void acodec_on_new_output_buffer(OH_AVCodec* c, uint32_t index, OH_AVBuffer* data, void* ud) {
    (void)c;
    auto* mc = reinterpret_cast<AMediaCodec*>(ud);
    if (!mc) return;
    OH_AVCodecBufferAttr attr{};
    if (data) OH_AVBuffer_GetBufferAttr(data, &attr);
    std::lock_guard<std::mutex> lk(mc->mu);
    mc->active_out_buf[index] = data;
    mc->audio_out_q.push_back({index, data, attr});
    mc->cv.notify_all();
}

static bool try_set_xiph_vorbis_headers(OH_AVFormat* cfg) {
    uint8_t* cc = nullptr;
    size_t cc_sz = 0;
    if (!OH_AVFormat_GetBuffer(cfg, OH_MD_KEY_CODEC_CONFIG, &cc, &cc_sz) || !cc || cc_sz < 4) {
        return false;
    }
    if (cc[0] != 2) return false;
    size_t pos = 1;
    auto read_xiph_size = [&](size_t& out) -> bool {
        out = 0;
        while (pos < cc_sz) {
            uint8_t b = cc[pos++];
            out += b;
            if (b < 255) return true;
        }
        return false;
    };
    size_t id_len = 0, cmt_len = 0;
    if (!read_xiph_size(id_len) || !read_xiph_size(cmt_len)) return false;
    if (pos + id_len + cmt_len >= cc_sz) return false;
    const uint8_t* id_ptr = cc + pos;
    const uint8_t* setup_ptr = cc + pos + id_len + cmt_len;
    size_t setup_len = cc_sz - (pos + id_len + cmt_len);
    OH_AVFormat_SetBuffer(cfg, OH_MD_KEY_IDENTIFICATION_HEADER, id_ptr, id_len);
    OH_AVFormat_SetBuffer(cfg, OH_MD_KEY_SETUP_HEADER, setup_ptr, setup_len);
    MLOGI("Parsed Vorbis Xiph headers: id=%{public}zu setup=%{public}zu", id_len, setup_len);
    return true;
}

SHIM_EXPORT void* AMediaCodec_createDecoderByType(const char* mime) {
    log_media_capabilities_once();
    if (!mime) return nullptr;
    bool is_vid = (strncmp(mime, "video/", 6) == 0);
    OH_AVCodec* c = is_vid ? OH_VideoDecoder_CreateByMime(mime)
                           : OH_AudioCodec_CreateByMime(mime, false);
    if (!c) {
        MLOGW("CreateByMime(%{public}s) returned null", mime);
        return nullptr;
    }
    auto* mc = new AMediaCodec();
    mc->is_video = is_vid;
    mc->mime = mime;
    mc->codec = c;
    MLOGI("Created %{public}s decoder for mime=%{public}s (%{public}p)", is_vid ? "video" : "audio", mime, (void*)c);
    return mc;
}

SHIM_EXPORT int AMediaCodec_delete(void* pc) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc) return AMEDIA_OK;
    {
        std::lock_guard<std::mutex> lk(mc->mu);
        mc->started.store(false);
        mc->codec_error.store(true);
    }
    mc->cv.notify_all();
    {
        std::lock_guard<std::mutex> api_lk(mc->api_mu);
        if (mc->codec) {
            if (mc->is_video) OH_VideoDecoder_Destroy(mc->codec);
            else OH_AudioCodec_Destroy(mc->codec);
            mc->codec = nullptr;
        }
    }
    delete mc;
    return AMEDIA_OK;
}

SHIM_EXPORT int AMediaCodec_configure(void* pc, const void* pfmt, void* surf, void* crypto, uint32_t flags) {
    (void)crypto; (void)flags;
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    auto* f = reinterpret_cast<const AMediaFormat*>(pfmt);
    if (!mc || !mc->codec || !f || !f->av_fmt) return -1;

    OH_AVFormat* cfg = OH_AVFormat_Create();
    OH_AVFormat_Copy(cfg, f->av_fmt);

    if (mc->is_video) {
        OH_AVFormat_SetIntValue(cfg, OH_MD_KEY_ENABLE_SYNC_MODE, 1);
        if (surf != nullptr) {
            mc->has_surface = true;
            OH_AVFormat_SetIntValue(cfg, OH_MD_KEY_PIXEL_FORMAT, AV_PIXEL_FORMAT_SURFACE_FORMAT);
        } else {
            OH_AVFormat_SetIntValue(cfg, OH_MD_KEY_PIXEL_FORMAT, AV_PIXEL_FORMAT_NV12);
        }
        OH_AVErrCode err = OH_VideoDecoder_Configure(mc->codec, cfg);
        if (err != AV_ERR_OK && !surf) {
            OH_AVFormat_SetIntValue(cfg, OH_MD_KEY_PIXEL_FORMAT, AV_PIXEL_FORMAT_YUVI420);
            err = OH_VideoDecoder_Configure(mc->codec, cfg);
        }
        OH_AVFormat_Destroy(cfg);
        if (err != AV_ERR_OK) {
            MLOGE("OH_VideoDecoder_Configure(%{public}s) failed: %{public}d", mc->mime.c_str(), (int)err);
            return -1;
        }
        if (surf != nullptr) {
            err = OH_VideoDecoder_SetSurface(mc->codec, reinterpret_cast<OHNativeWindow*>(surf));
            if (err != AV_ERR_OK) {
                MLOGE("OH_VideoDecoder_SetSurface failed: %{public}d", (int)err);
                return -1;
            }
        }
        err = OH_VideoDecoder_Prepare(mc->codec);
        if (err != AV_ERR_OK) {
            MLOGE("OH_VideoDecoder_Prepare failed: %{public}d", (int)err);
            return -1;
        }
        MLOGI("Configured VideoDecoder mime=%{public}s surface=%{public}p", mc->mime.c_str(), surf);
        return AMEDIA_OK;
    } else {
        OH_AVCodecCallback cb{};
        cb.onError = acodec_on_error;
        cb.onStreamChanged = acodec_on_stream_changed;
        cb.onNeedInputBuffer = acodec_on_need_input_buffer;
        cb.onNewOutputBuffer = acodec_on_new_output_buffer;
        OH_AudioCodec_RegisterCallback(mc->codec, cb, mc);

        int32_t sf_cur = 0;
        if (!OH_AVFormat_GetIntValue(cfg, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &sf_cur)) {
            OH_AVFormat_SetIntValue(cfg, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, SAMPLE_S16LE);
        }
        if (mc->mime == OH_AVCODEC_MIMETYPE_AUDIO_VORBIS) {
            uint8_t* dummy = nullptr;
            size_t dummy_sz = 0;
            if (!OH_AVFormat_GetBuffer(cfg, OH_MD_KEY_IDENTIFICATION_HEADER, &dummy, &dummy_sz)) {
                try_set_xiph_vorbis_headers(cfg);
            }
        }
        const char* cfg_dump = OH_AVFormat_DumpInfo(cfg);
        MLOGI("AudioCodec configure mime=%{public}s info=%{public}s", mc->mime.c_str(), cfg_dump ? cfg_dump : "");

        OH_AVErrCode err = OH_AudioCodec_Configure(mc->codec, cfg);
        if (err != AV_ERR_OK) {
            OH_AVFormat_SetIntValue(cfg, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, SAMPLE_F32LE);
            err = OH_AudioCodec_Configure(mc->codec, cfg);
        }
        OH_AVFormat_Destroy(cfg);
        if (err != AV_ERR_OK) {
            MLOGE("OH_AudioCodec_Configure(%{public}s) failed: %{public}d", mc->mime.c_str(), (int)err);
            return -1;
        }
        err = OH_AudioCodec_Prepare(mc->codec);
        if (err != AV_ERR_OK) {
            MLOGE("OH_AudioCodec_Prepare failed: %{public}d", (int)err);
            return -1;
        }
        MLOGI("Configured AudioCodec mime=%{public}s", mc->mime.c_str());
        return AMEDIA_OK;
    }
}

SHIM_EXPORT int AMediaCodec_setOutputSurface(void* pc, void* surf) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc || !mc->codec || !mc->is_video || !surf) return -1;
    OH_AVErrCode err = OH_VideoDecoder_SetSurface(mc->codec, reinterpret_cast<OHNativeWindow*>(surf));
    if (err == AV_ERR_OK) mc->has_surface = true;
    return err == AV_ERR_OK ? AMEDIA_OK : -1;
}

SHIM_EXPORT int AMediaCodec_start(void* pc) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc) return -1;
    std::lock_guard<std::mutex> api_lk(mc->api_mu);
    if (!mc->codec) return -1;
    if (mc->started.load()) return AMEDIA_OK;
    OH_AVErrCode err = mc->is_video ? OH_VideoDecoder_Start(mc->codec)
                                    : OH_AudioCodec_Start(mc->codec);
    if (err != AV_ERR_OK) {
        mc->codec_error.store(true);
        mc->cv.notify_all();
        MLOGE("AMediaCodec_start(%{public}s) failed: %{public}d", mc->mime.c_str(), (int)err);
        return -1;
    }
    mc->codec_error.store(false);
    mc->started.store(true);
    MLOGI("AMediaCodec_start(%{public}s, is_video=%{public}d) -> ok",
          mc->mime.c_str(), mc->is_video ? 1 : 0);
    return AMEDIA_OK;
}

SHIM_EXPORT int AMediaCodec_stop(void* pc) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc) return AMEDIA_OK;
    std::lock_guard<std::mutex> api_lk(mc->api_mu);
    if (!mc->codec) return AMEDIA_OK;
    {
        std::lock_guard<std::mutex> lk(mc->mu);
        mc->started.store(false);
    }
    mc->cv.notify_all();
    if (mc->is_video) {
        OH_VideoDecoder_Stop(mc->codec);
        std::lock_guard<std::mutex> lk(mc->v_mu);
        mc->v_in_bufs.clear();
        mc->v_out_bufs.clear();
    } else {
        OH_AudioCodec_Stop(mc->codec);
        std::lock_guard<std::mutex> lk(mc->mu);
        mc->audio_in_q.clear();
        mc->audio_out_q.clear();
        mc->active_in_buf.clear();
        mc->active_out_buf.clear();
        mc->stream_changed_pending = false;
    }
    return AMEDIA_OK;
}

SHIM_EXPORT int AMediaCodec_flush(void* pc) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc) return AMEDIA_OK;
    std::lock_guard<std::mutex> api_lk(mc->api_mu);
    if (!mc->codec) return AMEDIA_OK;
    {
        std::lock_guard<std::mutex> lk(mc->mu);
        mc->flushing.store(true);
    }
    mc->cv.notify_all();

    auto clear_video_bufs = [&]() {
        std::lock_guard<std::mutex> lk(mc->v_mu);
        mc->v_in_bufs.clear();
        mc->v_out_bufs.clear();
    };
    auto clear_audio_bufs = [&]() {
        std::lock_guard<std::mutex> lk(mc->mu);
        mc->audio_in_q.clear();
        mc->audio_out_q.clear();
        mc->active_in_buf.clear();
        mc->active_out_buf.clear();
        mc->stream_changed_pending = false;
    };

    if (!mc->started.load()) {
        if (mc->is_video) clear_video_bufs();
        else clear_audio_bufs();
        mc->flushing.store(false);
        mc->cv.notify_all();
        MLOGI("AMediaCodec_flush(%{public}s, is_video=%{public}d) skipped (not started)",
              mc->mime.c_str(), mc->is_video ? 1 : 0);
        return AMEDIA_OK;
    }

    if (mc->is_video) {
        OH_AVErrCode ferr = OH_VideoDecoder_Flush(mc->codec);
        clear_video_bufs();
        /*
         * HarmonyOS AVCodec transitions Executing/Running -> Flushed on Flush()
         * and will not accept/produce buffers until Start() is called again.
         * Android AMediaCodec_flush() keeps the codec running immediately.
         */
        OH_AVErrCode serr = AV_ERR_OK;
        if (ferr == AV_ERR_OK) {
            serr = OH_VideoDecoder_Start(mc->codec);
        }
        if (ferr != AV_ERR_OK || serr != AV_ERR_OK) {
            mc->started.store(false);
            mc->codec_error.store(true);
            mc->flushing.store(false);
            mc->cv.notify_all();
            MLOGE("AMediaCodec_flush(video, mime=%{public}s) FAILED flush=%{public}d restart=%{public}d",
                  mc->mime.c_str(), (int)ferr, (int)serr);
            return -1;
        }
        mc->codec_error.store(false);
        mc->flushing.store(false);
        mc->cv.notify_all();
        MLOGI("AMediaCodec_flush(video, mime=%{public}s) flush=%{public}d restart=%{public}d",
              mc->mime.c_str(), (int)ferr, (int)serr);
        return AMEDIA_OK;
    } else {
        OH_AVErrCode ferr = OH_AudioCodec_Flush(mc->codec);
        clear_audio_bufs();
        OH_AVErrCode serr = AV_ERR_OK;
        if (ferr == AV_ERR_OK) {
            serr = OH_AudioCodec_Start(mc->codec);
        }
        if (ferr != AV_ERR_OK || serr != AV_ERR_OK) {
            mc->started.store(false);
            mc->codec_error.store(true);
            mc->flushing.store(false);
            mc->cv.notify_all();
            MLOGE("AMediaCodec_flush(audio, mime=%{public}s) FAILED flush=%{public}d restart=%{public}d",
                  mc->mime.c_str(), (int)ferr, (int)serr);
            return -1;
        }
        mc->codec_error.store(false);
        mc->flushing.store(false);
        mc->cv.notify_all();
        MLOGI("AMediaCodec_flush(audio, mime=%{public}s) flush=%{public}d restart=%{public}d",
              mc->mime.c_str(), (int)ferr, (int)serr);
        return AMEDIA_OK;
    }
}

SHIM_EXPORT ssize_t AMediaCodec_dequeueInputBuffer(void* pc, int64_t timeoutUs) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc || !mc->codec) return AMEDIA_ERR_UNKNOWN;
    if (mc->codec_error.load()) return AMEDIA_ERR_UNKNOWN;
    if (!mc->started.load() || mc->flushing.load()) return AMEDIA_INFO_TRY_AGAIN_LATER;
    if (mc->is_video) {
        uint32_t idx = 0;
        OH_AVErrCode err = OH_VideoDecoder_QueryInputBuffer(mc->codec, &idx, timeoutUs);
        if (err == AV_ERR_OK) {
            OH_AVBuffer* b = OH_VideoDecoder_GetInputBuffer(mc->codec, idx);
            if (b) {
                std::lock_guard<std::mutex> lk(mc->v_mu);
                mc->v_in_bufs[idx] = b;
                return static_cast<ssize_t>(idx);
            }
        } else if (err != AV_ERR_TRY_AGAIN_LATER && err != AV_ERR_TIMEOUT) {
            if (mc->logged_qerr.fetch_add(1) < 16) {
                MLOGE("OH_VideoDecoder_QueryInputBuffer(%{public}s) err=%{public}d",
                      mc->mime.c_str(), (int)err);
            }
            if (is_fatal_codec_err(err)) {
                mc->codec_error.store(true);
                return AMEDIA_ERR_UNKNOWN;
            }
        }
        return AMEDIA_INFO_TRY_AGAIN_LATER;
    } else {
        std::unique_lock<std::mutex> lk(mc->mu);
        auto ready = [&]() {
            return !mc->audio_in_q.empty() || !mc->started.load() ||
                   mc->codec_error.load() || mc->flushing.load();
        };
        if (!ready() && timeoutUs != 0) {
            if (timeoutUs < 0) {
                mc->cv.wait(lk, ready);
            } else {
                mc->cv.wait_for(lk, std::chrono::microseconds(timeoutUs), ready);
            }
        }
        if (mc->codec_error.load()) return AMEDIA_ERR_UNKNOWN;
        if (mc->audio_in_q.empty()) return AMEDIA_INFO_TRY_AGAIN_LATER;
        uint32_t idx = mc->audio_in_q.front().index;
        mc->audio_in_q.pop_front();
        return static_cast<ssize_t>(idx);
    }
}

SHIM_EXPORT uint8_t* AMediaCodec_getInputBuffer(void* pc, size_t idx, size_t* outSize) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (outSize) *outSize = 0;
    if (!mc || !mc->codec) return nullptr;
    if (mc->is_video) {
        OH_AVBuffer* b = nullptr;
        {
            std::lock_guard<std::mutex> lk(mc->v_mu);
            auto it = mc->v_in_bufs.find(static_cast<uint32_t>(idx));
            if (it != mc->v_in_bufs.end()) b = it->second;
        }
        if (!b) b = OH_VideoDecoder_GetInputBuffer(mc->codec, static_cast<uint32_t>(idx));
        if (!b) return nullptr;
        if (outSize) *outSize = static_cast<size_t>(OH_AVBuffer_GetCapacity(b));
        return OH_AVBuffer_GetAddr(b);
    } else {
        std::lock_guard<std::mutex> lk(mc->mu);
        auto it = mc->active_in_buf.find(static_cast<uint32_t>(idx));
        if (it == mc->active_in_buf.end() || !it->second) return nullptr;
        if (outSize) *outSize = static_cast<size_t>(OH_AVBuffer_GetCapacity(it->second));
        return OH_AVBuffer_GetAddr(it->second);
    }
}

SHIM_EXPORT int AMediaCodec_queueInputBuffer(void* pc, size_t idx, int64_t off,
                                             size_t size, uint64_t time, uint32_t flags) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc || !mc->codec) return -1;
    uint32_t oh_flags = AVCODEC_BUFFER_FLAGS_NONE;
    if (flags & AMEDIA_FLAG_EOS) oh_flags |= AVCODEC_BUFFER_FLAGS_EOS;
    if (flags & AMEDIA_FLAG_CODEC_CONFIG) oh_flags |= AVCODEC_BUFFER_FLAGS_CODEC_DATA;

    OH_AVCodecBufferAttr attr{};
    attr.pts = static_cast<int64_t>(time);
    attr.offset = static_cast<int32_t>(off);
    attr.size = static_cast<int32_t>(size);
    attr.flags = oh_flags;

    if (mc->is_video) {
        OH_AVBuffer* b = nullptr;
        {
            std::lock_guard<std::mutex> lk(mc->v_mu);
            auto it = mc->v_in_bufs.find(static_cast<uint32_t>(idx));
            if (it != mc->v_in_bufs.end()) b = it->second;
            mc->v_in_bufs.erase(static_cast<uint32_t>(idx));
        }
        if (!b) b = OH_VideoDecoder_GetInputBuffer(mc->codec, static_cast<uint32_t>(idx));
        if (!b) return -1;
        OH_AVBuffer_SetBufferAttr(b, &attr);
        OH_AVErrCode err = OH_VideoDecoder_PushInputBuffer(mc->codec, static_cast<uint32_t>(idx));
        if (err != AV_ERR_OK && mc->logged_qerr.fetch_add(1) < 16) {
            MLOGW("OH_VideoDecoder_PushInputBuffer(%{public}s, idx=%{public}zu, sz=%{public}zu) err=%{public}d",
                  mc->mime.c_str(), idx, size, (int)err);
        }
        return err == AV_ERR_OK ? AMEDIA_OK : -1;
    } else {
        OH_AVBuffer* b = nullptr;
        {
            std::lock_guard<std::mutex> lk(mc->mu);
            auto it = mc->active_in_buf.find(static_cast<uint32_t>(idx));
            if (it != mc->active_in_buf.end()) b = it->second;
            mc->active_in_buf.erase(static_cast<uint32_t>(idx));
        }
        if (!b) return -1;
        OH_AVBuffer_SetBufferAttr(b, &attr);
        OH_AVErrCode err = OH_AudioCodec_PushInputBuffer(mc->codec, static_cast<uint32_t>(idx));
        if (err != AV_ERR_OK && mc->logged_qerr.fetch_add(1) < 16) {
            MLOGW("OH_AudioCodec_PushInputBuffer(%{public}s, idx=%{public}zu, sz=%{public}zu) err=%{public}d",
                  mc->mime.c_str(), idx, size, (int)err);
        }
        return err == AV_ERR_OK ? AMEDIA_OK : -1;
    }
}

SHIM_EXPORT ssize_t AMediaCodec_dequeueOutputBuffer(void* pc, void* pinfo, int64_t timeoutUs) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    auto* info = reinterpret_cast<AMediaCodecBufferInfo*>(pinfo);
    if (!mc || !mc->codec || !info) return AMEDIA_ERR_UNKNOWN;
    if (mc->codec_error.load()) return AMEDIA_ERR_UNKNOWN;
    if (!mc->started.load() || mc->flushing.load()) return AMEDIA_INFO_TRY_AGAIN_LATER;

    if (mc->is_video) {
        uint32_t idx = 0;
        OH_AVErrCode err = OH_VideoDecoder_QueryOutputBuffer(mc->codec, &idx, timeoutUs);
        if (err == AV_ERR_STREAM_CHANGED) {
            mc->format_emitted = true;
            return AMEDIA_INFO_OUTPUT_FORMAT_CHANGED;
        }
        if (err != AV_ERR_OK) {
            if (err != AV_ERR_TRY_AGAIN_LATER && err != AV_ERR_TIMEOUT) {
                if (mc->logged_qerr.fetch_add(1) < 16) {
                    MLOGE("OH_VideoDecoder_QueryOutputBuffer(%{public}s) err=%{public}d",
                          mc->mime.c_str(), (int)err);
                }
                if (is_fatal_codec_err(err)) {
                    mc->codec_error.store(true);
                    return AMEDIA_ERR_UNKNOWN;
                }
            }
            return AMEDIA_INFO_TRY_AGAIN_LATER;
        }

        OH_AVBuffer* b = OH_VideoDecoder_GetOutputBuffer(mc->codec, idx);
        if (!b) return AMEDIA_INFO_TRY_AGAIN_LATER;
        {
            std::lock_guard<std::mutex> lk(mc->v_mu);
            mc->v_out_bufs[idx] = b;
        }
        OH_AVCodecBufferAttr attr{};
        OH_AVBuffer_GetBufferAttr(b, &attr);
        info->offset = attr.offset;
        info->size = attr.size;
        info->presentationTimeUs = attr.pts;
        info->flags = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) ? AMEDIA_FLAG_EOS : 0;
        return static_cast<ssize_t>(idx);
    } else {
        std::unique_lock<std::mutex> lk(mc->mu);
        if (mc->stream_changed_pending) {
            mc->stream_changed_pending = false;
            return AMEDIA_INFO_OUTPUT_FORMAT_CHANGED;
        }
        auto ready = [&]() {
            return !mc->audio_out_q.empty() || mc->stream_changed_pending ||
                   !mc->started.load() || mc->codec_error.load() || mc->flushing.load();
        };
        if (!ready() && timeoutUs != 0) {
            if (timeoutUs < 0) {
                mc->cv.wait(lk, ready);
            } else {
                mc->cv.wait_for(lk, std::chrono::microseconds(timeoutUs), ready);
            }
        }
        if (mc->codec_error.load()) return AMEDIA_ERR_UNKNOWN;
        if (mc->stream_changed_pending) {
            mc->stream_changed_pending = false;
            return AMEDIA_INFO_OUTPUT_FORMAT_CHANGED;
        }
        if (mc->audio_out_q.empty()) return AMEDIA_INFO_TRY_AGAIN_LATER;
        CodecBufferSlot s = mc->audio_out_q.front();
        mc->audio_out_q.pop_front();
        info->offset = s.attr.offset;
        info->size = s.attr.size;
        info->presentationTimeUs = s.attr.pts;
        info->flags = (s.attr.flags & AVCODEC_BUFFER_FLAGS_EOS) ? AMEDIA_FLAG_EOS : 0;
        return static_cast<ssize_t>(s.index);
    }
}

SHIM_EXPORT uint8_t* AMediaCodec_getOutputBuffer(void* pc, size_t idx, size_t* outSize) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (outSize) *outSize = 0;
    if (!mc || !mc->codec) return nullptr;
    if (mc->is_video) {
        OH_AVBuffer* b = nullptr;
        {
            std::lock_guard<std::mutex> lk(mc->v_mu);
            auto it = mc->v_out_bufs.find(static_cast<uint32_t>(idx));
            if (it != mc->v_out_bufs.end()) b = it->second;
        }
        if (!b) b = OH_VideoDecoder_GetOutputBuffer(mc->codec, static_cast<uint32_t>(idx));
        if (!b) return nullptr;
        if (outSize) *outSize = static_cast<size_t>(OH_AVBuffer_GetCapacity(b));
        return OH_AVBuffer_GetAddr(b);
    } else {
        std::lock_guard<std::mutex> lk(mc->mu);
        auto it = mc->active_out_buf.find(static_cast<uint32_t>(idx));
        if (it == mc->active_out_buf.end() || !it->second) return nullptr;
        if (outSize) *outSize = static_cast<size_t>(OH_AVBuffer_GetCapacity(it->second));
        return OH_AVBuffer_GetAddr(it->second);
    }
}

SHIM_EXPORT int AMediaCodec_releaseOutputBuffer(void* pc, size_t idx, bool render) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc || !mc->codec) return 0;
    if (mc->is_video) {
        {
            std::lock_guard<std::mutex> lk(mc->v_mu);
            mc->v_out_bufs.erase(static_cast<uint32_t>(idx));
        }
        OH_AVErrCode err = (render && mc->has_surface)
            ? OH_VideoDecoder_RenderOutputBuffer(mc->codec, static_cast<uint32_t>(idx))
            : OH_VideoDecoder_FreeOutputBuffer(mc->codec, static_cast<uint32_t>(idx));
        return err == AV_ERR_OK ? AMEDIA_OK : -1;
    } else {
        {
            std::lock_guard<std::mutex> lk(mc->mu);
            mc->active_out_buf.erase(static_cast<uint32_t>(idx));
        }
        OH_AVErrCode err = OH_AudioCodec_FreeOutputBuffer(mc->codec, static_cast<uint32_t>(idx));
        return err == AV_ERR_OK ? AMEDIA_OK : -1;
    }
}

SHIM_EXPORT void* AMediaCodec_getOutputFormat(void* pc) {
    auto* mc = reinterpret_cast<AMediaCodec*>(pc);
    if (!mc || !mc->codec) return nullptr;
    OH_AVFormat* ofmt = mc->is_video ? OH_VideoDecoder_GetOutputDescription(mc->codec)
                                     : OH_AudioCodec_GetOutputDescription(mc->codec);
    if (!ofmt) return nullptr;
    if (mc->logged_ofmt < 2) {
        mc->logged_ofmt++;
        const char* dump = OH_AVFormat_DumpInfo(ofmt);
        MLOGI("getOutputFormat(is_video=%{public}d, mime=%{public}s): %{public}s",
              mc->is_video ? 1 : 0, mc->mime.c_str(), dump ? dump : "(null)");
    }
    AMediaFormat* wrap = wrap_avformat_copy(ofmt);
    if (wrap) {
        wrap->fallback_mime = mc->is_video ? "video/raw" : "audio/raw";
    }
    OH_AVFormat_Destroy(ofmt);
    return wrap;
}

}  // extern "C"
