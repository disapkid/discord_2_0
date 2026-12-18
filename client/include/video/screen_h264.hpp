#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>
#include <memory>

namespace screen {
bool canDecodeH264();

// Each stream owns one decoder. Call serially from its video worker.
class H264Decoder {
    struct State;
    std::unique_ptr<State> state;
    bool cpuOnly = false;

  public:
    H264Decoder();
    ~H264Decoder();
    QImage decode(const QByteArray& packet);
    QString name() const;
    void reset();
};
} // namespace screen
