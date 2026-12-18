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

  public:
    FfmpegEncoder();
    ~FfmpegEncoder();
    QByteArray encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey);
    QString name() const;
};
} // namespace screen
