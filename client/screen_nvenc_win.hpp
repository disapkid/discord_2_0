#pragma once

#include <QByteArray>
#include <QImage>
#include <memory>

namespace screen {
// One encoder per broadcast. Calls may move between workers, but must be serialized.
class NvEncoder {
    struct State;
    std::unique_ptr<State> state;
    quint32 sequence = 0;

  public:
    NvEncoder();
    ~NvEncoder();
    // An empty packet tells the caller to switch to the software codec.
    QByteArray encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey);
};
} // namespace screen
