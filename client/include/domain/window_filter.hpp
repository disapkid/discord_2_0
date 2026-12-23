#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

// Pure rules for filtering desktop windows and bounding capture error streaks.
// No dependency on Qt, Win32 or display drivers.
namespace screen::picker {

struct WindowCandidate {
    std::string_view title;
    std::string_view className;
    bool visible = false;
    bool cloaked = false;
    bool shell = false;
    bool child = false;
    bool toolWindow = false;
    bool noActivate = false;
    bool appWindow = false;
    bool hasOwner = false;
    bool iconic = false;
    int width = 0;
    int height = 0;
};

inline bool isAsciiSpace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

inline unsigned char toAsciiLower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
}

inline std::string_view trim(std::string_view text) {
    while (!text.empty() && isAsciiSpace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && isAsciiSpace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return text;
}

inline bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (toAsciiLower(static_cast<unsigned char>(a[i])) !=
            toAsciiLower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

// Qt's Windows backend synthesizes "Window 0x<hex>" for untitled helper windows.
inline bool isPlaceholderTitle(std::string_view title) {
    const auto cleaned = trim(title);
    constexpr std::string_view prefix = "window 0x";
    if (cleaned.size() <= prefix.size() || !equalsIgnoreCase(cleaned.substr(0, prefix.size()), prefix))
        return false;
    for (std::size_t i = prefix.size(); i < cleaned.size(); ++i) {
        const auto c = static_cast<unsigned char>(cleaned[i]);
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex)
            return false;
    }
    return true;
}

inline bool isSystemWindowClass(std::string_view className) {
    const auto cleaned = trim(className);
    if (cleaned.empty())
        return false;
    constexpr std::string_view excluded[]{
        "Progman",
        "WorkerW",
        "Shell_TrayWnd",
        "Shell_SecondaryTrayWnd",
        "Button",
        "Windows.UI.Core.CoreWindow",
        "ApplicationManager_ImmersiveShellWindow",
        "EdgeUiInputTopWndClass",
        "NativeHWNDHost",
        "ThumbnailDeviceHelperWnd",
        "NarratorHelperWindow",
        "Shell_InputSwitchTopLevelWindow",
        "ForegroundStaging",
        "TaskListThumbnailWnd",
        "MultitaskingViewFrame",
        "XamlExplorerHostIslandWindow",
    };
    for (const auto name : excluded)
        if (equalsIgnoreCase(cleaned, name))
            return true;
    return false;
}

inline bool isSystemWindowTitle(std::string_view title) {
    const auto cleaned = trim(title);
    constexpr std::string_view excluded[]{
        "Program Manager",
        "Microsoft Text Input Application",
        "Windows Input Experience",
        "Windows Shell Experience Host",
    };
    for (const auto name : excluded)
        if (equalsIgnoreCase(cleaned, name))
            return true;
    return false;
}

inline bool isCapturableTitle(std::string_view title) {
    const auto cleaned = trim(title);
    return !cleaned.empty() && !isPlaceholderTitle(cleaned) && !isSystemWindowTitle(cleaned);
}

inline bool isDesktopWindow(const WindowCandidate& w) {
    if (!w.visible || w.cloaked || w.shell || w.child || w.toolWindow)
        return false;
    if (w.noActivate && !w.appWindow)
        return false;
    if (w.hasOwner && !w.appWindow)
        return false;
    if (isSystemWindowClass(w.className))
        return false;
    if (!isCapturableTitle(w.title))
        return false;
    if (!w.iconic && (w.width <= 1 || w.height <= 1))
        return false;
    return true;
}

struct FailureBudget {
    std::int64_t limitMs = 5000;
    std::int64_t sinceMs = -1;

    void reset() { sinceMs = -1; }

    bool expired(std::int64_t nowMs) const {
        return sinceMs >= 0 && nowMs - sinceMs >= limitMs;
    }

    bool recordFailure(std::int64_t nowMs) {
        if (sinceMs < 0)
            sinceMs = nowMs;
        return nowMs - sinceMs >= limitMs;
    }
};

inline bool canReuseFrameCache(bool hasCachedFrame, bool hasReadError, std::uint64_t cachedAudience,
                               std::uint64_t currentAudience) {
    return hasCachedFrame && (!hasReadError || cachedAudience == currentAudience);
}

struct WindowCaptureState {
    FailureBudget failures;
    bool minimized = false;
    std::uint64_t errorEpoch = 0;

    void reset(bool initiallyMinimized) {
        failures.reset();
        minimized = initiallyMinimized;
        ++errorEpoch;
    }

    // Returns true when transitioning from minimized back to active so the caller
    // reopens the capture pool and discards any frames buffered before restore.
    bool syncTarget(bool targetMinimized, std::int64_t nowMs) {
        if (targetMinimized) {
            if (!minimized) {
                minimized = true;
                ++errorEpoch;
            }
            failures.reset();
            return false;
        }
        if (!minimized)
            return false;
        minimized = false;
        ++errorEpoch;
        failures.recordFailure(nowMs);
        return true;
    }

    bool recordEmptyFrame(bool targetMinimized, std::uint64_t startEpoch, std::int64_t nowMs) {
        if (minimized || errorEpoch != startEpoch)
            return false;
        if (targetMinimized) {
            syncTarget(true, nowMs);
            return false;
        }
        ++errorEpoch;
        return failures.recordFailure(nowMs);
    }

    bool recordFrameFailure(std::uint64_t startEpoch, std::int64_t nowMs) {
        if (minimized || errorEpoch != startEpoch)
            return false;
        ++errorEpoch;
        return failures.recordFailure(nowMs);
    }

    bool acceptValidFrame(std::uint64_t startEpoch) {
        if (minimized || errorEpoch != startEpoch)
            return false;
        failures.reset();
        return true;
    }

    bool expired(std::int64_t nowMs) const {
        return !minimized && failures.expired(nowMs);
    }
};

} // namespace screen::picker
