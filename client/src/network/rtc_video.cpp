#include "network/detail/rtc_video.hpp"
#include <libyuv.h>
#include <algorithm>

namespace rtc {
using livekit::VideoBufferType;
using livekit::VideoFrame;

void ScreenRate::update(const livekit::EncodedVideoSource::RateControl& feedback, int profileFps) {
    // SetRates reports measured input FPS. Feeding it back as a cap compounds
    // jitter and prevents recovery after a still. The profile sets the cap.
    const auto target = feedback.target_bitrate_bps;
    // The SDK delivers new feedback only while sending. Keep a low-rate
    // probe during a pause so that recovery does not wait forever.
    int delay = profileFps > 0 && profileFps < maxFps ? 1000 / profileFps : 0;
    if (target == 0)
        delay = 1000;
    if (delay < interval)
        nextFrame = 0;
    interval = delay;
    constexpr int step = 250000;
    desired = int(std::clamp<quint64>(target, step, maximum)) / step * step;
}

bool ScreenRate::send(qint64 now, bool key) {
    if (now < nextFrame && !key)
        return false;
    // Retain a pending update even if the SDK does not repeat the same target.
    if (now >= adjustAt && (desired < bitrate * 0.8 || desired > bitrate * 1.2)) {
        bitrate = desired;
        adjustAt = now + 1500;
    }
    nextFrame = now + interval;
    return true;
}

bool validSize(int width, int height) {
    return width > 0 && height > 0 && width <= 1920 && height <= 1920 && width * height <= 1920 * 1080;
}

bool prepareFrame(const QImage& image, VideoFrame& frame) {
    const int w = image.width(), h = image.height();
    if (!validSize(w, h))
        return false;

    // libyuv names the channels in register order. Qt RGB32 on little-endian
    // machines is BGRA in memory. Unpremultiply other formats through Qt.
    const bool bgra = Q_BYTE_ORDER == Q_LITTLE_ENDIAN &&
                      (image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32);
    const bool rgba = image.format() == QImage::Format_RGBA8888 || image.format() == QImage::Format_RGBX8888;
    const QImage src = bgra || rgba ? image : image.convertToFormat(QImage::Format_RGBA8888);
    if (src.isNull())
        return false;

    // captureFrame borrows the buffer only for the duration of its synchronous call.
    if (frame.width() != w || frame.height() != h || frame.type() != VideoBufferType::I420)
        frame = VideoFrame::create(w, h, VideoBufferType::I420);
    const int stride = (w + 1) / 2;
    auto* y = frame.data();
    auto* u = y + w * h;
    auto* v = u + stride * ((h + 1) / 2);
    const auto convert = bgra ? libyuv::ARGBToI420 : libyuv::ABGRToI420;
    return convert(src.constBits(), int(src.bytesPerLine()), y, w, u, stride, v, stride, w, h) == 0;
}

QImage readFrame(const VideoFrame& frame) {
    const int w = frame.width(), h = frame.height();
    if (!validSize(w, h) || frame.type() != VideoBufferType::I420)
        return {};
    // The SDK requests normalized strides and packs the three planes consecutively.
    const int stride = (w + 1) / 2, chroma = stride * ((h + 1) / 2);
    if (frame.dataSize() != size_t(w * h + 2 * chroma))
        return {};
    const auto* y = frame.data();
    const auto* u = y + w * h;
    const auto* v = u + chroma;
    QImage image(w, h, QImage::Format_RGB32);
    if (image.isNull() ||
        libyuv::I420ToARGB(y, w, u, stride, v, stride, image.bits(), int(image.bytesPerLine()), w, h) != 0)
        return {};
    return image;
}
} // namespace rtc
