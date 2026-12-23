#pragma once

#include <QImage>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <cstdint>
#include <functional>
#include <memory>

namespace screen {
// Opaque kernel-bound Windows.Graphics.Capture item token created during enumeration.
struct WindowToken;
using WindowHandle = std::shared_ptr<WindowToken>;

struct WindowEntry {
    quintptr id = 0;
    QString title;
    WindowHandle handle;
};

QList<WindowEntry> capturableWindowsWin();

// Control from the GUI thread. Frame and error callbacks may run on WinRT worker threads.
class WindowCaptureWin final {
  public:
    WindowCaptureWin();
    ~WindowCaptureWin();
    void start(WindowHandle handle, std::function<void(QImage, std::uint64_t)> frame,
               std::function<void(QString)> error);
    void setPaused(bool paused);
    void stop();
    void syncWindowState();
    std::uint64_t readErrorEpoch() const;
    bool isMinimized() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace screen
