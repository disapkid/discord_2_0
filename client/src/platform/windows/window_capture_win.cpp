#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "platform/windows/window_capture_win.hpp"
#include "domain/window_filter.hpp"

#include <QColorSpace>
#include <qt_windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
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

bool windowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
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

    wchar_t classBuf[256]{};
    const int classLen = GetClassNameW(hwnd, classBuf, 256);
    const QByteArray titleUtf8 = title.toUtf8();
    const QByteArray classUtf8 = QString::fromWCharArray(classBuf, classLen).toUtf8();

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
    candidate.className = std::string_view(classUtf8.constData(), static_cast<std::size_t>(classUtf8.size()));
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
        list->append({reinterpret_cast<quintptr>(hwnd), title});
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
} // namespace

QList<WindowEntry> capturableWindowsWin() {
    QList<WindowEntry> result;
    EnumWindows(enumWindowProc, reinterpret_cast<LPARAM>(&result));
    return result;
}

struct WindowCaptureWin::Impl {
    // Same epoch / low-pause-bit state machine as HdrCaptureWin so paused
    // captures never leak stale frames after a fast pause/resume.
    static constexpr quint64 stopped = quint64(1) << 63;
    std::atomic<quint64> state{stopped};
    std::mutex publishing;
    Handle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    Handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE | SYNCHRONIZE),
                 CloseHandle};
    std::thread worker;

    void waitUntil(Clock::time_point due, quint64 epoch) {
        while (state.load() == epoch) {
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(due - Clock::now()).count();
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

    void publishCached(const QImage& lastGood, quint64 epoch, bool& reemitCached,
                       const std::function<void(QImage)>& deliver) {
        if (lastGood.isNull() || !reemitCached)
            return;
        std::lock_guard<std::mutex> lock(publishing);
        if (state.load() == epoch) {
            deliver(lastGood);
            reemitCached = false;
        }
    }

    void run(HWND hwnd, const std::function<void(QImage)>& deliver,
             const std::function<void(QString)>& error) {
        DibSurface surface;
        QImage lastGood;
        bool restoredInitial = false;
        bool reemitCached = false;
        int initialBlackRetries = 0;
        quint64 lastEpoch = 0;

        for (;;) {
            const auto epoch = state.load();
            if (epoch & stopped)
                return;
            if (epoch != lastEpoch) {
                reemitCached = true;
                lastEpoch = epoch;
            }
            if (epoch & 1) {
                WaitForSingleObject(wake.get(), INFINITE);
                continue;
            }
            if (!IsWindow(hwnd))
                return error("Выбранное окно закрыто.");

            const auto started = Clock::now();
            const bool iconic = IsIconic(hwnd) != FALSE;
            const bool cloaked = windowCloaked(hwnd);
            const bool visible = IsWindowVisible(hwnd) != FALSE;

            // If the user explicitly picked a minimized window, restore it once
            // without stealing focus so DWM creates a surface for the first frame.
            if (iconic && lastGood.isNull() && !restoredInitial) {
                restoredInitial = true;
                WINDOWPLACEMENT wp{};
                wp.length = sizeof(wp);
                if (GetWindowPlacement(hwnd, &wp) && wp.showCmd == SW_SHOWMINIMIZED) {
                    const int cmd =
                        (wp.flags & WPF_RESTORETOMAXIMIZED) ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
                    ShowWindowAsync(hwnd, cmd);
                }
                waitUntil(Clock::now() + 50ms, epoch);
                continue;
            }

            // While minimized or on another virtual desktop, hold the last valid frame
            // rather than emitting black or aborting the stream.
            if (iconic || cloaked || !visible) {
                publishCached(lastGood, epoch, reemitCached, deliver);
                waitUntil(Clock::now() + 50ms, epoch);
                continue;
            }

            RECT winRect{};
            if (!GetWindowRect(hwnd, &winRect)) {
                publishCached(lastGood, epoch, reemitCached, deliver);
                waitUntil(Clock::now() + 50ms, epoch);
                continue;
            }
            const int winW = int(winRect.right - winRect.left);
            const int winH = int(winRect.bottom - winRect.top);
            if (winW <= 1 || winH <= 1 || winW > 16384 || winH > 16384 || !surface.ensure(winW, winH)) {
                publishCached(lastGood, epoch, reemitCached, deliver);
                waitUntil(Clock::now() + 50ms, epoch);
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
            BOOL ok = PrintWindow(hwnd, surface.memDc, renderFullContent);
            if (!ok) {
                // UIPI blocks PrintWindow on elevated windows; fall back to BitBlt.
                if (HDC winDc = GetWindowDC(hwnd)) {
                    ok = BitBlt(surface.memDc, 0, 0, winW, winH, winDc, 0, 0, SRCCOPY);
                    ReleaseDC(hwnd, winDc);
                    usedFallback = true;
                }
            }
            if (!ok) {
                publishCached(lastGood, epoch, reemitCached, deliver);
                waitUntil(Clock::now() + 50ms, epoch);
                continue;
            }

            const auto* pixels = static_cast<const std::uint32_t*>(surface.bits);
            const bool black = !picker::hasNonBlackRgb(pixels, winW, cropX, cropY, cropW, cropH);
            const bool foreground = GetForegroundWindow() == hwnd;
            if (picker::shouldHoldPreviousFrame(!lastGood.isNull(), black, foreground, usedFallback)) {
                publishCached(lastGood, epoch, reemitCached, deliver);
                waitUntil(Clock::now() + 33ms, epoch);
                continue;
            }
            if (black && lastGood.isNull() && !foreground && initialBlackRetries < 5) {
                ++initialBlackRetries;
                waitUntil(Clock::now() + 30ms, epoch);
                continue;
            }

            QImage image(cropW, cropH, QImage::Format_RGB32);
            if (!image.isNull()) {
                for (int y = 0; y < cropH; ++y) {
                    const auto* src = pixels +
                                      static_cast<std::size_t>(cropY + y) * static_cast<std::size_t>(winW) +
                                      cropX;
                    auto* dst = reinterpret_cast<std::uint32_t*>(image.scanLine(y));
                    for (int x = 0; x < cropW; ++x)
                        dst[x] = src[x] | 0xFF000000u;
                }
                image.setColorSpace(QColorSpace::SRgb);
                lastGood = image;
                reemitCached = false;
                initialBlackRetries = 0;
                std::lock_guard<std::mutex> lock(publishing);
                if (state.load() == epoch)
                    deliver(std::move(image));
            }

            const auto elapsed = Clock::now() - started;
            const auto due = elapsed < interval ? started + interval : Clock::now() + 2ms;
            waitUntil(due, epoch);
        }
    }
};

WindowCaptureWin::WindowCaptureWin() : d(std::make_unique<Impl>()) {}
WindowCaptureWin::~WindowCaptureWin() { stop(); }

void WindowCaptureWin::start(quintptr windowId, std::function<void(QImage)> frame,
                             std::function<void(QString)> error) {
    stop();
    if (!windowId || !d->wake)
        return error("Не удалось открыть выбранное окно.");
    HWND hwnd = reinterpret_cast<HWND>(windowId);
    if (!IsWindow(hwnd))
        return error("Выбранное окно недоступно.");
    d->state.store(0);
    try {
        d->worker = std::thread([this, hwnd, frame = std::move(frame), error] {
            try {
                d->run(hwnd, frame, error);
            } catch (const std::exception&) {
                if (!(d->state.load() & Impl::stopped))
                    error("Не удалось обработать кадр выбранного окна.");
            }
        });
    } catch (const std::system_error&) {
        stop();
        error("Не удалось создать поток захвата окна.");
    }
}

void WindowCaptureWin::setPaused(bool paused) {
    std::lock_guard<std::mutex> lock(d->publishing);
    if (bool(d->state.load() & 1) != paused) {
        d->state.fetch_add(1);
        SetEvent(d->wake.get());
    }
}

void WindowCaptureWin::stop() {
    d->state.fetch_or(Impl::stopped);
    if (d->worker.joinable()) {
        SetEvent(d->wake.get());
        d->worker.join();
    }
}
} // namespace screen
