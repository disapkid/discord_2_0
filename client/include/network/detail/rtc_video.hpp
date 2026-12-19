#pragma once
#include <livekit/encoded_video_source.h>
#include <livekit/video_frame.h>
#include <QImage>

namespace rtc {
// FFmpeg VAAPI applies bitrate changes when opening the codec. Avoid a
// restart and an extra IDR for every small WebRTC bandwidth adjustment.
struct ScreenRate {
    static constexpr int maximum = 12000000;
    static constexpr int maxFps = 60;
    int bitrate = maximum;
    void update(const livekit::EncodedVideoSource::RateControl& feedback, int profileFps = maxFps);
    bool send(qint64 now, bool key);

  private:
    qint64 adjustAt = 0, nextFrame = 0;
    int interval = 0, desired = maximum;
};

bool validSize(int width, int height);
bool prepareFrame(const QImage& image, livekit::VideoFrame& frame);
QImage readFrame(const livekit::VideoFrame& frame);
} // namespace rtc
