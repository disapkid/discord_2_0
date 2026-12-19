#include "video/ffmpeg_encoder.hpp"

#if defined(KRUG_FFMPEG) && (defined(Q_OS_LINUX) || defined(Q_OS_WIN))
#include "domain/stream.hpp"
#include "video/frame_converter.hpp"
#include "video/h264_packet.hpp"
#include "protocol/video_packet.hpp"
#include <QDir>
#include <QThread>
#include <vector>
#ifdef Q_OS_WIN
#include <QCoreApplication>
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
}

namespace screen {
namespace {
enum class Engine { Nvenc, Vaapi, Amf, Qsv, MediaFoundation };

struct Device {
    Engine engine;
    const char* codec;
    const char* label;
    QByteArray node;
    bool webRtc = false;
};

std::vector<Device> devices(bool webRtc) {
#ifdef Q_OS_LINUX
    std::vector<Device> result;
    if (!webRtc)
        result.push_back({Engine::Nvenc, "h264_nvenc", "NVENC", {}});
    // On hybrid machines the first render node need not support H.264 encoding.
    const QDir drm(QStringLiteral("/dev/dri"));
    const auto nodes =
        drm.entryList({QStringLiteral("renderD[0-9]*")}, QDir::System | QDir::NoSymLinks, QDir::Name);
    for (const auto& node : nodes)
        result.push_back({Engine::Vaapi, "h264_vaapi", "VAAPI", drm.filePath(node).toLocal8Bit(), webRtc});
    return result;
#else
    if (webRtc)
        return {};
    // The native NVENC path runs before this class on Windows.
    return {{Engine::Amf, "h264_amf", "AMF", {}},
            {Engine::Qsv, "h264_qsv", "QSV", {}},
            {Engine::MediaFoundation, "h264_mf", "Media Foundation", {}}};
#endif
}

bool configure(AVCodecContext* ctx, const Device& device) {
    const auto set = [ctx](const char* key, const char* value) {
        return ctx->priv_data && av_opt_set(ctx->priv_data, key, value, 0) >= 0;
    };
    switch (device.engine) {
    case Engine::Nvenc:
        return set("preset", "p3") && set("tune", "ull") && set("rc", "cbr") && set("rc-lookahead", "0") &&
               set("zerolatency", "1") && set("delay", "0") && set("forced-idr", "1");
    case Engine::Vaapi: {
        if (!set("async_depth", "1") || av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_VAAPI,
                                                               device.node.constData(), nullptr, 0) < 0)
            return false;
        ctx->hw_frames_ctx = av_hwframe_ctx_alloc(ctx->hw_device_ctx);
        if (!ctx->hw_frames_ctx)
            return false;
        auto* frames = reinterpret_cast<AVHWFramesContext*>(ctx->hw_frames_ctx->data);
        frames->format = ctx->pix_fmt = AV_PIX_FMT_VAAPI;
        frames->sw_format = AV_PIX_FMT_NV12;
        frames->width = ctx->width;
        frames->height = ctx->height;
        frames->initial_pool_size = 6;
        return av_hwframe_ctx_init(ctx->hw_frames_ctx) == 0;
    }
    case Engine::Amf:
        return set("usage", "ultralowlatency") && set("latency", "1") && set("quality", "speed") &&
               set("rc", "cbr") && set("bf", "0");
    case Engine::Qsv:
        return set("async_depth", "1") && set("forced_idr", "1") && set("look_ahead", "0") &&
               av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_QSV, "hw_any", nullptr, 0) == 0;
    case Engine::MediaFoundation:
        // The default Media Foundation encoder can be software. Require a hardware MFT.
        return set("hw_encoding", "1") && set("scenario", "display_remoting") && set("rate_control", "cbr");
    }
    return false;
}
struct Session {
    Device device;
    AVCodecContext* codec = nullptr;
    AVFrame* input = av_frame_alloc();
    AVFrame* surface = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    FrameConverter converter;
    int bitrate;
    qint64 nextPts = 0;
    qint64 lastKey = -1;
    int queued = 0;

    Session(const Device& device, int bitrate) : device(device), bitrate(bitrate) {}
    ~Session() {
        av_packet_free(&packet);
        av_frame_free(&surface);
        av_frame_free(&input);
        avcodec_free_context(&codec);
    }
    bool open() {
        const auto* encoder = avcodec_find_encoder_by_name(device.codec);
        if (!encoder || !input || !surface || !packet)
            return false;
        codec = avcodec_alloc_context3(encoder);
        if (!codec)
            return false;
        codec->width = input->width = stream::width;
        codec->height = input->height = stream::height;
        codec->pix_fmt = AV_PIX_FMT_NV12;
        input->format = AV_PIX_FMT_NV12;
        codec->time_base = {1, stream::fps};
        codec->framerate = {stream::fps, 1};
        codec->bit_rate = codec->rc_max_rate = bitrate;
        codec->rc_buffer_size = bitrate / 2;
        codec->max_b_frames = 0;
        codec->gop_size = stream::keyInterval;
        codec->flags |= AV_CODEC_FLAG_LOW_DELAY;
        codec->profile = device.webRtc ? AV_PROFILE_H264_CONSTRAINED_BASELINE : AV_PROFILE_H264_HIGH;
        if (device.webRtc)
            codec->level = 42; // 120 x 68 macroblocks at 60 fps exceed level 4.1.
        // The RTC receiver uses libyuv's limited-range BT.601 I420ToARGB matrix.
        codec->colorspace = device.webRtc ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_BT709;
        codec->color_range = AVCOL_RANGE_MPEG;
        codec->color_primaries = AVCOL_PRI_BT709;
        codec->color_trc = AVCOL_TRC_BT709;
        return configure(codec, device) && avcodec_open2(codec, encoder, nullptr) == 0 &&
               !codec->has_b_frames && av_frame_get_buffer(input, 32) == 0;
    }

    AVFrame* convert(const QImage& image) {
        const auto matrix = device.webRtc ? FrameConverter::Matrix::Bt601 : FrameConverter::Matrix::Bt709;
        if (av_frame_make_writable(input) < 0 ||
            !converter.toNv12(image, input->data[0], input->linesize[0], input->data[1], input->linesize[1],
                              matrix))
            return nullptr;
        if (device.engine != Engine::Vaapi)
            return input;
        av_frame_unref(surface);
        if (av_hwframe_get_buffer(codec->hw_frames_ctx, surface, 0) < 0 ||
            av_hwframe_transfer_data(surface, input, 0) < 0)
            return nullptr;
        return surface;
    }

    QByteArray output(quint32 sequence, bool key, qint64 nowMs) {
        if (!packet->data || packet->size <= 0 || packet->size > stream::packetLimit - videoHeader ||
            (packet->flags & AV_PKT_FLAG_CORRUPT))
            return {};
        const QByteArrayView data(reinterpret_cast<const char*>(packet->data), packet->size);
        if (device.webRtc) {
            if (checkAccessUnit(data, true, H264Profile::ConstrainedBaseline42))
                lastKey = nowMs;
            else if (key || !checkAccessUnit(data, false))
                return {};
            return data.toByteArray();
        }
        auto result = h264Packet(data, sequence, key);
        // Some Windows drivers return the Annex B SPS/PPS separately from the IDR.
        if (result.isEmpty() && codec->extradata && codec->extradata_size > 0 &&
            codec->extradata_size <= stream::packetLimit - videoHeader - packet->size) {
            QByteArray joined(reinterpret_cast<const char*>(codec->extradata), codec->extradata_size);
            joined.append(data);
            result = h264Packet(joined, sequence, true);
        }
        if (isKeyframe(result))
            lastKey = nowMs;
        return result;
    }

    QByteArray submit(const QImage& image, qint64 nowMs, bool forceKey, quint32 sequence) {
        auto* frame = convert(image);
        if (!frame)
            return {};
        frame->colorspace = codec->colorspace;
        frame->color_range = codec->color_range;
        frame->color_primaries = codec->color_primaries;
        frame->color_trc = codec->color_trc;
        const bool key = forceKey || lastKey < 0 || nowMs - lastKey >= stream::keyIntervalMs;
        // Asynchronous drivers can need another input before returning their first
        // packet. Prime with the same image, bound latency, and discard every older
        // queued picture before handing a new viewer a fresh IDR.
        int discard = key ? queued : 0;
        bool requestIdr = key;
        while (queued <= 2) {
            frame->pts = nextPts++;
            frame->pict_type = requestIdr ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
            frame->flags = requestIdr ? AV_FRAME_FLAG_KEY : 0;
            requestIdr = false;
            if (avcodec_send_frame(codec, frame) < 0)
                return {};
            ++queued;
            av_packet_unref(packet);
            const int rc = avcodec_receive_packet(codec, packet);
            if (rc == AVERROR(EAGAIN)) {
                if (device.engine == Engine::Amf)
                    QThread::msleep(2);
                continue;
            }
            if (rc < 0)
                return {};
            --queued;
            if (discard > 0) {
                --discard;
                continue;
            }
            return output(sequence, key, nowMs);
        }
        return {};
    }
};

} // namespace

struct FfmpegEncoder::State {
    Device device;
    std::unique_ptr<Session> active;

#ifdef Q_OS_WIN
    // FFmpeg opens COM for Media Foundation and closes it on codec teardown.
    // Pool jobs may migrate between threads. Keep only the MFT on a dedicated
    // event loop. The synchronous caller already runs on the encoding worker.
    QThread worker;
    QObject* dispatcher = nullptr;

    ~State() {
        if (dispatcher) {
            worker.quit();
            worker.wait();
        }
    }
#endif

    explicit State(const Device& device) : device(device) {}
    QByteArray encode(const QImage& image, qint64 nowMs, int bitrate, bool key, quint32 sequence) {
        QByteArray result;
        auto submit = [&] {
            // Some encoders only apply a bitrate at initialization.
            if (!active || active->bitrate != bitrate) {
                active.reset();
                active = std::make_unique<Session>(device, bitrate);
                if (!active->open())
                    return;
                key = true;
            }
            result = active->submit(image, nowMs, key, sequence);
        };
#ifdef Q_OS_WIN
        if (device.engine == Engine::MediaFoundation) {
            if (!dispatcher) {
                if (!QCoreApplication::instance())
                    return {};
                worker.start();
                if (!worker.isRunning())
                    return {};
                dispatcher = new QObject;
                dispatcher->moveToThread(&worker);
                QObject::connect(
                    &worker, &QThread::finished, dispatcher, [this] { active.reset(); },
                    Qt::DirectConnection);
                QObject::connect(&worker, &QThread::finished, dispatcher, &QObject::deleteLater);
            }
            QMetaObject::invokeMethod(dispatcher, submit, Qt::BlockingQueuedConnection);
            return result;
        }
#endif
        submit();
        return result;
    }
};

QByteArray FfmpegEncoder::encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey) {
    return encodeFrame(image, nowMs, stream::bitrate(pressure), forceKey, false);
}

bool FfmpegEncoder::vaapiAvailable() {
    return avcodec_find_encoder_by_name("h264_vaapi") && !devices(true).empty();
}

QByteArray FfmpegEncoder::encodeVaapi(const QImage& image, qint64 nowMs, int bitrate, bool forceKey) {
    if (image.size() != QSize(stream::width, stream::height) || bitrate <= 0 || bitrate > stream::bitrate(0))
        return {};
    return encodeFrame(image, nowMs, bitrate, forceKey, true);
}

QByteArray FfmpegEncoder::encodeFrame(const QImage& image, qint64 nowMs, int bitrate, bool forceKey,
                                      bool webRtc) {
    if (image.isNull())
        return {};
    if (state && state->device.webRtc != webRtc)
        state.reset();
    if (state) {
        auto packet = state->encode(image, nowMs, bitrate, forceKey, sequence);
        if (!packet.isEmpty())
            ++sequence;
        else
            state.reset();
        return packet;
    }
    for (const auto& device : devices(webRtc)) {
        if (!avcodec_find_encoder_by_name(device.codec))
            continue;
        auto candidate = std::make_unique<State>(device);
        auto packet = candidate->encode(image, nowMs, bitrate, true, sequence);
        if (packet.isEmpty())
            continue;
        state = std::move(candidate);
        ++sequence;
        return packet;
    }
    return {};
}

QString FfmpegEncoder::name() const {
    return state ? QString::fromLatin1(state->device.label) : QString{};
}
#else
namespace screen {
struct FfmpegEncoder::State {};
QByteArray FfmpegEncoder::encode(const QImage&, qint64, int, bool) {
    return {};
}
bool FfmpegEncoder::vaapiAvailable() {
    return false;
}
QByteArray FfmpegEncoder::encodeVaapi(const QImage&, qint64, int, bool) {
    return {};
}
QString FfmpegEncoder::name() const {
    return {};
}
#endif

FfmpegEncoder::FfmpegEncoder() = default;
FfmpegEncoder::~FfmpegEncoder() = default;
} // namespace screen
