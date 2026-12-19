#include "video/screen_encoder.hpp"
#include <QBuffer>
namespace screen {
QByteArray jpeg(const QImage& image, int kind, int quality) {
    QByteArray packet;
    QBuffer buffer(&packet);
    buffer.open(QIODevice::WriteOnly);
    buffer.putChar(char(kind));
    if (image.isNull() || !image.save(&buffer, "JPEG", quality) || packet.size() > packetLimit)
        return {};
    return packet;
}

bool MotionDetector::moving(const QImage& frame, qint64 now) {
    auto small = frame.scaled(80, 45, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                     .convertToFormat(QImage::Format_RGB32);
    int changed = 0;
    if (!sample.isNull() && sample.size() == small.size()) {
        for (int y = 0; y < small.height(); ++y) {
            auto a = reinterpret_cast<const QRgb*>(small.constScanLine(y));
            auto b = reinterpret_cast<const QRgb*>(sample.constScanLine(y));
            for (int x = 0; x < small.width(); ++x)
                if (qAbs(qGray(a[x]) - qGray(b[x])) > 14)
                    ++changed;
        }
    }
    sample = std::move(small);
    if (changed > 108) // ignore a blinking caret or cursor motion
        motionUntil = now + 240;
    return now < motionUntil;
}

Result Encoder::encode(QImage image, qint64 now, int profile, bool hd, int pressure) {
    if (image.isNull())
        return {};
    profile = validProfile(profile);
    if (profile == FullHD60)
        profile = Auto;
    const Preset& p = presets[profile];
    if (profile != lastProfile) {
        penalty = spare = 0;
        lastProfile = profile;
        previous = {};
    }
    const bool moving = motion.moving(image, now);
    pressure = std::clamp(pressure, 0, 2);
    int width = std::min(hd ? 1920 : 1280, moving ? p.movingWidth : p.stillWidth);
    if (moving && penalty >= 15 && (profile == Motion || pressure > 0))
        width = std::min(width, 960);
    if (pressure)
        width = std::min(width, pressure == 2 ? 800 : 1280);
    const QSize cap(width, width * 9 / 16);
    const int interval = 1000 / p.fps;
    const int budget = std::max(400, p.bytesPerMs >> pressure);
    if (image.width() > cap.width() || image.height() > cap.height())
        image = image.scaled(cap, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (image.isNull())
        return {};
    if (lastPressure == pressure && lastWidth == width && lastMotion == moving && !last.isEmpty() &&
        previous == image)
        return {last, image.size(), interval, true};

    const int quality = moving ? std::max(profile == Detail ? 76 : (profile == Auto && !pressure ? 66 : 56),
                                          p.movingQuality - penalty - pressure * 5)
                               : p.quality - pressure * 6;
    auto packet = jpeg(image, 2, quality);
    // A noisy desktop may exceed the receiver's hard limit at high quality.
    // Fall back within this frame rather than interrupting the broadcast.
    if (packet.isEmpty() && quality > 70)
        packet = jpeg(image, 2, 70);
    if (packet.isEmpty()) {
        image = image.scaled(960, 540, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        packet = jpeg(image, 2, 60);
    }
    if (packet.isEmpty())
        return {};

    int cost = int((packet.size() + budget - 1) / budget);
    if (moving) {
        if (cost > interval * 5 / 4) {
            penalty = std::min(21, penalty + 4);
            spare = 0;
        } else if (cost < interval * 3 / 4 && ++spare >= 6) {
            penalty = std::max(0, penalty - 2);
            spare = 0;
        } else if (cost >= interval * 3 / 4) {
            spare = 0;
        }
    } else {
        penalty = spare = 0;
    }
    lastWidth = width;
    lastMotion = moving;
    lastPressure = pressure;
    previous = std::move(image);
    last = packet;
    return {packet, previous.size(), std::max(interval, cost), false};
}

} // namespace screen
