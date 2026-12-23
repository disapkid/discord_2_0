#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/windows/window_capture_win.hpp"
#include "domain/window_filter.hpp"

#include <QColorSpace>
#include <QScopeGuard>
#include <QTimer>
#include <qt_windows.h>
#include <roapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <wrl/wrappers/corewrappers.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <windows.system.h>
#include <dispatcherqueue.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <new>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace screen {
namespace {
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::Wrappers::HString;
using Microsoft::WRL::Wrappers::HStringReference;

namespace WGC = ABI::Windows::Graphics::Capture;
namespace WGD = ABI::Windows::Graphics::DirectX;
namespace WGD3D = ABI::Windows::Graphics::DirectX::Direct3D11;
namespace WF = ABI::Windows::Foundation;

using ItemClosedHandler = WF::ITypedEventHandler<WGC::GraphicsCaptureItem*, IInspectable*>;
using FrameArrivedHandler = WF::ITypedEventHandler<WGC::Direct3D11CaptureFramePool*, IInspectable*>;

template <typename HandlerInterface, typename Sender, typename Args>
class AgileTypedHandler final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, HandlerInterface, FtmBase> {
  public:
    explicit AgileTypedHandler(std::function<void(Sender*)> fn) : fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE Invoke(Sender* sender, Args*) override {
        try {
            if (fn_)
                fn_(sender);
        } catch (...) {
        }
        return S_OK;
    }

  private:
    std::function<void(Sender*)> fn_;
};

struct WinRtThreadGuard {
    bool initialized = false;
    bool ok = false;

    WinRtThreadGuard() {
        const HRESULT hr = RoInitialize(RO_INIT_SINGLETHREADED);
        if (SUCCEEDED(hr)) {
            initialized = true;
            ok = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            ok = true;
        }
    }

    ~WinRtThreadGuard() {
        if (initialized)
            RoUninitialize();
    }
};

bool ensureWinRt() {
    static thread_local WinRtThreadGuard guard;
    return guard.ok;
}

void ensureDispatcherQueue() {
    static thread_local ComPtr<ABI::Windows::System::IDispatcherQueueController> controller;
    if (controller)
        return;
    DispatcherQueueOptions options{sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE};
    // Attach a WinRT DispatcherQueue to the current thread's Win32 message loop so
    // GraphicsCaptureItem::Closed delivers reliably even before capture starts.
    CreateDispatcherQueueController(options, controller.GetAddressOf());
}

template <typename T> void closeWinRt(T* obj) {
    if (!obj)
        return;
    ComPtr<WF::IClosable> closable;
    if (SUCCEEDED(obj->QueryInterface(IID_PPV_ARGS(closable.GetAddressOf()))))
        closable->Close();
}

bool windowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

HRESULT createD3D11Device(ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context) {
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    constexpr D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                   device.GetAddressOf(), nullptr, context.GetAddressOf());
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                               static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                               device.GetAddressOf(), nullptr, context.GetAddressOf());
    }
    if (SUCCEEDED(hr)) {
        ComPtr<ID3D11Multithread> multithread;
        if (SUCCEEDED(device.As(&multithread)))
            multithread->SetMultithreadProtected(TRUE);
    }
    return hr;
}

HRESULT wrapDirect3DDevice(ID3D11Device* d3dDevice, ComPtr<WGD3D::IDirect3DDevice>& outDevice) {
    ComPtr<IDXGIDevice> dxgiDevice;
    HRESULT hr = d3dDevice->QueryInterface(IID_PPV_ARGS(dxgiDevice.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    ComPtr<IInspectable> inspectable;
    hr = CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectable.GetAddressOf());
    if (FAILED(hr))
        return hr;
    return inspectable.As(&outDevice);
}

bool isBgraFormat(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

std::int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace

struct WindowToken {
    HWND hwnd = nullptr;
    ComPtr<WGC::IGraphicsCaptureItem> item;
    EventRegistrationToken closedToken{};
    std::atomic_bool closed{false};
    std::mutex lock;
    std::function<void()> onClosed;

    ~WindowToken() {
        if (item && closedToken.value != 0)
            item->remove_Closed(closedToken);
    }

    void notifyClosed() {
        closed.store(true);
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> guard(lock);
            cb = std::move(onClosed);
        }
        if (cb)
            cb();
    }
};

namespace {
struct EnumContext {
    QList<WindowEntry>* list = nullptr;
    IGraphicsCaptureItemInterop* interop = nullptr;
};

BOOL CALLBACK enumWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumContext*>(lParam);
    if (!ctx || !ctx->list || !ctx->interop || !IsWindowVisible(hwnd))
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
    const QByteArray classUtf8 = QString::fromWCharArray(classBuf, classLen).toUtf8();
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

    if (!picker::isDesktopWindow(candidate))
        return TRUE;

    // Bind directly to this specific DWM window instance during enumeration.
    // Fail closed if Windows cannot create or track the GraphicsCaptureItem.
    ComPtr<WGC::IGraphicsCaptureItem> item;
    if (FAILED(ctx->interop->CreateForWindow(hwnd, IID_PPV_ARGS(item.GetAddressOf()))) || !item)
        return TRUE;

    auto token = std::make_shared<WindowToken>();
    token->hwnd = hwnd;
    token->item = item;
    std::weak_ptr<WindowToken> weakToken = token;
    auto handler = Make<AgileTypedHandler<ItemClosedHandler, WGC::IGraphicsCaptureItem, IInspectable>>(
        [weakToken](WGC::IGraphicsCaptureItem*) {
            if (auto locked = weakToken.lock())
                locked->notifyClosed();
        });
    if (!handler || FAILED(item->add_Closed(handler.Get(), &token->closedToken)))
        return TRUE;

    // Read the display name from the bound GraphicsCaptureItem itself and reject
    // any entry whose bound item does not match the validated window title.
    HString displayName;
    if (FAILED(item->get_DisplayName(displayName.GetAddressOf())))
        return TRUE;
    UINT32 displayLen = 0;
    const wchar_t* rawDisplay = displayName.GetRawBuffer(&displayLen);
    const QString itemTitle = QString::fromWCharArray(rawDisplay, static_cast<int>(displayLen)).trimmed();
    if (itemTitle.isEmpty() || itemTitle != title || token->closed.load())
        return TRUE;

    ctx->list->append({reinterpret_cast<quintptr>(hwnd), itemTitle, std::move(token)});
    return TRUE;
}
} // namespace

QList<WindowEntry> capturableWindowsWin() {
    QList<WindowEntry> result;
    if (!ensureWinRt())
        return result;
    ensureDispatcherQueue();

    ComPtr<IGraphicsCaptureItemInterop> interop;
    if (FAILED(RoGetActivationFactory(
            HStringReference(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem).Get(),
            IID_PPV_ARGS(interop.GetAddressOf()))) ||
        !interop) {
        return result;
    }

    EnumContext ctx{&result, interop.Get()};
    EnumWindows(enumWindowProc, reinterpret_cast<LPARAM>(&ctx));
    return result;
}

struct WindowCaptureWin::Impl {
    struct Session : std::enable_shared_from_this<Session> {
        WindowHandle token;
        ComPtr<ID3D11Device> d3dDevice;
        ComPtr<ID3D11DeviceContext> d3dContext;
        ComPtr<WGD3D::IDirect3DDevice> winrtDevice;

        std::mutex d3dLock;
        ComPtr<ID3D11Texture2D> staging;
        UINT stagingW = 0;
        UINT stagingH = 0;

        struct PipelineHandles {
            ComPtr<WGC::IGraphicsCaptureSession> session;
            ComPtr<WGC::IDirect3D11CaptureFramePool> pool;
            EventRegistrationToken token{};

            bool empty() const { return !session && !pool; }
        };

        std::mutex stateLock;
        std::condition_variable callbackDone;
        int activeCallbacks = 0;
        std::thread::id callbackThread{};
        std::atomic_bool stopped{false};
        std::atomic_bool paused{false};
        std::atomic_bool minimized{false};
        std::atomic<std::uint64_t> errorEpoch{0};
        std::atomic<std::uint64_t> generationSeed{0};
        std::uint64_t activeGeneration = 0;
        ComPtr<WGC::IDirect3D11CaptureFramePool> framePool;
        ComPtr<WGC::IGraphicsCaptureSession> captureSession;
        EventRegistrationToken frameArrivedToken{};
        std::vector<PipelineHandles> retiredPipelines;
        ABI::Windows::Graphics::SizeInt32 poolSize{0, 0};
        picker::WindowCaptureState captureState;
        std::function<void(QImage, std::uint64_t)> deliver;
        std::function<void(QString)> error;

        void publishStateLocked() {
            minimized.store(captureState.minimized);
            errorEpoch.store(captureState.errorEpoch);
        }

        ~Session() {
            for (auto& handles : retiredPipelines) {
                if (handles.pool && handles.token.value != 0)
                    handles.pool->remove_FrameArrived(handles.token);
                closeWinRt(handles.session.Get());
                closeWinRt(handles.pool.Get());
            }
        }

        struct PipelineCleanup {
            std::shared_ptr<Session> keepAlive;
            PipelineHandles handles;

            void run() {
                if (handles.pool && handles.token.value != 0)
                    handles.pool->remove_FrameArrived(handles.token);
                closeWinRt(handles.session.Get());
                closeWinRt(handles.pool.Get());
                handles.session.Reset();
                handles.pool.Reset();
                if (keepAlive) {
                    std::lock_guard<std::mutex> guard(keepAlive->d3dLock);
                    if (keepAlive->stopped.load() || keepAlive->paused.load()) {
                        keepAlive->staging.Reset();
                        keepAlive->stagingW = 0;
                        keepAlive->stagingH = 0;
                    }
                }
            }
        };

        static VOID CALLBACK runPipelineCleanup(PTP_CALLBACK_INSTANCE, PVOID context) {
            const HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
            auto uninit = qScopeGuard([hr] {
                if (SUCCEEDED(hr))
                    RoUninitialize();
            });
            std::unique_ptr<PipelineCleanup> task(static_cast<PipelineCleanup*>(context));
            try {
                task->run();
            } catch (...) {
            }
        }

        void detachTokenCallback() {
            if (!token)
                return;
            std::lock_guard<std::mutex> guard(token->lock);
            token->onClosed = {};
        }

        PipelineHandles takePipelineLocked() {
            PipelineHandles out;
            out.session = std::move(captureSession);
            out.pool = std::move(framePool);
            out.token = std::exchange(frameArrivedToken, EventRegistrationToken{});
            activeGeneration = 0;
            return out;
        }

        static void schedulePipelineClose(std::shared_ptr<Session> keepAlive, PipelineHandles handles,
                                          bool allowSyncFallback = true) noexcept {
            if (handles.empty() && !keepAlive)
                return;
            std::unique_ptr<PipelineCleanup> task(
                new (std::nothrow) PipelineCleanup{keepAlive, std::move(handles)});
            if (task && TrySubmitThreadpoolCallback(runPipelineCleanup, task.get(), nullptr)) {
                task.release();
                return;
            }
            PipelineHandles pending = task ? std::move(task->handles) : std::move(handles);
            task.reset();
            if (allowSyncFallback) {
                try {
                    PipelineCleanup{std::move(keepAlive), std::move(pending)}.run();
                } catch (...) {
                }
                return;
            }
            if (keepAlive && !pending.empty()) {
                try {
                    std::lock_guard<std::mutex> guard(keepAlive->stateLock);
                    keepAlive->retiredPipelines.push_back(std::move(pending));
                } catch (...) {
                }
            }
        }

        void drainRetired() noexcept {
            try {
                std::vector<PipelineHandles> pending;
                {
                    std::lock_guard<std::mutex> guard(stateLock);
                    pending.swap(retiredPipelines);
                }
                for (auto& handles : pending)
                    schedulePipelineClose(shared_from_this(), std::move(handles), true);
            } catch (...) {
            }
        }

        bool isTargetMinimized() const {
            if (!token || !token->item || token->closed.load())
                return false;
            ABI::Windows::Graphics::SizeInt32 size{};
            if (SUCCEEDED(token->item->get_Size(&size)) && (size.Width <= 0 || size.Height <= 0))
                return true;
            return token->hwnd && !token->closed.load() && IsIconic(token->hwnd) != FALSE;
        }

        void syncWindowState() {
            if (stopped.load() || paused.load())
                return;
            const bool targetMinimized = isTargetMinimized();
            if (!targetMinimized && !minimized.load())
                return;
            PipelineHandles oldHandles;
            std::uint64_t reopenGeneration = 0;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                if (stopped.load() || paused.load())
                    return;
                const bool restored = captureState.syncTarget(targetMinimized, steadyMs());
                publishStateLocked();
                if (restored && activeGeneration != 0) {
                    // Immediately detach the pre-minimize pool so no in-flight or
                    // queued pre-minimize frame can be read while reopening.
                    oldHandles = takePipelineLocked();
                    reopenGeneration = ++generationSeed;
                    activeGeneration = reopenGeneration;
                }
            }
            if (!oldHandles.empty())
                schedulePipelineClose(shared_from_this(), std::move(oldHandles));
            if (reopenGeneration != 0 && !openPipeline({0, 0}, reopenGeneration)) {
                publishError(token->closed.load() ? "Выбранное окно закрыто."
                                                  : "Не удалось продолжить захват выбранного окна.",
                             true, token->closed.load() ? 0 : reopenGeneration);
            }
        }

        bool openPipeline(ABI::Windows::Graphics::SizeInt32 requestedSize = {0, 0},
                          std::uint64_t expectedGeneration = 0) {
            if (!token || !token->item || token->closed.load() || !winrtDevice)
                return false;

            ABI::Windows::Graphics::SizeInt32 rawSize = requestedSize;
            if (rawSize.Width <= 0 || rawSize.Height <= 0) {
                if (FAILED(token->item->get_Size(&rawSize)))
                    return false;
            }
            const bool initiallyMinimized =
                rawSize.Width <= 0 || rawSize.Height <= 0 || isTargetMinimized();
            ABI::Windows::Graphics::SizeInt32 size{std::max<INT32>(1, rawSize.Width),
                                                   std::max<INT32>(1, rawSize.Height)};

            ComPtr<WGC::IDirect3D11CaptureFramePoolStatics2> statics;
            if (FAILED(RoGetActivationFactory(
                    HStringReference(RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool).Get(),
                    IID_PPV_ARGS(statics.GetAddressOf()))) ||
                !statics) {
                return false;
            }

            ComPtr<WGC::IDirect3D11CaptureFramePool> nextPool;
            if (FAILED(statics->CreateFreeThreaded(
                    winrtDevice.Get(), WGD::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, size,
                    nextPool.GetAddressOf())) ||
                !nextPool) {
                return false;
            }

            const std::uint64_t nextGeneration = ++generationSeed;
            std::weak_ptr<Session> weakSelf = shared_from_this();
            auto arrived = Make<AgileTypedHandler<FrameArrivedHandler, WGC::IDirect3D11CaptureFramePool,
                                                  IInspectable>>(
                [weakSelf, nextGeneration](WGC::IDirect3D11CaptureFramePool* sender) {
                    if (auto self = weakSelf.lock())
                        self->onFrameArrived(sender, nextGeneration);
                });
            EventRegistrationToken nextToken{};
            if (!arrived || FAILED(nextPool->add_FrameArrived(arrived.Get(), &nextToken))) {
                closeWinRt(nextPool.Get());
                return false;
            }

            ComPtr<WGC::IGraphicsCaptureSession> nextSession;
            if (FAILED(nextPool->CreateCaptureSession(token->item.Get(), nextSession.GetAddressOf())) ||
                !nextSession) {
                nextPool->remove_FrameArrived(nextToken);
                closeWinRt(nextPool.Get());
                return false;
            }

            PipelineHandles oldHandles;
            bool attached = false;
            bool superseded = false;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                if (expectedGeneration != 0 &&
                    (stopped.load() || paused.load() || activeGeneration != expectedGeneration)) {
                    superseded = true;
                } else if (!stopped.load() && !paused.load() && !token->closed.load()) {
                    oldHandles = takePipelineLocked();
                    framePool = nextPool;
                    captureSession = nextSession;
                    frameArrivedToken = nextToken;
                    poolSize = size;
                    activeGeneration = nextGeneration;
                    if (expectedGeneration == 0) {
                        captureState.reset(initiallyMinimized);
                        publishStateLocked();
                    }
                    attached = true;
                }
            }
            if (!attached) {
                nextPool->remove_FrameArrived(nextToken);
                closeWinRt(nextSession.Get());
                closeWinRt(nextPool.Get());
                return superseded;
            }
            if (!oldHandles.empty())
                schedulePipelineClose(shared_from_this(), std::move(oldHandles), expectedGeneration == 0);

            if (FAILED(nextSession->StartCapture()) || token->closed.load()) {
                if (expectedGeneration != 0) {
                    publishError(token->closed.load() ? "Выбранное окно закрыто."
                                                      : "Не удалось продолжить захват выбранного окна.",
                                 false, nextGeneration);
                    return true;
                }
                PipelineHandles failedHandles;
                {
                    std::lock_guard<std::mutex> guard(stateLock);
                    if (activeGeneration == nextGeneration)
                        failedHandles = takePipelineLocked();
                }
                if (!failedHandles.empty())
                    schedulePipelineClose(shared_from_this(), std::move(failedHandles));
                return false;
            }
            return true;
        }

        void publishError(QString message, bool closeNow = true, std::uint64_t expectedGeneration = 0) {
            std::function<void(QString)> cb;
            PipelineHandles handles;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                if (expectedGeneration != 0 && (paused.load() || activeGeneration != expectedGeneration))
                    return;
                if (stopped.exchange(true))
                    return;
                paused.store(true);
                captureState.reset(false);
                publishStateLocked();
                deliver = {};
                cb = std::move(error);
                if (closeNow)
                    handles = takePipelineLocked();
                ++activeCallbacks;
                callbackThread = std::this_thread::get_id();
            }
            {
                auto finish = qScopeGuard([&] {
                    std::lock_guard<std::mutex> guard(stateLock);
                    if (--activeCallbacks == 0)
                        callbackThread = {};
                    callbackDone.notify_all();
                });
                if (cb)
                    cb(std::move(message));
            }
            detachTokenCallback();
            if (closeNow)
                schedulePipelineClose(shared_from_this(), std::move(handles));
        }

        bool ensureStagingLocked(UINT width, UINT height) {
            if (staging && stagingW == width && stagingH == height)
                return true;
            staging.Reset();
            stagingW = stagingH = 0;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(d3dDevice->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())) || !staging)
                return false;
            stagingW = width;
            stagingH = height;
            return true;
        }

        void onFrameArrived(WGC::IDirect3D11CaptureFramePool* sender, std::uint64_t generation) {
            if (stopped.load() || paused.load() || !token || token->closed.load() || !sender)
                return;

            ComPtr<WGC::IDirect3D11CaptureFramePool> pool;
            std::uint64_t startEpoch = 0;
            bool wasMinimized = false;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                if (stopped.load() || paused.load() || !framePool ||
                    activeGeneration != generation || framePool.Get() != sender) {
                    return;
                }
                wasMinimized = captureState.minimized;
                pool = framePool;
                startEpoch = captureState.errorEpoch;
            }
            if (!pool)
                return;
            if (wasMinimized) {
                // Never read buffered frames from a pre-minimize pool. Wait while
                // minimized, or detach and reopen the pool once the window is restored.
                if (isTargetMinimized())
                    return;
                PipelineHandles oldHandles;
                std::uint64_t reopenGeneration = 0;
                {
                    std::lock_guard<std::mutex> guard(stateLock);
                    if (stopped.load() || paused.load() || token->closed.load() ||
                        activeGeneration != generation || framePool.Get() != pool.Get()) {
                        return;
                    }
                    if (captureState.syncTarget(false, steadyMs())) {
                        oldHandles = takePipelineLocked();
                        reopenGeneration = ++generationSeed;
                        activeGeneration = reopenGeneration;
                    }
                    publishStateLocked();
                }
                if (!oldHandles.empty())
                    schedulePipelineClose(shared_from_this(), std::move(oldHandles), false);
                if (reopenGeneration != 0 && !openPipeline({0, 0}, reopenGeneration)) {
                    publishError(token->closed.load() ? "Выбранное окно закрыто."
                                                      : "Не удалось продолжить захват выбранного окна.",
                                 false, token->closed.load() ? 0 : reopenGeneration);
                }
                return;
            }

            // Drain queued frames and keep only the newest one so slow CPUs never lag behind.
            ComPtr<WGC::IDirect3D11CaptureFrame> latest;
            bool readError = false;
            for (;;) {
                ComPtr<WGC::IDirect3D11CaptureFrame> next;
                const HRESULT hr = pool->TryGetNextFrame(next.GetAddressOf());
                if (FAILED(hr)) {
                    if (latest) {
                        closeWinRt(latest.Get());
                        latest.Reset();
                    }
                    if (hr == RO_E_CLOSED)
                        return;
                    readError = true;
                    break;
                }
                if (!next)
                    break;
                if (latest)
                    closeWinRt(latest.Get());
                latest = std::move(next);
            }
            if (!latest && !readError)
                return;

            ABI::Windows::Graphics::SizeInt32 contentSize{};
            QImage image;
            bool needRecreate = false;
            bool needReopen = false;
            bool deviceFailed = false;
            bool emptyContent = false;
            if (latest) {
                auto closeFrame = qScopeGuard([&] { closeWinRt(latest.Get()); });
                if (FAILED(latest->get_ContentSize(&contentSize))) {
                    readError = true;
                } else if (contentSize.Width <= 0 || contentSize.Height <= 0) {
                    emptyContent = true;
                } else {
                    ComPtr<WGD3D::IDirect3DSurface> surface;
                    ComPtr<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
                    ComPtr<ID3D11Texture2D> texture;
                    if (FAILED(latest->get_Surface(surface.GetAddressOf())) || !surface ||
                        FAILED(surface.As(&access)) ||
                        FAILED(access->GetInterface(IID_PPV_ARGS(texture.GetAddressOf()))) || !texture) {
                        readError = true;
                    } else {
                        D3D11_TEXTURE2D_DESC desc{};
                        texture->GetDesc(&desc);
                        const bool oversized = contentSize.Width > 16384 || contentSize.Height > 16384;
                        const bool cropped = static_cast<UINT>(contentSize.Width) > desc.Width ||
                                             static_cast<UINT>(contentSize.Height) > desc.Height;
                        if (!isBgraFormat(desc.Format) || oversized) {
                            readError = true;
                        } else if (cropped) {
                            needReopen = true;
                        } else {
                            const UINT copyW = static_cast<UINT>(contentSize.Width);
                            const UINT copyH = static_cast<UINT>(contentSize.Height);
                            std::lock_guard<std::mutex> guard(d3dLock);
                            if (d3dDevice->GetDeviceRemovedReason() != S_OK) {
                                deviceFailed = true;
                            } else if (ensureStagingLocked(copyW, copyH)) {
                                const D3D11_BOX box{0, 0, 0, copyW, copyH, 1};
                                d3dContext->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0,
                                                                  &box);
                                D3D11_MAPPED_SUBRESOURCE mapped{};
                                if (SUCCEEDED(d3dContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                                    auto unmap = qScopeGuard([&] { d3dContext->Unmap(staging.Get(), 0); });
                                    if (mapped.pData && mapped.RowPitch >= copyW * 4u) {
                                        QImage nextImage(static_cast<int>(copyW), static_cast<int>(copyH),
                                                         QImage::Format_RGB32);
                                        if (!nextImage.isNull()) {
                                            for (UINT y = 0; y < copyH; ++y) {
                                                const auto* src = reinterpret_cast<const std::uint32_t*>(
                                                    static_cast<const std::uint8_t*>(mapped.pData) +
                                                    static_cast<std::size_t>(y) * mapped.RowPitch);
                                                auto* dst = reinterpret_cast<std::uint32_t*>(
                                                    nextImage.scanLine(int(y)));
                                                for (UINT x = 0; x < copyW; ++x)
                                                    dst[x] = src[x] | 0xFF000000u;
                                            }
                                            nextImage.setColorSpace(QColorSpace::SRgb);
                                            image = std::move(nextImage);
                                        } else {
                                            readError = true;
                                        }
                                    } else {
                                        readError = true;
                                    }
                                } else if (d3dDevice->GetDeviceRemovedReason() != S_OK) {
                                    deviceFailed = true;
                                } else {
                                    readError = true;
                                }
                            } else if (d3dDevice->GetDeviceRemovedReason() != S_OK) {
                                deviceFailed = true;
                            } else {
                                readError = true;
                            }
                            if (stopped.load() || paused.load()) {
                                staging.Reset();
                                stagingW = 0;
                                stagingH = 0;
                            }
                        }
                    }
                }
            }

            if (readError && !deviceFailed && d3dDevice->GetDeviceRemovedReason() != S_OK)
                deviceFailed = true;

            const bool targetMinimized = isTargetMinimized();
            bool failureExpired = false;
            std::uint64_t frameEpoch = 0;
            {
                std::lock_guard<std::mutex> guard(stateLock);
                if (stopped.load() || paused.load() || token->closed.load() ||
                    activeGeneration != generation || framePool.Get() != pool.Get()) {
                    return;
                }
                if (!deviceFailed) {
                    // Discard results from frames started before a state/minimize transition
                    // so a delayed readError or empty frame can never clear minimized state.
                    if (captureState.minimized || captureState.errorEpoch != startEpoch)
                        return;
                    if (targetMinimized) {
                        captureState.syncTarget(true, steadyMs());
                        publishStateLocked();
                        return;
                    }
                    if (emptyContent) {
                        failureExpired = captureState.recordEmptyFrame(false, startEpoch, steadyMs());
                        publishStateLocked();
                        if (!failureExpired)
                            return;
                    } else if (readError || needReopen) {
                        failureExpired = captureState.recordFrameFailure(startEpoch, steadyMs());
                        publishStateLocked();
                    } else if (!image.isNull()) {
                        if (!captureState.acceptValidFrame(startEpoch))
                            return;
                        publishStateLocked();
                    }
                    if (!emptyContent && !needReopen && contentSize.Width > 0 && contentSize.Height > 0 &&
                        contentSize.Width <= 16384 && contentSize.Height <= 16384 &&
                        (contentSize.Width != poolSize.Width || contentSize.Height != poolSize.Height)) {
                        poolSize = contentSize;
                        needRecreate = true;
                    }
                }
                frameEpoch = captureState.errorEpoch;
            }

            if (deviceFailed || failureExpired) {
                publishError("Не удалось продолжить захват выбранного окна.", false, generation);
                return;
            }
            if (needReopen) {
                // Reopening the capture session forces DWM to deliver a fresh full-size frame
                // immediately even when the enlarged window is static.
                if (!openPipeline(contentSize, generation)) {
                    publishError(token->closed.load() ? "Выбранное окно закрыто."
                                                      : "Не удалось продолжить захват выбранного окна.",
                                 false, token->closed.load() ? 0 : generation);
                }
                return;
            }
            if (needRecreate) {
                const HRESULT hr = pool->Recreate(
                    winrtDevice.Get(), WGD::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, contentSize);
                if (FAILED(hr)) {
                    publishError("Не удалось продолжить захват выбранного окна.", false, generation);
                    return;
                }
            }
            if (image.isNull() || readError)
                return;

            std::lock_guard<std::mutex> guard(stateLock);
            if (!stopped.load() && !paused.load() && !token->closed.load() &&
                activeGeneration == generation && framePool.Get() == pool.Get() &&
                frameEpoch == captureState.errorEpoch && deliver) {
                deliver(std::move(image), frameEpoch);
            }
        }
    };

    std::shared_ptr<Session> session;
    QTimer failureWatch;

    Impl() {
        failureWatch.setInterval(500);
        QObject::connect(&failureWatch, &QTimer::timeout, [this] {
            auto s = session;
            if (!s)
                return;
            s->drainRetired();
            s->syncWindowState();
            std::uint64_t expiredGeneration = 0;
            {
                std::lock_guard<std::mutex> guard(s->stateLock);
                if (s->stopped.load() || s->paused.load() || s->activeGeneration == 0)
                    return;
                if (s->captureState.expired(steadyMs()))
                    expiredGeneration = s->activeGeneration;
            }
            if (expiredGeneration != 0) {
                s->publishError("Не удалось продолжить захват выбранного окна.", true, expiredGeneration);
                if (session == s && s->stopped.load())
                    failureWatch.stop();
            }
        });
    }
};

WindowCaptureWin::WindowCaptureWin() : d(std::make_unique<Impl>()) {}
WindowCaptureWin::~WindowCaptureWin() { stop(); }

void WindowCaptureWin::start(WindowHandle handle, std::function<void(QImage, std::uint64_t)> frame,
                             std::function<void(QString)> error) {
    stop();
    if (!handle || !handle->item) {
        if (error)
            error("Выбранное окно недоступно.");
        return;
    }
    if (!ensureWinRt()) {
        if (error)
            error("Не удалось инициализировать захват окна Windows.");
        return;
    }
    ensureDispatcherQueue();

    auto next = std::make_shared<Impl::Session>();
    next->token = std::move(handle);
    if (next->token->closed.load()) {
        if (error)
            error("Выбранное окно закрыто. Выберите источник снова.");
        return;
    }
    if (FAILED(createD3D11Device(next->d3dDevice, next->d3dContext)) ||
        FAILED(wrapDirect3DDevice(next->d3dDevice.Get(), next->winrtDevice))) {
        if (error)
            error("Не удалось открыть выбранное окно.");
        return;
    }

    next->deliver = std::move(frame);
    next->error = std::move(error);
    d->session = next;

    bool alreadyClosed = false;
    {
        std::lock_guard<std::mutex> guard(next->token->lock);
        if (next->token->closed.load()) {
            alreadyClosed = true;
        } else {
            std::weak_ptr<Impl::Session> weak = next;
            next->token->onClosed = [weak] {
                if (auto s = weak.lock())
                    s->publishError("Выбранное окно закрыто.");
            };
        }
    }
    if (alreadyClosed) {
        next->publishError("Выбранное окно закрыто. Выберите источник снова.");
        stop();
        return;
    }

    if (!next->openPipeline()) {
        const bool wasClosed = next->token->closed.load();
        next->publishError(wasClosed ? "Выбранное окно закрыто. Выберите источник снова."
                                     : "Не удалось открыть выбранное окно.");
        stop();
        return;
    }
    d->failureWatch.start();
}

void WindowCaptureWin::setPaused(bool paused) {
    auto s = d->session;
    if (!s)
        return;
    if (paused) {
        d->failureWatch.stop();
        Impl::Session::PipelineHandles handles;
        {
            std::lock_guard<std::mutex> guard(s->stateLock);
            if (s->stopped.load() || s->paused.load())
                return;
            s->paused.store(true);
            s->captureState.reset(false);
            s->publishStateLocked();
            handles = s->takePipelineLocked();
        }
        Impl::Session::schedulePipelineClose(s, std::move(handles));
        s->drainRetired();
        return;
    }

    {
        std::lock_guard<std::mutex> guard(s->stateLock);
        if (s->stopped.load() || !s->paused.load())
            return;
        if (!s->token || s->token->closed.load()) {
            // Release stateLock before calling publishError below.
        } else {
            s->paused.store(false);
        }
    }
    if (!s->token || s->token->closed.load()) {
        s->publishError("Выбранное окно закрыто.");
        return;
    }
    if (!s->openPipeline()) {
        s->publishError(s->token->closed.load() ? "Выбранное окно закрыто."
                                                : "Не удалось продолжить захват выбранного окна.");
        return;
    }
    d->failureWatch.start();
}

void WindowCaptureWin::stop() {
    d->failureWatch.stop();
    auto s = std::exchange(d->session, nullptr);
    if (!s)
        return;
    s->detachTokenCallback();
    Impl::Session::PipelineHandles handles;
    {
        std::unique_lock<std::mutex> guard(s->stateLock);
        s->stopped.store(true);
        s->paused.store(true);
        s->captureState.reset(false);
        s->publishStateLocked();
        s->deliver = {};
        s->error = {};
        handles = s->takePipelineLocked();
        const auto selfThread = std::this_thread::get_id();
        s->callbackDone.wait(guard, [&] {
            return s->activeCallbacks == 0 || s->callbackThread == selfThread;
        });
    }
    s->drainRetired();
    Impl::Session::schedulePipelineClose(std::move(s), std::move(handles));
}

void WindowCaptureWin::syncWindowState() {
    auto s = d->session;
    if (s)
        s->syncWindowState();
}

std::uint64_t WindowCaptureWin::readErrorEpoch() const {
    auto s = d->session;
    return s ? s->errorEpoch.load() : 0;
}

bool WindowCaptureWin::isMinimized() const {
    auto s = d->session;
    return s && s->minimized.load();
}
} // namespace screen
