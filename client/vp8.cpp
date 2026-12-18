#include "vp8.hpp"
#include <QtEndian>
#include <QThread>
#include <libyuv.h>
#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_encoder.h>
#include <algorithm>
#include <cstring>

namespace screen {
namespace {
constexpr int width = 1920, height = 1080;
constexpr int maxPacket = 1000000;
constexpr int keyInterval = 45;
constexpr int rateKbps[] = {12000, 8000, 4500};
} // namespace

struct VideoEncoder::State {
    vpx_codec_ctx_t codec{};
    vpx_codec_enc_cfg_t config{};
    vpx_image_t frame{};
    bool allocated = false, started = false, reset = true;
    quint32 sequence = 0;
    qint64 pts = 0, lastKey = -1;
    QImage scaled;
    QSize content;
    ~State() {
        if (started)
            vpx_codec_destroy(&codec);
        if (allocated)
            vpx_img_free(&frame);
    }

    bool init(int rate) {
        if (vpx_codec_enc_config_default(vpx_codec_vp8_cx(), &config, 0) != VPX_CODEC_OK)
            return false;
        config.g_w = width;
        config.g_h = height;
        config.g_timebase = {1, 60};
        config.g_threads = std::clamp(QThread::idealThreadCount() / 2, 2, 8);
        config.g_lag_in_frames = 0;
        config.g_error_resilient = VPX_ERROR_RESILIENT_DEFAULT;
        config.rc_end_usage = VPX_CBR;
        config.rc_target_bitrate = rate;
        config.rc_min_quantizer = 4;
        config.rc_max_quantizer = 56;
        config.rc_buf_initial_sz = 300;
        config.rc_buf_optimal_sz = 400;
        config.rc_buf_sz = 700;
        config.rc_dropframe_thresh = 0;
        config.rc_resize_allowed = 0;
        config.kf_mode = VPX_KF_DISABLED;
        config.kf_max_dist = keyInterval;
        if (!vpx_img_alloc(&frame, VPX_IMG_FMT_I420, width, height, 32))
            return false;
        allocated = true;
        if (vpx_codec_enc_init(&codec, vpx_codec_vp8_cx(), &config, 0) != VPX_CODEC_OK)
            return false;
        started = true;
        return vpx_codec_control(&codec, VP8E_SET_CPUUSED, -12) == VPX_CODEC_OK &&
               vpx_codec_control(&codec, VP8E_SET_TOKEN_PARTITIONS, int(VP8_FOUR_TOKENPARTITION)) ==
                   VPX_CODEC_OK &&
               vpx_codec_control(&codec, VP8E_SET_SCREEN_CONTENT_MODE, 1u) == VPX_CODEC_OK &&
               vpx_codec_control(&codec, VP8E_SET_MAX_INTRA_BITRATE_PCT, 800u) == VPX_CODEC_OK;
    }

    bool convert(const QImage& input) {
        if (input.isNull())
            return false;
        // RGB32 is BGRA in memory on all three supported little-endian platforms.
        const bool compatible = input.format() == QImage::Format_RGB32 ||
                                input.format() == QImage::Format_ARGB32 ||
                                input.format() == QImage::Format_ARGB32_Premultiplied;
        QImage src = compatible ? input : input.convertToFormat(QImage::Format_RGB32);
        if (src.isNull())
            return false;
        QSize size = src.size().scaled(width, height, Qt::KeepAspectRatio);
        int w = std::max(2, size.width() & ~1), h = std::max(2, size.height() & ~1);
        if (src.width() != w || src.height() != h) {
            if (scaled.size() != QSize(w, h))
                scaled = QImage(w, h, QImage::Format_RGB32);
            if (scaled.isNull() || libyuv::ARGBScale(src.constBits(), int(src.bytesPerLine()), src.width(),
                                                     src.height(), scaled.bits(), int(scaled.bytesPerLine()),
                                                     w, h, libyuv::kFilterBilinear) != 0)
                return false;
            src = scaled;
        }
        if (content != src.size()) {
            content = src.size();
            // Clear old pixels, including letterbox bars, whenever the source resizes.
            for (int plane = 0; plane < 3; ++plane)
                std::memset(frame.planes[plane], plane ? 128 : 16,
                            size_t(frame.stride[plane]) * (plane ? height / 2 : height));
            reset = true;
        }
        int x = ((width - w) / 2) & ~1, y = ((height - h) / 2) & ~1;
        return libyuv::ARGBToI420(
                   src.constBits(), int(src.bytesPerLine()), frame.planes[0] + y * frame.stride[0] + x,
                   frame.stride[0], frame.planes[1] + (y / 2) * frame.stride[1] + x / 2, frame.stride[1],
                   frame.planes[2] + (y / 2) * frame.stride[2] + x / 2, frame.stride[2], w, h) == 0;
    }
};

VideoEncoder::VideoEncoder() = default;
VideoEncoder::~VideoEncoder() = default;
QByteArray VideoEncoder::encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey) {
    const unsigned rate = rateKbps[std::clamp(pressure, 0, 2)];
    if (!state) {
        auto s = std::make_unique<State>();
        if (!s->init(rate))
            return {};
        state = std::move(s);
    }
    auto& s = *state;
    if (s.config.rc_target_bitrate != rate) {
        auto cfg = s.config;
        cfg.rc_target_bitrate = rate;
        if (vpx_codec_enc_config_set(&s.codec, &cfg) == VPX_CODEC_OK)
            s.config = cfg;
    }
    if (!s.convert(image))
        return {};
    bool key = forceKey || s.reset || nowMs - s.lastKey >= 750;
    s.reset = true;
    if (vpx_codec_encode(&s.codec, &s.frame, s.pts++, 1, key ? VPX_EFLAG_FORCE_KF : 0, VPX_DL_REALTIME) !=
        VPX_CODEC_OK)
        return {};
    vpx_codec_iter_t iter = nullptr;
    while (const auto* pkt = vpx_codec_get_cx_data(&s.codec, &iter)) {
        if (pkt->kind != VPX_CODEC_CX_FRAME_PKT)
            continue;
        const auto& f = pkt->data.frame;
        if (!f.buf || !f.sz || f.sz > maxPacket - videoHeader)
            return {};
        const bool isKey = (f.flags & VPX_FRAME_IS_KEY) != 0;
        if (isKey)
            s.lastKey = nowMs;
        QByteArray data(videoHeader + int(f.sz), Qt::Uninitialized);
        data[0] = 2;
        std::memcpy(data.data() + 1, "KVP8", 4);
        data[5] = isKey ? 1 : 0;
        qToLittleEndian<quint32>(s.sequence++, data.data() + 6);
        std::memcpy(data.data() + videoHeader, f.buf, f.sz);
        s.reset = false;
        return data;
    }
    return {};
}

struct VideoDecoder::State {
    vpx_codec_ctx_t codec{};
    quint32 expected = 0;
    bool started = false;
    ~State() {
        if (started)
            vpx_codec_destroy(&codec);
    }
};

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() = default;
void VideoDecoder::reset() {
    state.reset();
}
QImage VideoDecoder::decode(const QByteArray& packet) {
    auto reject = [this] {
        reset();
        return QImage{};
    };
    if (!isVp8(packet) || packet.size() > maxPacket || packet.size() < videoHeader + 3)
        return reject();
    const auto* data = reinterpret_cast<const unsigned char*>(packet.constData() + videoHeader);
    const auto length = unsigned(packet.size() - videoHeader);
    const bool key = (data[0] & 1) == 0;
    const auto sequence = qFromLittleEndian<quint32>(packet.constData() + 6);
    // Inspect the actual VP8 tag and dimensions before libvpx can allocate a frame.
    if (packet.at(5) != (key ? 1 : 0) || !(data[0] & 0x10))
        return reject();
    if (key) {
        vpx_codec_stream_info_t info{};
        info.sz = sizeof(info);
        if (vpx_codec_peek_stream_info(vpx_codec_vp8_dx(), data, length, &info) != VPX_CODEC_OK ||
            !info.is_kf || info.w != width || info.h != height)
            return reject();
        if (!state) {
            auto s = std::make_unique<State>();
            vpx_codec_dec_cfg_t cfg{};
            cfg.threads = 4;
            cfg.w = width;
            cfg.h = height;
            if (vpx_codec_dec_init(&s->codec, vpx_codec_vp8_dx(), &cfg, 0) != VPX_CODEC_OK)
                return reject();
            s->started = true;
            state = std::move(s);
        }
    } else if (!state || sequence != state->expected) {
        // Never paint a predicted frame against the wrong reference after a gap.
        return reject();
    }
    if (vpx_codec_decode(&state->codec, data, length, nullptr, 0) != VPX_CODEC_OK)
        return reject();
    state->expected = sequence + 1;
    vpx_codec_iter_t iter = nullptr;
    auto* out = vpx_codec_get_frame(&state->codec, &iter);
    if (!out || out->d_w != width || out->d_h != height || out->fmt != VPX_IMG_FMT_I420)
        return reject();
    QImage image(width, height, QImage::Format_RGB32);
    if (image.isNull() ||
        libyuv::I420ToARGB(out->planes[0], out->stride[0], out->planes[1], out->stride[1], out->planes[2],
                           out->stride[2], image.bits(), int(image.bytesPerLine()), width, height) != 0)
        return reject();
    return image;
}
} // namespace screen
