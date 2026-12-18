#pragma once

#include <QImage>
#include <QString>
#include <functional>
#include <memory>

class QScreen;

namespace screen {
// Control from the GUI thread. Both callbacks run on the capture thread.
class HdrCaptureWin final {
  public:
    HdrCaptureWin();
    ~HdrCaptureWin();
    void start(QScreen* screen, std::function<void(QImage)> frame, std::function<void(QString)> error);
    void setPaused(bool paused);
    void stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace screen
