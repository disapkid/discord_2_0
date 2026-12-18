#pragma once
#include "protocol/video_packet.hpp"
#include <QImage>
#include <memory>

namespace screen {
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
