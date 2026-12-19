#pragma once
#include <livekit/video_frame.h>
#include <QImage>

namespace rtc {
bool validSize(int width, int height);
bool prepareFrame(const QImage& image, livekit::VideoFrame& frame);
QImage readFrame(const livekit::VideoFrame& frame);
} // namespace rtc
