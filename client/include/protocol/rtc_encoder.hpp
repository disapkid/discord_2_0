#pragma once
#include <QByteArray>
#include <QImage>
#include <functional>

namespace rtc {
// A complete Annex B access unit. An empty payload signals encoder failure.
struct H264Frame {
    QByteArray data;
    bool key = false;
};

// Each screen grant gets independent reference frames. Only its LiveKit
// worker calls the encoder, including when requesting an IDR after loss.
using ScreenEncoder = std::function<H264Frame(const QImage&, qint64 nowMs, int bitrate, bool forceKey)>;
using ScreenEncoderFactory = std::function<ScreenEncoder()>;
} // namespace rtc
