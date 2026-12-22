#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "platform/windows/window_capture_win.hpp"

#include <QColorSpace>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <qt_windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace screen {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr auto interval = std::chrono::nanoseconds(1000000000 / 60);
constexpr UINT renderFullContent = 0x00000002u; // PW_RENDERFULLCONTENT

std::int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

bool windowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

picker::WindowIdentity readWindowIdentity(HWND hwnd) {
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || !tid)
        return {};
    wchar_t classBuf[256]{};
    const int classLen = GetClassNameW(hwnd, classBuf, 256);
    const QByteArray classUtf8 = QString::fromWCharArray(classBuf, classLen).toUtf8();
    std::uint64_t createTime = 0;
    if (Handle proc{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle}) {
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(proc.get(), &created, &exited, &kernel, &user))
            createTime = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    }
    return {pid, tid, createTime,
            std::string(classUtf8.constData(), static_cast<std::size_t>(classUtf8.size()))};
}

BOOL CALLBACK enumWindowProc(HWND hwnd, LPARAM lParam) {
    auto* list = reinterpret_cast<QList<WindowEntry>*>(lParam);
    if (!list || !IsWindowVisible(hwnd))
        return TRUE;
    const int titleLen = GetWindowTextLengthW(hwnd);
    if (titleLen <= 0)
        return TRUE;
    std::vector<wchar_t> titleBuf(static_cast<std::size_t>(titleLen) + 1);
    const int got = GetWindowTextW(hwnd, titleBuf.data(), titleLen + 1);
    const QString title = QString::fromWCharArray(titleBuf.data(), got).trimmed();
    if (title.isEmpty())
        return TRUE;

    const auto identity = readWindowIdentity(hwnd);
    if (!identity.valid())
        return TRUE;

    const QByteArray titleUtf8 = title.toUtf8();
    const LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    const LONG exStyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    const bool iconic = IsIconic(hwnd) != FALSE;

    RECT rc{};
    if (!iconic) {
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))))
            GetWindowRect(hwnd, &rc);
    }

    picker::WindowCandidate candidate;
    candidate.title = std::string_view(titleUtf8.constData(), static_cast<std::size_t>(titleUtf8.size()));
    candidate.className = identity.className;
    candidate.visible = true;
    candidate.cloaked = windowCloaked(hwnd);
    candidate.shell = hwnd == GetShellWindow() || hwnd == GetDesktopWindow();
    candidate.child = (style & WS_CHILD) != 0;
    candidate.toolWindow = (exStyle & WS_EX_TOOLWINDOW) != 0;
    candidate.noActivate = (exStyle & WS_EX_NOACTIVATE) != 0;
    candidate.appWindow = (exStyle & WS_EX_APPWINDOW) != 0;
    candidate.hasOwner = GetWindow(hwnd, GW_OWNER) != nullptr;
    candidate.iconic = iconic;
    candidate.width = int(rc.right - rc.left);
    candidate.height = int(rc.bottom - rc.top);

    if (picker::isDesktopWindow(candidate))
        list->append({reinterpret_cast<quintptr>(hwnd), title, identity});
    return TRUE;
}

struct DibSurface {
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldObj = nullptr;
    void* bits = nullptr;
    int width = 0;
    int height = 0;

    ~DibSurface() { reset(); }

    void resetBitmap() {
        if (memDc && oldObj) {
            SelectObject(memDc, oldObj);
            oldObj = nullptr;
        }
        if (dib) {
            DeleteObject(dib);
            dib = nullptr;
        }
        bits = nullptr;
        width = height = 0;
    }

    void reset() {
        resetBitmap();
        if (memDc) {
            DeleteDC(memDc);
            memDc = nullptr;
        }
    }

    bool ensure(int w, int h) {
        if (memDc && dib && bits && width == w && height == h)
            return true;
        resetBitmap();
        if (!memDc) {
            memDc = CreateCompatibleDC(nullptr);
            if (!memDc)
                return false;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down DIB matching QImage scanline order
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            resetBitmap();
            return false;
        }
        oldObj = SelectObject(memDc, dib);
        width = w;
        height = h;
        return true;
    }
};

// GUI-thread-only map from active HWINEVENTHOOK to a destroy callback.
QHash<HWINEVENTHOOK, std::function<void(HWND)>>& destroyHooks() {
    static QHash<HWINEVENTHOOK, std::function<void(HWND)>> hooks;
    return hooks;
}

void CALLBACK winDestroyHookProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild,
                                 DWORD, DWORD) {
    if (event != EVENT_OBJECT_DESTROY || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd)
        return;
    std::function<void(HWND)> cb;
    if (const auto it = destroyHooks().constFind(hook); it != destroyHooks().constEnd())
        cb = it.value();
    if (cb)
        cb(hwnd);
}
} // namespace

QList<WindowEntry> capturableWindowsWin() {
    QList<WindowEntry> result;
    EnumWindows(enumWindowProc, reinterpret_cast<LPARAM>(&result));
    return result;
}

struct WindowDestroyTrackerWin::Impl {
    HWINEVENTHOOK hook = nullptr;
    QSet<quintptr> destroyed;

    Impl() {
        hook = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, winDestroyHookProc, 0, 0,
                               WINEVENT_OUTOFCONTEXT);
        if (hook)
            destroyHooks().insert(hook, [this](HWND hwnd) {
                destroyed.insert(reinterpret_cast<quintptr>(hwnd));
            });
    }

    ~Impl() {
        if (hook) {
            destroyHooks().remove(hook);
            UnhookWinEvent(hook);
            hook = nullptr;
        }
    }
};

WindowDestroyTrackerWin::WindowDestroyTrackerWin() : d(std::make_unique<Impl>()) {}
WindowDestroyTrackerWin::~WindowDestroyTrackerWin() = default;

bool WindowDestroyTrackerWin::wasDestroyed(quintptr windowId) const {
    return !d || !d->hook || d->destroyed.contains(windowId);
}

struct WindowCaptureWin::Impl {
    // Detached worker owns a shared_ptr<Session> so stop() never blocks the GUI
    // thread on a hung synchronous PrintWindow() call, while clearing callbacks
    // under publishing guarantees zero late deliveries after stop() returns.
    struct Session {
        static constexpr quint64 stopped = quint64(1) << 63;
        std::atomic<quint64> state{0};
        std::atomic_bool destroyed{false};
        std::atomic<std::int64_t> captureStartedMs{0};
        std::mutex publishing;
        std::function<void(QImage)> deliver;
        std::function<void(QString)> error;
        Handle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
        Handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE),
                     CloseHandle};

        void waitUntil(Clock::time_point due, quint64 epoch) {
            while (state.load() == epoch && !destroyed.load()) {
                const auto left =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(due - Clock::now()).count();
                if (left <= 0)
                    break;
                LARGE_INTEGER timeout{};
                timeout.QuadPart = -((left + 99) / 100);
                if (timer && SetWaitableTimer(timer.get(), &timeout, 0, nullptr, nullptr, FALSE)) {
                    HANDLE events[]{wake.get(), timer.get()};
                    WaitForMultipleObjects(2, events, FALSE, INFINITE);
                } else {
                    WaitForSingleObject(wake.get(), DWORD((left + 999999) / 1000000));
                }
            }
        }

        void publishCached(const QImage& lastGood, quint64 epoch, bool& reemitCached) {
            if (lastGood.isNull() || !reemitCached || destroyed.load())
                return;
            std::lock_guard<std::mutex> lock(publishing);
            if (state.load() == epoch && !destroyed.load() && deliver) {
                deliver(lastGood);
                reemitCached = false;
            }
        }

        void publishError(QString message) {
            std::lock_guard<std::mutex> lock(publishing);
            if (!(state.load() & stopped) && error) {
                state.fetch_or(stopped);
                auto cb = std::move(error);
                deliver = {};
                cb(std::move(message));
            }
        }
    };

    std::shared_ptr<Session> session;
    HWINEVENTHOOK destroyHook = nullptr;
    QTimer watchdog;

    Impl() {
        watchdog.setInterval(500);
        QObject::connect(&watchdog, &QTimer::timeout, [this] {
            auto s = session;
            if (!s)
                return;
            const auto st = s->state.load();
            if (st & Session::stopped)
                return;
            if (picker::isCaptureHung(s->captureStartedMs.load(), steadyMs(), (st & 1) != 0)) {
                s->publishError("Выбранное окно не отвечает.");
                if (session == s) {
                    watchdog.stop();
                    unhookDestroy();
                    session.reset();
                }
            }
        });
    }

    void unhookDestroy() {
        if (destroyHook) {
            destroyHooks().remove(destroyHook);
            UnhookWinEvent(destroyHook);
            destroyHook = nullptr;
        }
    }

    static void run(const std::shared_ptr<Session>& s, HWND hwnd, const picker::WindowIdentity& expected) {
        DibSurface surface;
        QImage lastGood;
        picker::FailureBudget failures;
        bool restoredInitial = false;
        bool reemitCached = false;
        int initialBlackRetries = 0;
        quint64 lastEpoch = 0;

        auto sameWindow = [&] {
            return !s->destroyed.load() && IsWindow(hwnd) != FALSE &&
                   expected.matches(readWindowIdentity(hwnd));
        };

        for (;;) {
            const auto epoch = s->state.load();
            if (epoch & Session::stopped)
                return;
            if (epoch != lastEpoch) {
                reemitCached = true;
                lastEpoch = epoch;
            }
            // Keep checking window identity even while paused so a closed window
            // whose HWND is later reused by Windows never leaks another window.
            if (!sameWindow())
                return s->publishError("Выбранное окно закрыто.");
            if (epoch & 1) {
                failures.reset();
                WaitForSingleObject(s->wake.get(), 100);
                continue;
            }

            const auto started = Clock::now();
            const bool iconic = IsIconic(hwnd) != FALSE;
            const bool cloaked = windowCloaked(hwnd);
            const bool visible = IsWindowVisible(hwnd) != FALSE;

            // If the user explicitly picked a minimized window, restore it once
            // so DWM creates a surface for the first frame.
            if (iconic && lastGood.isNull() && !restoredInitial) {
                restoredInitial = true;
                WINDOWPLACEMENT wp{};
                wp.length = sizeof(wp);
                if (GetWindowPlacement(hwnd, &wp) && wp.showCmd == SW_SHOWMINIMIZED) {
                    const int cmd =
                        (wp.flags & WPF_RESTORETOMAXIMIZED) ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
                    ShowWindowAsync(hwnd, cmd);
                }
                s->waitUntil(Clock::now() + 50ms, epoch);
                continue;
            }

            // While minimized or on another virtual desktop, hold the last valid frame
            // rather than emitting black or aborting the stream.
            if (iconic || cloaked || !visible) {
                failures.reset();
                s->publishCached(lastGood, epoch, reemitCached);
                s->waitUntil(Clock::now() + 50ms, epoch);
                continue;
            }

            auto handleCaptureFailure = [&](std::chrono::milliseconds delay) -> bool {
                if (failures.recordFailure(steadyMs())) {
                    s->publishError("Не удалось продолжить захват выбранного окна.");
                    return true;
                }
                s->publishCached(lastGood, epoch, reemitCached);
                s->waitUntil(Clock::now() + delay, epoch);
                return false;
            };

            RECT winRect{};
            if (!GetWindowRect(hwnd, &winRect)) {
                if (handleCaptureFailure(50ms))
                    return;
                continue;
            }
            const int winW = int(winRect.right - winRect.left);
            const int winH = int(winRect.bottom - winRect.top);
            if (winW <= 1 || winH <= 1 || winW > 16384 || winH > 16384 || !surface.ensure(winW, winH)) {
                if (handleCaptureFailure(50ms))
                    return;
                continue;
            }

            int cropX = 0, cropY = 0, cropW = winW, cropH = winH;
            RECT extRect{};
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extRect, sizeof(extRect)))) {
                const int left = std::clamp(int(extRect.left - winRect.left), 0, winW);
                const int top = std::clamp(int(extRect.top - winRect.top), 0, winH);
                const int right = std::clamp(int(extRect.right - winRect.left), left, winW);
                const int bottom = std::clamp(int(extRect.bottom - winRect.top), top, winH);
                if (right - left > 1 && bottom - top > 1) {
                    cropX = left;
                    cropY = top;
                    cropW = right - left;
                    cropH = bottom - top;
                }
            }

            const std::size_t bytes = static_cast<std::size_t>(winW) * static_cast<std::size_t>(winH) * 4;
            std::memset(surface.bits, 0, bytes);

            // PW_RENDERFULLCONTENT pulls the window's DWM surface even when unfocused
            // or completely occluded by other windows.
            bool usedFallback = false;
            s->captureStartedMs.store(steadyMs());
            BOOL ok = PrintWindow(hwnd, surface.memDc, renderFullContent);
            if (!ok) {
                // UIPI blocks PrintWindow on elevated windows; fall back to BitBlt.
                if (HDC winDc = GetWindowDC(hwnd)) {
                    ok = BitBlt(surface.memDc, 0, 0, winW, winH, winDc, 0, 0, SRCCOPY);
                    ReleaseDC(hwnd, winDc);
                    usedFallback = true;
                }
            }
            s->captureStartedMs.store(0);
            if (!ok) {
                if (handleCaptureFailure(50ms))
                    return;
                continue;
            }
            if (!sameWindow())
                return s->publishError("Выбранное окно закрыто.");

            const auto* pixels = static_cast<const std::uint32_t*>(surface.bits);
            const bool black = !picker::hasNonBlackRgb(pixels, winW, cropX, cropY, cropW, cropH);
            const bool foreground = GetForegroundWindow() == hwnd;
            if (picker::shouldHoldPreviousFrame(!lastGood.isNull(), black, foreground, usedFallback)) {
                // A successful capture with all-black pixels is not an API error (e.g. a
                // legitimate dark video scene): hold lastGood without aborting the stream.
                failures.reset();
                s->publishCached(lastGood, epoch, reemitCached);
                s->waitUntil(Clock::now() + 33ms, epoch);
                continue;
            }
            if (black && lastGood.isNull() && !foreground && initialBlackRetries < 5) {
                ++initialBlackRetries;
                s->waitUntil(Clock::now() + 30ms, epoch);
                continue;
            }

            QImage image(cropW, cropH, QImage::Format_RGB32);
            if (image.isNull()) {
                if (handleCaptureFailure(50ms))
                    return;
                continue;
            }
            for (int y = 0; y < cropH; ++y) {
                const auto* src = pixels +
                                  static_cast<std::size_t>(cropY + y) * static_cast<std::size_t>(winW) + cropX;
                auto* dst = reinterpret_cast<std::uint32_t*>(image.scanLine(y));
                for (int x = 0; x < cropW; ++x)
                    dst[x] = src[x] | 0xFF000000u;
            }
            image.setColorSpace(QColorSpace::SRgb);
            // Reset failure streak only once we have a usable frame, and update
            // lastGood only under publishing after verifying the epoch and identity.
            failures.reset();
            {
                std::lock_guard<std::mutex> lock(s->publishing);
                if (s->state.load() == epoch && !s->destroyed.load() && s->deliver) {
                    lastGood = image;
                    reemitCached = false;
                    initialBlackRetries = 0;
                    s->deliver(std::move(image));
                }
            }

            const auto elapsed = Clock::now() - started;
            const auto due = elapsed < interval ? started + interval : Clock::now() + 2ms;
            s->waitUntil(due, epoch);
        }
    }
};

WindowCaptureWin::WindowCaptureWin() : d(std::make_unique<Impl>()) {}
WindowCaptureWin::~WindowCaptureWin() { stop(); }

void WindowCaptureWin::start(quintptr windowId, const picker::WindowIdentity& expectedIdentity,
                             std::function<void(QImage)> frame, std::function<void(QString)> error) {
    stop();
    if (!windowId || !expectedIdentity.valid())
        return error("Выбранное окно недоступно.");
    HWND hwnd = reinterpret_cast<HWND>(windowId);
    if (!IsWindow(hwnd) || !expectedIdentity.matches(readWindowIdentity(hwnd)))
        return error("Выбранное окно закрыто. Выберите источник снова.");
    auto next = std::make_shared<Impl::Session>();
    if (!next->wake)
        return error("Не удалось открыть выбранное окно.");
    auto onStartError = error;
    next->deliver = std::move(frame);
    next->error = std::move(error);
    d->session = next;

    // Watch exact HWND destruction on the GUI thread (even for same-PID/TID/class reuse).
    // Fail closed if the hook cannot be installed so an untracked HWND is never captured.
    d->destroyHook = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, winDestroyHookProc,
                                     static_cast<DWORD>(expectedIdentity.processId),
                                     static_cast<DWORD>(expectedIdentity.threadId), WINEVENT_OUTOFCONTEXT);
    if (!d->destroyHook) {
        stop();
        if (onStartError)
            onStartError("Не удалось отследить выбранное окно.");
        return;
    }
    std::weak_ptr<Impl::Session> weak = next;
    destroyHooks().insert(d->destroyHook, [weak, hwnd](HWND destroyedHwnd) {
        if (destroyedHwnd != hwnd)
            return;
        if (auto s = weak.lock()) {
            s->destroyed.store(true);
            s->publishError("Выбранное окно закрыто.");
            if (s->wake)
                SetEvent(s->wake.get());
        }
    });
    d->watchdog.start();

    try {
        std::thread([next, hwnd, expectedIdentity] {
            try {
                Impl::run(next, hwnd, expectedIdentity);
            } catch (const std::exception&) {
                next->publishError("Не удалось обработать кадр выбранного окна.");
            }
        }).detach();
    } catch (const std::system_error&) {
        stop();
        if (onStartError)
            onStartError("Не удалось создать поток захвата окна.");
    }
}

void WindowCaptureWin::setPaused(bool paused) {
    auto s = d->session;
    if (!s)
        return;
    std::lock_guard<std::mutex> lock(s->publishing);
    if (!(s->state.load() & Impl::Session::stopped) && bool(s->state.load() & 1) != paused) {
        s->state.fetch_add(1);
        SetEvent(s->wake.get());
    }
}

void WindowCaptureWin::stop() {
    d->watchdog.stop();
    d->unhookDestroy();
    auto s = std::exchange(d->session, nullptr);
    if (!s)
        return;
    {
        std::lock_guard<std::mutex> lock(s->publishing);
        s->state.fetch_or(Impl::Session::stopped);
        s->deliver = {};
        s->error = {};
    }
    if (s->wake)
        SetEvent(s->wake.get());
}
} // namespace screen
