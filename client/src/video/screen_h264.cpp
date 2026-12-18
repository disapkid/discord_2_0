#include "video/screen_h264.hpp"

#ifdef KRUG_FFMPEG
#include "domain/stream.hpp"
#include "protocol/video_packet.hpp"
#include "video/h264_packet.hpp"
#include <QtEndian>
#include <libyuv.h>
#include <cstring>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}
#endif

namespace screen {
#ifdef KRUG_FFMPEG
namespace {
using stream::width;
using stream::height;
constexpr int codedHeight = (height + 15) & ~15;

constexpr AVHWDeviceType devices[] = {
#ifdef Q_OS_WIN
    AV_HWDEVICE_TYPE_D3D11VA,
#elif defined(Q_OS_LINUX)
    AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_CUDA,
#endif
    AV_HWDEVICE_TYPE_NONE
};

// Enforce the decoded and coded dimensions before FFmpeg allocates a surface
// pool. The hardware pixel format alone need not imply 8-bit 4:2:0.
AVPixelFormat selectFormat(AVCodecContext* ctx, const AVPixelFormat* choices) {
    if (ctx->width != width || ctx->height != height || ctx->coded_width != width ||
        ctx->coded_height != codedHeight || ctx->sw_pix_fmt != AV_PIX_FMT_YUV420P)
        return AV_PIX_FMT_NONE;
    const auto wanted = *static_cast<const AVPixelFormat*>(ctx->opaque);
    for (; *choices != AV_PIX_FMT_NONE; ++choices)
        if (*choices == wanted)
            return wanted;
    return AV_PIX_FMT_NONE;
}

int getBuffer(AVCodecContext* ctx, AVFrame* frame, int flags) {
    if (frame->format != *static_cast<const AVPixelFormat*>(ctx->opaque) || frame->width != width ||
        (frame->height != height && frame->height != codedHeight))
        return AVERROR_INVALIDDATA;
    return avcodec_default_get_buffer2(ctx, frame, flags);
}

AVPixelFormat deviceFormat(const AVCodec* codec, AVHWDeviceType device) {
    for (int i = 0; const auto* cfg = avcodec_get_hw_config(codec, i); ++i)
        if (cfg->device_type == device && (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
            return cfg->pix_fmt;
    return AV_PIX_FMT_NONE;
}

struct Decoder {
    AVCodecContext* context = nullptr;
    AVFrame* frame = av_frame_alloc();
    AVFrame* download = nullptr;
    AVPacket* packet = av_packet_alloc();
    AVHWDeviceType device = AV_HWDEVICE_TYPE_NONE;
    AVPixelFormat format = AV_PIX_FMT_YUV420P;

    Decoder() = default;
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    ~Decoder() {
        av_packet_free(&packet);
        av_frame_free(&download);
        av_frame_free(&frame);
        avcodec_free_context(&context);
    }

    bool open(AVHWDeviceType type) {
        const auto* codec = avcodec_find_decoder_by_name("h264");
        if (!codec || !frame || !packet)
            return false;
        context = avcodec_alloc_context3(codec);
        if (!context)
            return false;
        device = type;
        if (device != AV_HWDEVICE_TYPE_NONE) {
            format = deviceFormat(codec, device);
            if (format == AV_PIX_FMT_NONE ||
                av_hwdevice_ctx_create(&context->hw_device_ctx, device, nullptr, nullptr, 0) < 0)
                return false;
            download = av_frame_alloc();
            if (!download)
                return false;
        }
        context->max_pixels = width * codedHeight;
        context->opaque = &format;
        context->get_format = selectFormat;
        context->get_buffer2 = getBuffer;
        context->err_recognition = AV_EF_EXPLODE | AV_EF_BITSTREAM | AV_EF_BUFFER;
        // Never introduce frame threading or a second queue of pending pictures.
        context->thread_type = FF_THREAD_SLICE;
        context->thread_count = download ? 1 : 4;
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        return avcodec_open2(context, codec, nullptr) == 0;
    }

    bool read(QByteArrayView bytes, bool key) {
        // av_new_packet provides FFmpeg's required zero padding at the end.
        if (av_new_packet(packet, int(bytes.size())) < 0)
            return false;
        std::memcpy(packet->data, bytes.data(), bytes.size());
        const int sent = avcodec_send_packet(context, packet);
        av_packet_unref(packet);
        if (sent < 0 || avcodec_receive_frame(context, frame) < 0)
            return false;
        return frame->format == format && frame->width == width && frame->height == height &&
               frame->pict_type == (key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_P) &&
               bool(frame->flags & AV_FRAME_FLAG_KEY) == key &&
               !(frame->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_INTERLACED)) &&
               !frame->decode_error_flags &&
               (frame->colorspace == AVCOL_SPC_UNSPECIFIED || frame->colorspace == AVCOL_SPC_BT709) &&
               (frame->color_range == AVCOL_RANGE_UNSPECIFIED || frame->color_range == AVCOL_RANGE_MPEG);
    }

    QImage image() {
        // Check metadata on the original AVFrame above. The transfer only copies
        // pixels. Reuse its destination, keeping the driver's per-plane strides.
        const AVFrame* src = frame;
        if (download) {
            if (!frame->hw_frames_ctx || av_hwframe_transfer_data(download, frame, 0) < 0)
                return {};
            src = download;
        }
        if (src->width != width || src->height != height || !src->data[0] || !src->data[1] ||
            src->linesize[0] < width)
            return {};
        QImage out(width, height, QImage::Format_RGB32);
        if (out.isNull())
            return {};
        if (src->format == AV_PIX_FMT_NV12 && src->linesize[1] >= width) {
            if (libyuv::NV12ToARGBMatrix(src->data[0], src->linesize[0], src->data[1], src->linesize[1],
                                         out.bits(), int(out.bytesPerLine()), &libyuv::kYuvH709Constants,
                                         width, height) != 0)
                return {};
        } else if (src->format == AV_PIX_FMT_YUV420P && src->data[2] &&
                   src->linesize[1] >= width / 2 && src->linesize[2] >= width / 2) {
            if (libyuv::I420ToARGBMatrix(src->data[0], src->linesize[0], src->data[1], src->linesize[1],
                                         src->data[2], src->linesize[2], out.bits(), int(out.bytesPerLine()),
                                         &libyuv::kYuvH709Constants, width, height) != 0)
                return {};
        } else {
            return {};
        }
        av_frame_unref(frame);
        return out;
    }
};
} // namespace

bool canDecodeH264() {
    return avcodec_find_decoder_by_name("h264") != nullptr;
}

struct H264Decoder::State {
    Decoder cpu;
    std::unique_ptr<Decoder> gpu;
    quint32 expected = 0;

    QImage tryDevices(QByteArrayView bytes) {
        for (auto type : devices) {
            if (type == AV_HWDEVICE_TYPE_NONE)
                break;
            auto candidate = std::make_unique<Decoder>();
            if (!candidate->open(type) || !candidate->read(bytes, true))
                continue;
            auto result = candidate->image();
            if (!result.isNull()) {
                gpu = std::move(candidate);
                return result;
            }
        }
        return {};
    }
};

QImage H264Decoder::decode(const QByteArray& packet) {
    auto reject = [this] {
        state.reset();
        return QImage{};
    };
    if (!isH264(packet) || packet.size() > stream::packetLimit || (packet.at(5) != 0 && packet.at(5) != 1))
        return reject();
    const bool key = packet.at(5) == 1;
    const auto sequence = qFromLittleEndian<quint32>(packet.constData() + 6);
    if (!key && (!state || sequence != state->expected))
        return reject();
    const auto bytes = QByteArrayView(packet).sliced(videoHeader);
    if (!checkAccessUnit(bytes, key))
        return reject();
    if (!state) {
        state = std::make_unique<State>();
        if (!state->cpu.open(AV_HWDEVICE_TYPE_NONE))
            return reject();
    }
    // Some GPU drivers conceal a truncated IDR. Validate the restart on CPU
    // before submitting it to the device, retaining it for immediate fallback.
    // In a healthy GPU session, only keyframes go through the CPU decoder.
    if ((key || cpuOnly) && !state->cpu.read(bytes, key))
        return reject();
    QImage result;
    if (!cpuOnly) {
        if (!state->gpu)
            result = state->tryDevices(bytes);
        else if (state->gpu->read(bytes, key))
            result = state->gpu->image();
        if (result.isNull()) {
            cpuOnly = true;
            state->gpu.reset();
            // The CPU cannot predict from the GPU's missing references. The
            // existing stream repair request supplies the next independent IDR.
            if (!key)
                return reject();
        } else if (key) {
            av_frame_unref(state->cpu.frame);
        }
    }
    if (cpuOnly)
        result = state->cpu.image();
    if (result.isNull())
        return reject();
    state->expected = sequence + 1;
    return result;
}

QString H264Decoder::name() const {
    if (state && state->gpu) {
        switch (state->gpu->device) {
        case AV_HWDEVICE_TYPE_D3D11VA:
            return QStringLiteral("H.264 · D3D11VA");
        case AV_HWDEVICE_TYPE_VAAPI:
            return QStringLiteral("H.264 · VAAPI");
        case AV_HWDEVICE_TYPE_CUDA:
            return QStringLiteral("H.264 · NVDEC");
        default:
            break;
        }
    }
    return QStringLiteral("H.264 · CPU");
}
#else
struct H264Decoder::State {};
bool canDecodeH264() {
    return false;
}
QImage H264Decoder::decode(const QByteArray&) {
    return {};
}
QString H264Decoder::name() const {
    return {};
}
#endif

H264Decoder::H264Decoder() = default;
H264Decoder::~H264Decoder() = default;
void H264Decoder::reset() {
    state.reset();
    cpuOnly = false;
}
} // namespace screen
