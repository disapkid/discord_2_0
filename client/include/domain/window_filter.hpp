#pragma once
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Pure rules for filtering desktop windows and guarding inactive window capture.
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

inline std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return text;
}

inline bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

// Qt's Windows backend synthesizes "Window 0x<hex>" for untitled helper windows.
inline bool isPlaceholderTitle(std::string_view title) {
    const auto cleaned = trim(title);
    constexpr std::string_view prefix = "window 0x";
    if (cleaned.size() <= prefix.size() || !equalsIgnoreCase(cleaned.substr(0, prefix.size()), prefix))
        return false;
    for (std::size_t i = prefix.size(); i < cleaned.size(); ++i)
        if (!std::isxdigit(static_cast<unsigned char>(cleaned[i])))
            return false;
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

inline bool shouldHoldPreviousFrame(bool hasPrevious, bool blackFrame, bool foreground, bool usedFallback) {
    return hasPrevious && blackFrame && (!foreground || usedFallback);
}

struct WindowIdentity {
    std::uint64_t processId = 0;
    std::uint64_t threadId = 0;
    std::uint64_t processCreateTime = 0; // 0 when process query is denied (e.g. elevated window)
    std::string className;

    bool valid() const { return processId != 0 && threadId != 0; }

    bool matches(const WindowIdentity& other) const {
        if (!valid() || !other.valid())
            return false;
        if (processId != other.processId || threadId != other.threadId)
            return false;
        if (processCreateTime != 0 && other.processCreateTime != 0 &&
            processCreateTime != other.processCreateTime)
            return false;
        return equalsIgnoreCase(className, other.className);
    }
};

struct FailureBudget {
    std::int64_t limitMs = 5000;
    std::int64_t sinceMs = -1;

    void reset() { sinceMs = -1; }

    bool recordFailure(std::int64_t nowMs) {
        if (sinceMs < 0)
            sinceMs = nowMs;
        return nowMs - sinceMs >= limitMs;
    }
};

inline bool isCaptureHung(std::int64_t captureStartedMs, std::int64_t nowMs, bool paused,
                          std::int64_t limitMs = 5000) {
    return !paused && captureStartedMs > 0 && nowMs - captureStartedMs >= limitMs;
}

inline bool hasNonBlackRgb(const std::uint32_t* pixels, int stridePixels, int x0, int y0, int width,
                           int height) {
    if (!pixels || stridePixels <= 0 || x0 < 0 || y0 < 0 || width <= 0 || height <= 0 ||
        x0 + width > stridePixels)
        return false;
    for (int y = y0; y < y0 + height; ++y) {
        const auto* row = pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(stridePixels) + x0;
        for (int x = 0; x < width; ++x)
            if ((row[x] & 0x00FFFFFFu) != 0)
                return true;
    }
    return false;
}

} // namespace screen::picker
