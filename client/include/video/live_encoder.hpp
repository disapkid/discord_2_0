#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>
#include <memory>

namespace screen {
// Owns the prediction chain for a single broadcast. Only the serial worker uses it.
class LiveEncoder {
    struct State;
    std::unique_ptr<State> state;

  public:
    LiveEncoder();
    ~LiveEncoder();
    QByteArray encode(const QImage& image, qint64 now, int pressure, bool key, bool allowH264);
    QString name() const;
};
} // namespace screen
