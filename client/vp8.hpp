#pragma once
#include <QByteArray>
#include <QImage>
#include <memory>

namespace screen {
// Wire layout: kind=2, KVP8, keyframe flag, LE sequence, raw VP8 frame.
constexpr int videoHeader = 10;
inline bool isVp8(const QByteArray& data) {
    return data.size() > videoHeader && data.at(0) == 2 && QByteArrayView(data).sliced(1, 4) == "KVP8";
}
inline bool isH264(const QByteArray& data) {
    return data.size() > videoHeader && data.at(0) == 2 && QByteArrayView(data).sliced(1, 4) == "KH26";
}
inline bool isPredictedVideo(const QByteArray& data) {
    return isVp8(data) || isH264(data);
}
inline bool isKeyframe(const QByteArray& data) {
    return isPredictedVideo(data) && data.at(5) == 1;
}

// A codec instance belongs to exactly one screen stream. Call serially.
class VideoEncoder {
    struct State;
    std::unique_ptr<State> state;

  public:
    VideoEncoder();
    ~VideoEncoder();
    QByteArray encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey);
};

class VideoDecoder {
    struct State;
    std::unique_ptr<State> state;

  public:
    VideoDecoder();
    ~VideoDecoder();
    QImage decode(const QByteArray& packet);
    void reset();
};
} // namespace screen
