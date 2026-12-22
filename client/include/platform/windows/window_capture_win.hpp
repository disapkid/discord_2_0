#pragma once

#include "domain/window_filter.hpp"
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
    picker::WindowIdentity identity;
};

QList<WindowEntry> capturableWindowsWin();

// Tracks EVENT_OBJECT_DESTROY on the GUI thread while a source picker is open
// so an HWND closed and reused before confirmation is never accepted.
class WindowDestroyTrackerWin final {
  public:
    WindowDestroyTrackerWin();
    ~WindowDestroyTrackerWin();
    bool wasDestroyed(quintptr windowId) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// Control from the GUI thread. Both callbacks run on the capture thread.
class WindowCaptureWin final {
  public:
    WindowCaptureWin();
    ~WindowCaptureWin();
    void start(quintptr windowId, const picker::WindowIdentity& expectedIdentity,
               std::function<void(QImage)> frame, std::function<void(QString)> error);
    void setPaused(bool paused);
    void stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace screen
