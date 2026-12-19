#pragma once

#include <QImage>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <functional>
#include <memory>

namespace screen {
struct WindowEntry {
    quintptr id = 0;
    QString title;
};

QList<WindowEntry> capturableWindowsWin();

// Control from the GUI thread. Both callbacks run on the capture thread.
class WindowCaptureWin final {
  public:
    WindowCaptureWin();
    ~WindowCaptureWin();
    void start(quintptr windowId, std::function<void(QImage)> frame, std::function<void(QString)> error);
    void setPaused(bool paused);
    void stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace screen
