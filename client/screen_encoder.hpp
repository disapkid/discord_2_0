#pragma once

#include <QBuffer>
#include <QImage>
#include <algorithm>
#include <array>

// Complete, independently decodable frames. A slow viewer can safely skip any of them.
namespace screen {
constexpr int packetLimit = 1000000;
enum Profile { Auto, Motion, Detail, Economy, FullHD60 };
struct Preset {
    const char* name;
    int fps, bytesPerMs, quality, movingQuality;
    int stillWidth, movingWidth;
};
constexpr std::array<Preset, 5> presets{{
#ifdef Q_OS_WIN
    {"Авто · для монитора до 1080p, 60 к/с", 30, 2100, 91, 79, 1920, 1280},
#else
    {"Авто · до 1080p, 30 к/с", 30, 2100, 91, 79, 1920, 1280},
#endif
    {"Движение · до 720p, 30 к/с", 30, 2350, 86, 79, 1280, 1280},
    {"Текст · до 1080p, 20 к/с", 20, 3000, 94, 86, 1920, 1920},
    {"Экономия · до 720p, 15 к/с", 15, 640, 83, 68, 1280, 960},
    // FullHD60 is handled by VideoEncoder. Old rooms fall back to Auto.
    {"Full HD · 1080p, 60 к/с", 60, 1500, 0, 0, 1920, 1920},
}};
inline int validProfile(int n) {
    return n >= 0 && n < int(presets.size()) ? n : int(Auto);
}

inline QByteArray jpeg(const QImage& image, int kind, int quality) {
    QByteArray packet;
    QBuffer buffer(&packet);
    buffer.open(QIODevice::WriteOnly);
    buffer.putChar(char(kind));
    if (image.isNull() || !image.save(&buffer, "JPEG", quality) || packet.size() > packetLimit)
        return {};
    return packet;
}

struct Result {
    QByteArray packet;
    QSize resolution;
    int interval = 0;
    bool duplicate = false;
};

// One instance per capture, accessed only by the single in-flight encoder job.
class Encoder {
    QImage sample, previous;
    QByteArray last;
    qint64 motionUntil = 0;
    int lastProfile = -1, lastWidth = 0, lastPressure = -1;
    int penalty = 0, spare = 0;
    bool lastMotion = false;

    bool moved(const QImage& frame) {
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
        return changed > 108; // ignore a blinking caret or cursor motion
    }

  public:
    Result encode(QImage image, qint64 now, int profile, bool hd, int pressure) {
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
        if (moved(image))
            motionUntil = now + 240;
        const bool moving = now < motionUntil;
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

        const int quality = moving
                                ? std::max(profile == Detail ? 76 : (profile == Auto && !pressure ? 66 : 56),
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
};
} // namespace screen
