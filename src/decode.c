#include "decode.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avstring.h>
#include <libavutil/cpu.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

#define CACHE_SIZE 128

struct Decoder {
    AVFormatContext *fmt;
    AVCodecContext *codec;
    AVStream *stream;
    AVPacket *pkt;
    AVFrame *frame, *download; // download: a GPU frame copied to memory
    struct SwsContext *sws;
    int box_w, box_h, rotation; // rotation: clockwise degrees, 0/90/180/270
    double start, duration, last_key; // last_key: time of the last keyframe used
    double seek_back; // how far before t the last seek had to aim
    AbortFn abort_fn;
    void *abort_ctx;
    struct { int64_t pts; unsigned used; Thumb *thumb; } cache[CACHE_SIZE];
    unsigned clock;
};

static Thumb *thumb_new(int w, int h) {
    Thumb *t = malloc(sizeof *t + (size_t)w * h * 4);
    if (t) { t->w = w; t->h = h; t->time = 0; }
    return t;
}

static Thumb *thumb_copy(const Thumb *s) {
    Thumb *t = thumb_new(s->w, s->h);
    if (t) memcpy(t, s, sizeof *t + (size_t)s->w * s->h * 4);
    return t;
}

// ---- HDR to SDR ----
// Without this, HDR films give flat grey thumbnails.

static float eotf[2][4096]; // PQ and HLG code value -> linear, 1.0 = SDR white
static uint8_t to_srgb[4096];

static void init_hdr(void) {
    static int done;
    if (done) return;
    done = 1;
    for (int i = 0; i < 4096; i++) {
        double e = i / 4095.0, p = pow(e, 1 / 78.84375);
        double num = p - 0.8359375 > 0 ? p - 0.8359375 : 0;
        eotf[0][i] = (float)(pow(num / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125) * 10000 / 203);
        double s = e <= 0.5 ? e * e / 3 : (exp((e - 0.55991073) / 0.17883277) + 0.28466892) / 12;
        eotf[1][i] = (float)(pow(s, 1.2) * 1000 / 203);
        to_srgb[i] = (uint8_t)lrint(255 * (e <= 0.0031308 ? 12.92 * e : 1.055 * pow(e, 1 / 2.4) - 0.055));
    }
}

static uint8_t encode(float v) {
    return to_srgb[v <= 0 ? 0 : v >= 1 ? 4095 : (int)(v * 4095 + 0.5f)];
}

static void tonemap_row(const uint16_t *in, uint32_t *out, int w, const float *lut) {
    for (int x = 0; x < w; x++, in += 4) {
        float r = lut[in[0] >> 4], g = lut[in[1] >> 4], b = lut[in[2] >> 4];
        float peak = r > g ? (r > b ? r : b) : (g > b ? g : b);
        if (peak > 0.6f) { // leave midtones alone, roll off highlights
            float over = peak - 0.6f, k = (0.6f + 0.4f * over / (over + 0.4f)) / peak;
            r *= k; g *= k; b *= k;
        }
        // BT.2020 to BT.709 primaries
        uint8_t R = encode(1.6605f * r - 0.5876f * g - 0.0728f * b);
        uint8_t G = encode(-0.1246f * r + 1.1329f * g - 0.0083f * b);
        uint8_t B = encode(-0.0182f * r - 0.1006f * g + 1.1187f * b);
        out[x] = 0xFF000000u | R << 16 | G << 8 | B;
    }
}

// ---- Frame to thumbnail ----

static Thumb *rotate(Thumb *s, int deg) {
    if (!s || !deg) return s;
    Thumb *t = deg == 180 ? thumb_new(s->w, s->h) : thumb_new(s->h, s->w);
    if (t) for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) {
        int tx = deg == 90 ? s->h - 1 - y : deg == 180 ? s->w - 1 - x : y;
        int ty = deg == 90 ? x : deg == 180 ? s->h - 1 - y : s->w - 1 - x;
        t->px[ty * t->w + tx] = s->px[y * s->w + x];
    }
    free(s);
    return t;
}

static Thumb *convert(Decoder *d, AVFrame *f) {
    if (f->format == AV_PIX_FMT_D3D11) {
        av_frame_unref(d->download);
        if (av_hwframe_transfer_data(d->download, f, 0) < 0 || av_frame_copy_props(d->download, f) < 0) return NULL;
        f = d->download;
    }
    AVRational sar = av_guess_sample_aspect_ratio(d->fmt, d->stream, f);
    double dw = f->width * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1), dh = f->height;
    int sideways = d->rotation % 180 != 0;
    double bw = sideways ? d->box_h : d->box_w, bh = sideways ? d->box_w : d->box_h;
    double k = fmin(bw / dw, bh / dh);
    int w = (int)fmax(8, lrint(dw * k)), h = (int)fmax(8, lrint(dh * k));

    int hdr = f->color_trc == AVCOL_TRC_SMPTE2084 ? 0 : f->color_trc == AVCOL_TRC_ARIB_STD_B67 ? 1 : -1;
    d->sws = sws_getCachedContext(d->sws, f->width, f->height, f->format, w, h,
                                  hdr >= 0 ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_BGRA,
                                  SWS_BILINEAR, NULL, NULL, NULL);
    if (!d->sws) return NULL;
    int space = f->colorspace;
    if (space == AVCOL_SPC_UNSPECIFIED || space == AVCOL_SPC_RGB)
        space = f->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    sws_setColorspaceDetails(d->sws, sws_getCoefficients(space), f->color_range == AVCOL_RANGE_JPEG,
                             sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);

    Thumb *t = thumb_new(w, h);
    if (!t) return NULL;
    // swscale may write past the visible width, so give it padded rows.
    int stride = (w * (hdr >= 0 ? 8 : 4) + 63) & ~63;
    uint8_t *tmp = av_malloc((size_t)stride * h + 64);
    if (!tmp) { free(t); return NULL; }
    uint8_t *dst[4] = {tmp};
    int dst_stride[4] = {stride};
    int ok = sws_scale(d->sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, dst_stride) > 0;
    if (ok && hdr >= 0) init_hdr();
    for (int y = 0; ok && y < h; y++) {
        if (hdr >= 0) tonemap_row((uint16_t *)(tmp + y * stride), t->px + y * w, w, eotf[hdr]);
        else for (int x = 0; x < w; x++) t->px[y * w + x] = ((uint32_t *)(tmp + y * stride))[x] | 0xFF000000u;
    }
    av_free(tmp);
    if (!ok) { free(t); return NULL; }
    return rotate(t, d->rotation);
}

// ---- Opening ----

static int interrupted(void *p) {
    Decoder *d = p;
    return d->abort_fn && d->abort_fn(d->abort_ctx);
}

// Use the GPU if it supports this video, otherwise carry on in software.
static enum AVPixelFormat pick_format(AVCodecContext *c, const enum AVPixelFormat *list) {
    for (const enum AVPixelFormat *f = list; *f != AV_PIX_FMT_NONE; f++)
        if (*f == AV_PIX_FMT_D3D11) return *f;
    return avcodec_default_get_format(c, list);
}

Decoder *dec_open(const char *path, int box_w, int box_h, AbortFn abort_fn, void *ctx) {
    av_log_set_level(AV_LOG_QUIET);
    Decoder *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->box_w = box_w; d->box_h = box_h;
    d->abort_fn = abort_fn; d->abort_ctx = ctx;
    d->last_key = -1;
    if (!(d->fmt = avformat_alloc_context())) goto fail;
    d->fmt->interrupt_callback.callback = interrupted;
    d->fmt->interrupt_callback.opaque = d;

    char *url = av_asprintf("file:%s", path);
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "protocol_whitelist", "file", 0); // never touch the network
    av_dict_set(&opts, "probesize", "2000000", 0);
    int err = avformat_open_input(&d->fmt, url, NULL, &opts);
    av_dict_free(&opts);
    av_free(url);
    if (err < 0) goto fail;
    d->fmt->max_analyze_duration = AV_TIME_BASE;
    if (avformat_find_stream_info(d->fmt, NULL) < 0) goto fail;

    const AVCodec *codec = NULL;
    int i = av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (i < 0) goto fail;
    d->stream = d->fmt->streams[i];
    if (d->stream->disposition & AV_DISPOSITION_ATTACHED_PIC) goto fail; // cover art
    for (unsigned s = 0; s < d->fmt->nb_streams; s++)
        if ((int)s != i) d->fmt->streams[s]->discard = AVDISCARD_ALL;
    if (d->fmt->duration <= 0) goto fail; // cannot map the seekbar to a time
    d->duration = d->fmt->duration / (double)AV_TIME_BASE;
    d->start = d->fmt->start_time != AV_NOPTS_VALUE ? d->fmt->start_time / (double)AV_TIME_BASE : 0;

    const AVPacketSideData *sd = av_packet_side_data_get(
        d->stream->codecpar->coded_side_data, d->stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (sd && sd->size >= 36) {
        double ccw = av_display_rotation_get((const int32_t *)sd->data);
        if (!isnan(ccw)) d->rotation = (((int)lrint(-ccw / 90) * 90) % 360 + 360) % 360;
    }

    if (!(d->codec = avcodec_alloc_context3(codec))) goto fail;
    if (avcodec_parameters_to_context(d->codec, d->stream->codecpar) < 0) goto fail;
    d->codec->pkt_timebase = d->stream->time_base;
    d->codec->flags2 |= AV_CODEC_FLAG2_FAST;
    int threads = av_cpu_count() / 2;
    d->codec->thread_count = threads < 1 ? 1 : threads > 8 ? 8 : threads;
    // Starting the GPU costs more than it saves below about 1080p.
    if (d->stream->codecpar->height > 1200 && !getenv("THUMBFAST_NO_GPU") &&
        av_hwdevice_ctx_create(&d->codec->hw_device_ctx, AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0) >= 0)
        d->codec->get_format = pick_format;
    if (avcodec_open2(d->codec, codec, NULL) < 0) goto fail;
    d->pkt = av_packet_alloc();
    d->frame = av_frame_alloc();
    d->download = av_frame_alloc();
    if (!d->pkt || !d->frame || !d->download) goto fail;
    return d;
fail:
    dec_close(d);
    return NULL;
}

void dec_close(Decoder *d) {
    if (!d) return;
    for (int i = 0; i < CACHE_SIZE; i++) free(d->cache[i].thumb);
    sws_freeContext(d->sws);
    av_frame_free(&d->frame);
    av_frame_free(&d->download);
    av_packet_free(&d->pkt);
    avcodec_free_context(&d->codec);
    avformat_close_input(&d->fmt);
    free(d);
}

double dec_duration(const Decoder *d) { return d->duration; }

// ---- Seeking ----

static double to_time(Decoder *d, int64_t ts) {
    return ts == AV_NOPTS_VALUE ? NAN : ts * av_q2d(d->stream->time_base) - d->start;
}

static int64_t packet_ts(const AVPacket *p) { return p->pts != AV_NOPTS_VALUE ? p->pts : p->dts; }

static int seek(Decoder *d, double t) {
    avcodec_flush_buffers(d->codec);
    int64_t ts = llrint((t + d->start) / av_q2d(d->stream->time_base));
    if (av_seek_frame(d->fmt, d->stream->index, ts, AVSEEK_FLAG_BACKWARD) >= 0) return 1;
    return av_seek_frame(d->fmt, d->stream->index, ts, 0) >= 0;
}

static Thumb *cache_get(Decoder *d, int64_t pts) {
    for (int i = 0; i < CACHE_SIZE; i++)
        if (d->cache[i].thumb && d->cache[i].pts == pts) {
            d->cache[i].used = ++d->clock;
            return thumb_copy(d->cache[i].thumb);
        }
    return NULL;
}

static void cache_put(Decoder *d, int64_t pts, const Thumb *t) {
    int slot = 0;
    for (int i = 0; i < CACHE_SIZE; i++) {
        if (!d->cache[i].thumb) { slot = i; break; }
        if (d->cache[i].used < d->cache[slot].used) slot = i;
    }
    free(d->cache[slot].thumb);
    d->cache[slot].thumb = thumb_copy(t);
    d->cache[slot].pts = pts;
    d->cache[slot].used = ++d->clock;
}

static Thumb *keyframe_from(Decoder *d, double t) {
    if (!seek(d, t)) return NULL;
    d->codec->skip_loop_filter = AVDISCARD_ALL;
    d->codec->skip_frame = AVDISCARD_DEFAULT;
    Thumb *out = NULL;
    // Some files mark no keyframes at all. After a while, take any frame.
    for (int seen = 0; !out && seen < 1000 && !interrupted(d);) {
        if (av_read_frame(d->fmt, d->pkt) < 0) break;
        int usable = d->pkt->stream_index == d->stream->index &&
                     (++seen > 300 || (d->pkt->flags & AV_PKT_FLAG_KEY));
        if (usable) {
            int64_t pts = packet_ts(d->pkt);
            if (pts != AV_NOPTS_VALUE) d->last_key = to_time(d, pts);
            if (pts != AV_NOPTS_VALUE && (out = cache_get(d, pts))) { av_packet_unref(d->pkt); break; }
            // Send one packet, then drain, so no later packets are needed.
            if (avcodec_send_packet(d->codec, d->pkt) >= 0) {
                avcodec_send_packet(d->codec, NULL);
                if (avcodec_receive_frame(d->codec, d->frame) >= 0) {
                    out = convert(d, d->frame);
                    if (out) {
                        double at = to_time(d, d->frame->best_effort_timestamp);
                        out->time = isnan(at) ? t : at;
                        if (pts != AV_NOPTS_VALUE) cache_put(d, pts, out);
                    }
                    av_frame_unref(d->frame);
                }
            }
            avcodec_flush_buffers(d->codec);
        }
        av_packet_unref(d->pkt);
    }
    return out;
}

Thumb *dec_keyframe(Decoder *d, double t) {
    // Files without an index (.ts, .mpg) can land after t, or find nothing
    // near the end. Step back until there is a keyframe before t.
    Thumb *out = NULL;
    d->seek_back = 0;
    for (double back = 0; back <= 8 && !interrupted(d); back = back ? back * 2 : 1) {
        Thumb *next = keyframe_from(d, fmax(0, t - back));
        if (next) {
            free(out);
            out = next;
            d->seek_back = back;
            if (d->last_key <= t + 0.001) break;
        }
        if (t - back <= 0) break;
    }
    return out;
}

Thumb *dec_exact(Decoder *d, double t, double budget) {
    AVRational fps = av_guess_frame_rate(d->fmt, d->stream, NULL);
    double half = fps.num > 0 && fps.den > 0 ? 0.5 / av_q2d(fps) : 0.02;
    if (d->last_key >= 0 && fabs(t - d->last_key) <= half) return NULL;
    if (!seek(d, fmax(0, t - d->seek_back))) return NULL;
    d->codec->skip_loop_filter = AVDISCARD_NONREF;
    int64_t deadline = av_gettime_relative() + (int64_t)(budget * 1e6);
    AVFrame *best = av_frame_alloc();
    double best_time = NAN;
    int eof = 0, done = 0;
    while (best && !done) {
        if (interrupted(d)) { av_frame_free(&best); return NULL; }
        if (!eof) {
            if (av_read_frame(d->fmt, d->pkt) < 0) {
                eof = 1;
                avcodec_send_packet(d->codec, NULL);
            } else {
                if (d->pkt->stream_index == d->stream->index) {
                    // Frames nothing depends on can be skipped until close to t.
                    double at = to_time(d, packet_ts(d->pkt));
                    d->codec->skip_frame = at < t - 0.5 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
                    avcodec_send_packet(d->codec, d->pkt);
                }
                av_packet_unref(d->pkt);
            }
        }
        int err;
        while (!done && (err = avcodec_receive_frame(d->codec, d->frame)) >= 0) {
            double at = to_time(d, d->frame->best_effort_timestamp);
            if (isnan(best_time) || at <= t + half) {
                av_frame_unref(best);
                av_frame_move_ref(best, d->frame);
                best_time = at;
            } else av_frame_unref(d->frame);
            done = at >= t - half;
        }
        if (eof) done = 1;
        if (av_gettime_relative() > deadline) done = 1;
    }
    // Broken timestamps can lead away from t. Then the keyframe is the better picture.
    double allowed = d->last_key >= 0 ? fabs(t - d->last_key) : 10;
    int usable = best && best->width && !(fabs(best_time - t) > allowed + half);
    Thumb *out = usable ? convert(d, best) : NULL;
    if (out) out->time = isnan(best_time) ? t : best_time;
    av_frame_free(&best);
    return out;
}
