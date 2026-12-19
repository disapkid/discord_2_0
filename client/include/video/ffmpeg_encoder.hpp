#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>
#include <memory>

namespace screen {
// One encoder per broadcast. Invoke serially on the encoding worker.
class FfmpegEncoder {
    struct State;
    std::unique_ptr<State> state;
    [[maybe_unused]] quint32 sequence = 0;
    QByteArray encodeFrame(const QImage& image, qint64 nowMs, int bitrate, bool forceKey, bool webRtc);

  public:
    FfmpegEncoder();
    ~FfmpegEncoder();
    QByteArray encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey);
    // Cheap probe only. A successful first access unit confirms driver support.
    static bool vaapiAvailable();
    // Linux WebRTC screen track. Returns raw Annex B or an empty array on failure.
    QByteArray encodeVaapi(const QImage& image, qint64 nowMs, int bitrate, bool forceKey);
    QString name() const;
};
} // namespace screen
