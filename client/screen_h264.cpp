#include "screen_h264.hpp"

#ifdef KRUG_FFMPEG
#include "vp8.hpp"
#include <QtEndian>
#include <libyuv.h>
#include <cstring>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}
#endif

namespace screen {
#ifdef KRUG_FFMPEG
namespace {
constexpr int width = 1920, height = 1080;
constexpr int codedHeight = 1088; // H.264 rounds the picture up to whole 16x16 macroblocks.
constexpr int maxPacket = 1000000;

// Require one Annex B access unit per packet and in-band SPS/PPS at every
// restart. Never trust the wire key flag on its own after a dropped frame.
bool checkAccessUnit(QByteArrayView bytes, bool key) {
    constexpr QByteArrayView prefix("\0\0\1", 3);
    auto pos = bytes.indexOf(prefix);
    if (pos != 0 && !(pos == 1 && bytes.front() == 0))
        return false;
    bool sps = false, pps = false, slice = false;
    int count = 0;
    while (pos >= 0) {
        const auto start = pos + prefix.size();
        pos = bytes.indexOf(prefix, start);
        const auto end = pos < 0 ? bytes.size() : pos;
        if (++count > 128 || end - start < 2)
            return false;
        const auto header = quint8(bytes[start]);
        if (header & 0x80)
            return false;
        switch (header & 31) {
        case 7:
            if (!key || slice)
                return false;
            sps = true;
            break;
        case 8:
            if (!sps || slice)
                return false;
            pps = true;
            break;
        case 1:
        case 5:
            if (((header & 31) == 5) != key || (key && !pps))
                return false;
            // first_mb_in_slice == 0 (Exp-Golomb code 1) starts the picture.
            if (bool(bytes[start + 1] & 0x80) == slice)
                return false;
            slice = true;
            break;
        case 6:  // SEI
        case 9:  // Access unit delimiter
        case 12: // Filler
            break;
        default:
            return false;
        }
    }
    return slice;
}

int getBuffer(AVCodecContext* ctx, AVFrame* frame, int flags) {
    if (frame->format != AV_PIX_FMT_YUV420P || frame->width != width ||
        (frame->height != height && frame->height != codedHeight))
        return AVERROR_INVALIDDATA;
    return avcodec_default_get_buffer2(ctx, frame, flags);
}
} // namespace

bool canDecodeH264() {
    return avcodec_find_decoder_by_name("h264") != nullptr;
}

struct H264Decoder::State {
    AVCodecContext* context = nullptr;
    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    quint32 expected = 0;

    ~State() {
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&context);
    }
    bool open() {
        const auto* codec = avcodec_find_decoder_by_name("h264");
        if (!codec || !frame || !packet)
            return false;
        context = avcodec_alloc_context3(codec);
        if (!context)
            return false;
        context->max_pixels = width * codedHeight;
        context->get_buffer2 = getBuffer;
        context->err_recognition = AV_EF_EXPLODE | AV_EF_BITSTREAM | AV_EF_BUFFER;
        // Frame threading can buffer several frames. Only parallelize slices.
        context->thread_type = FF_THREAD_SLICE;
        context->thread_count = 4;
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
        return frame->format == AV_PIX_FMT_YUV420P && frame->width == width && frame->height == height &&
               frame->pict_type == (key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_P) &&
               bool(frame->flags & AV_FRAME_FLAG_KEY) == key &&
               !(frame->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_INTERLACED)) &&
               !frame->decode_error_flags &&
               (frame->colorspace == AVCOL_SPC_UNSPECIFIED || frame->colorspace == AVCOL_SPC_BT709) &&
               (frame->color_range == AVCOL_RANGE_UNSPECIFIED || frame->color_range == AVCOL_RANGE_MPEG) &&
               frame->data[0] && frame->data[1] && frame->data[2] && frame->linesize[0] >= width &&
               frame->linesize[1] >= width / 2 && frame->linesize[2] >= width / 2;
    }
};

QImage H264Decoder::decode(const QByteArray& packet) {
    auto reject = [this] {
        reset();
        return QImage{};
    };
    if (!isH264(packet) || packet.size() > maxPacket || (packet.at(5) != 0 && packet.at(5) != 1))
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
        if (!state->open())
            return reject();
    }
    if (!state->read(bytes, key))
        return reject();
    auto* f = state->frame;
    QImage image(width, height, QImage::Format_RGB32);
    if (image.isNull() ||
        libyuv::I420ToARGBMatrix(f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2],
                                 f->linesize[2], image.bits(), int(image.bytesPerLine()),
                                 &libyuv::kYuvH709Constants, width, height) != 0)
        return reject();
    av_frame_unref(f);
    state->expected = sequence + 1;
    return image;
}
#else
struct H264Decoder::State {};
bool canDecodeH264() {
    return false;
}
QImage H264Decoder::decode(const QByteArray&) {
    return {};
}
#endif

H264Decoder::H264Decoder() = default;
H264Decoder::~H264Decoder() = default;
void H264Decoder::reset() {
    state.reset();
}
} // namespace screen
