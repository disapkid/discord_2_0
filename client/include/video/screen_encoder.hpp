#pragma once

#include "domain/stream.hpp"
#include <QImage>
#include <algorithm>
#include <array>

// Complete, independently decodable frames. A slow viewer can safely skip any of them.
namespace screen {
using stream::packetLimit;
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

QByteArray jpeg(const QImage& image, int kind, int quality);
struct Result {
    QByteArray packet;
    QSize resolution;
    int interval = 0;
    bool duplicate = false;
};

class MotionDetector {
    QImage sample;
    qint64 motionUntil = 0;

  public:
    bool moving(const QImage& frame, qint64 now);
};

// One instance per capture, accessed only by the single in-flight encoder job.
class Encoder {
    MotionDetector motion;
    QImage previous;
    QByteArray last;
    int lastProfile = -1, lastWidth = 0, lastPressure = -1;
    int penalty = 0, spare = 0;
    bool lastMotion = false;

  public:
    Result encode(QImage image, qint64 now, int profile, bool hd, int pressure);
};
} // namespace screen
