#include "platform/windows/hdr_capture_win.hpp"
#include "video/screen_color.hpp"
#include "platform/windows/screen_gpu_win.hpp"

#include <QScreen>
#include <QScopeGuard>
#include <QTransform>
#include <QtGui/qscreen_platform.h>
#include <qt_windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <climits>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace screen {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr auto interval = std::chrono::nanoseconds(1000000000 / 60);

struct Monitor {
    HMONITOR handle = nullptr;
    QString name;
    QString path;
};

struct Display {
    QString path;
    bool advanced = false;
    float white = 0;
};

// A GDI source is not a display target. Resolve the selected source to its
// active target before reading Windows' per-monitor SDR brightness slider.
Display displayInfo(const QString& name) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 count = 0, modes = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &count, &modes) != ERROR_SUCCESS || !count)
            break;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(count);
        std::vector<DISPLAYCONFIG_MODE_INFO> details(modes);
        const auto status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &count, paths.data(), &modes,
                                               details.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER)
            continue;
        if (status != ERROR_SUCCESS)
            break;
        for (UINT32 i = 0; i < count; ++i) {
            const auto& source = paths[i].sourceInfo;
            const auto& target = paths[i].targetInfo;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME gdi{};
            gdi.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(gdi), source.adapterId, source.id};
            if (DisplayConfigGetDeviceInfo(&gdi.header) != ERROR_SUCCESS ||
                name.compare(QString::fromWCharArray(gdi.viewGdiDeviceName), Qt::CaseInsensitive) != 0)
                continue;
            Display result;
            DISPLAYCONFIG_TARGET_DEVICE_NAME physical{};
            physical.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(physical), target.adapterId,
                               target.id};
            if (DisplayConfigGetDeviceInfo(&physical.header) == ERROR_SUCCESS)
                result.path = QString::fromWCharArray(physical.monitorDevicePath);
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
            color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(color), target.adapterId,
                            target.id};
            if (DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS)
                result.advanced = color.advancedColorEnabled;
            DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
            level.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(level), target.adapterId,
                            target.id};
            if (DisplayConfigGetDeviceInfo(&level.header) == ERROR_SUCCESS && level.SDRWhiteLevel)
                result.white = float(level.SDRWhiteLevel) * 0.08f;
            return result;
        }
        break;
    }
    return {};
}

bool bgra(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8X8_UNORM ||
           format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}

struct Session {
    ComPtr<IDXGIFactory1> factory;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> source;
    ComPtr<ID3D11Texture2D> staging;
    GpuConverter gpu;
    Display display;
    DXGI_MODE_ROTATION rotation = DXGI_MODE_ROTATION_IDENTITY;
    bool gpuAvailable = true;
    float white = 80;

    HRESULT open(Monitor& monitor, bool forceBgra) {
        auto hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
        if (FAILED(hr))
            return hr;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            hr = factory->EnumAdapters1(i, adapter.GetAddressOf());
            if (FAILED(hr))
                return hr;
            for (UINT j = 0;; ++j) {
                ComPtr<IDXGIOutput> output;
                if (FAILED(adapter->EnumOutputs(j, output.GetAddressOf())))
                    break;
                DXGI_OUTPUT_DESC desc{};
                if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop)
                    continue;
                const auto name = QString::fromWCharArray(desc.DeviceName);
                const bool same = monitor.handle ? monitor.handle == desc.Monitor
                                                 : name.compare(monitor.name, Qt::CaseInsensitive) == 0;
                if (!same && monitor.path.isEmpty())
                    continue;
                display = displayInfo(name);
                // Mode changes can replace HMONITOR. Follow the same physical
                // monitor, never an unrelated screen that inherited its handle.
                if (!monitor.path.isEmpty() && monitor.path != display.path && (!same || !display.path.isEmpty()))
                    continue;
                if (!display.path.isEmpty())
                    monitor.path = display.path;
                monitor.name = name;
                monitor.handle = desc.Monitor;
                ComPtr<IDXGIOutput6> modern;
                DXGI_OUTPUT_DESC1 colors{};
                const bool hdr = SUCCEEDED(output.As(&modern)) && SUCCEEDED(modern->GetDesc1(&colors)) &&
                                 (colors.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                                  colors.ColorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020 ||
                                  colors.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
                white = display.white > 0 ? display.white : (hdr || display.advanced ? 203.f : 80.f);

                // Create the device on the adapter physically driving this output.
                hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                       device.GetAddressOf(), nullptr, context.GetAddressOf());
                if (FAILED(hr))
                    return hr;
                ComPtr<IDXGIOutput5> extended;
                if (SUCCEEDED(output.As(&extended))) {
                    // Let DXGI convert other scan-out formats. In particular, never
                    // reinterpret a 10-bit PQ back buffer as linear scRGB.
                    const DXGI_FORMAT formats[]{DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                DXGI_FORMAT_B8G8R8A8_UNORM};
                    const bool allowFloat = !forceBgra && (hdr || display.advanced || display.path.isEmpty());
                    hr = extended->DuplicateOutput1(device.Get(), 0, allowFloat ? 2 : 1,
                                                    formats + (allowFloat ? 0 : 1), source.GetAddressOf());
                    if (FAILED(hr) && hr != E_INVALIDARG && hr != DXGI_ERROR_UNSUPPORTED && hr != E_NOTIMPL)
                        return hr;
                }
                if (!source.Get()) {
                    ComPtr<IDXGIOutput1> legacy;
                    hr = output.As(&legacy);
                    if (FAILED(hr))
                        return hr;
                    hr = legacy->DuplicateOutput(device.Get(), source.GetAddressOf());
                    if (FAILED(hr))
                        return hr;
                }
                DXGI_OUTDUPL_DESC info{};
                source->GetDesc(&info);
                rotation = info.Rotation == DXGI_MODE_ROTATION_UNSPECIFIED ? desc.Rotation : info.Rotation;
                return S_OK;
            }
        }
    }

    QImage readback(ID3D11Texture2D* texture, D3D11_TEXTURE2D_DESC desc, bool rotated) {
        D3D11_TEXTURE2D_DESC existing{};
        if (staging.Get())
            staging->GetDesc(&existing);
        if (desc.Width != existing.Width || desc.Height != existing.Height || desc.Format != existing.Format) {
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.BindFlags = desc.MiscFlags = 0;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.ReleaseAndGetAddressOf())))
                return {};
        }
        context->CopyResource(staging.Get(), texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return {};
        const auto unmap = qScopeGuard([&] { context->Unmap(staging.Get(), 0); });
        const bool fp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        QImage image;
        if (mapped.pData && mapped.RowPitch <= INT_MAX && mapped.RowPitch >= desc.Width * (fp16 ? 8u : 4u)) {
            if (fp16) {
                image = fromScRgb(mapped.pData, int(desc.Width), int(desc.Height), int(mapped.RowPitch),
                                  white, rotated);
            } else {
                // Both BGRA and BGRX have the in-memory order of RGB32 on Windows.
                // Own the pixels before Unmap, preserving the driver's row stride.
                image = QImage(static_cast<const uchar*>(mapped.pData), int(desc.Width), int(desc.Height),
                               int(mapped.RowPitch), QImage::Format_RGB32).copy();
            }
        }
        return image;
    }

    HRESULT convert(IDXGIResource* frame, QImage& image) {
        ComPtr<ID3D11Texture2D> texture;
        auto hr = frame->QueryInterface(IID_PPV_ARGS(texture.GetAddressOf()));
        if (FAILED(hr))
            return hr;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (!desc.Width || !desc.Height || desc.MipLevels != 1 || desc.ArraySize != 1 ||
            desc.SampleDesc.Count != 1)
            return E_UNEXPECTED;
        const bool fp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (!fp16 && !bgra(desc.Format))
            return DXGI_ERROR_UNSUPPORTED;
        const bool rotated = rotation == DXGI_MODE_ROTATION_ROTATE90 || rotation == DXGI_MODE_ROTATION_ROTATE270;
        const bool scale = desc.Width > (rotated ? 1080u : 1920u) || desc.Height > (rotated ? 1920u : 1080u);
        const bool unorm = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM;
        if (gpuAvailable && (fp16 || (scale && unorm))) {
            image = gpu.convert(device.Get(), context.Get(), texture.Get(), white, rotated);
            gpuAvailable = !image.isNull();
        }
        if (image.isNull())
            image = readback(texture.Get(), desc, rotated);
        if (image.isNull())
            return FAILED(device->GetDeviceRemovedReason()) ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL;
        if (rotation >= DXGI_MODE_ROTATION_ROTATE90 && rotation <= DXGI_MODE_ROTATION_ROTATE270)
            image = image.transformed(QTransform().rotate(90 * (rotation - DXGI_MODE_ROTATION_IDENTITY)));
        return image.isNull() ? E_FAIL : S_OK;
    }
};
} // namespace

struct HdrCaptureWin::Impl {
    // The low bit is pause. An epoch changes on every transition so an old frame
    // cannot be delivered after a fast pause/resume, even if GPU work was pending.
    static constexpr quint64 stopped = quint64(1) << 63;
    static constexpr quint64 removed = quint64(1) << 62;
    std::atomic<quint64> state{stopped};
    // Pair publication with setPaused(): by the time the GUI clears its latest
    // image, no old callback may still replace it. Keep GPU work outside the lock.
    std::mutex publishing;
    Handle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    Handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE), CloseHandle};
    QMetaObject::Connection disconnected;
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

    HRESULT capture(Session& session, const Monitor& monitor, quint64 epoch,
                    const std::function<void(QImage)>& deliver, int& failures) {
        auto next = Clock::now();
        auto check = next + 1s;
        const auto firstDeadline = next + 3s;
        bool sent = false;
        while (state.load() == epoch) {
            const auto now = Clock::now();
            if (now >= check) {
                if (!session.factory->IsCurrent())
                    return DXGI_ERROR_ACCESS_LOST;
                const auto info = displayInfo(monitor.name);
                if (!info.path.isEmpty() && !monitor.path.isEmpty() && info.path != monitor.path)
                    return DXGI_ERROR_NOT_FOUND;
                if (info.advanced != session.display.advanced || info.white != session.display.white)
                    return DXGI_ERROR_ACCESS_LOST;
                check = now + 1s;
            }
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> frame;
            auto hr = session.source->AcquireNextFrame(20, &info, frame.GetAddressOf());
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                if (!sent && now >= firstDeadline)
                    return hr;
                continue;
            }
            if (FAILED(hr))
                return hr;
            const auto acquired = Clock::now();
            if (state.load() == epoch && (!sent || info.LastPresentTime.QuadPart != 0)) {
                QImage image;
                hr = frame.Get() ? session.convert(frame.Get(), image) : E_UNEXPECTED;
                std::lock_guard<std::mutex> lock(publishing);
                if (SUCCEEDED(hr) && state.load() == epoch) {
                    deliver(std::move(image));
                    failures = 0;
                    sent = true;
                }
            }
            frame.Reset();
            if (SUCCEEDED(hr)) {
                // Hold the frame until the next acquire. DXGI coalesces changes while
                // we own it, instead of queuing every refresh of a 144/240 Hz panel.
                if (acquired - next >= interval)
                    next = acquired;
                next += interval;
                waitUntil(next, epoch);
            }
            const auto released = session.source->ReleaseFrame();
            if (FAILED(hr) || FAILED(released))
                return FAILED(hr) ? hr : released;
        }
        return S_OK;
    }

    void run(Monitor monitor, const std::function<void(QImage)>& deliver,
             const std::function<void(QString)>& error) {
        int failures = 0;
        bool forceBgra = false;
        for (;;) {
            const auto epoch = state.load();
            if (epoch & stopped)
                return;
            if (epoch & removed)
                return error("Выбранный монитор отключён.");
            if (epoch & 1) {
                WaitForSingleObject(wake.get(), INFINITE);
                failures = 0;
                continue;
            }
            HRESULT hr;
            {
                Session session;
                hr = session.open(monitor, forceBgra);
                if (SUCCEEDED(hr))
                    hr = capture(session, monitor, epoch, deliver, failures);
            }
            if (epoch != state.load())
                continue;
            if (hr == DXGI_ERROR_UNSUPPORTED && !forceBgra) {
                forceBgra = true;
                continue;
            }
            if (++failures > 6 || hr == DXGI_ERROR_WAIT_TIMEOUT)
                return error(hr == DXGI_ERROR_NOT_FOUND ? "Выбранный монитор недоступен."
                                                        : "Не удалось продолжить захват экрана через DirectX.");
            // Display mode, HDR or desktop switch: recreate the device and duplication.
            waitUntil(Clock::now() + (failures == 1 ? 30ms : 250ms), epoch);
        }
    }
};

HdrCaptureWin::HdrCaptureWin() : d(std::make_unique<Impl>()) {}
HdrCaptureWin::~HdrCaptureWin() { stop(); }

void HdrCaptureWin::start(QScreen* screen, std::function<void(QImage)> frame,
                          std::function<void(QString)> error) {
    stop();
    if (!screen || !d->wake)
        return error("Не удалось открыть выбранный монитор.");
    auto native = screen->nativeInterface<QNativeInterface::QWindowsScreen>();
    Monitor monitor{native ? native->handle() : nullptr, screen->name(), {}};
    d->state.store(0);
    d->disconnected = QObject::connect(screen, &QObject::destroyed, [this] {
        d->state.fetch_or(Impl::removed);
        SetEvent(d->wake.get());
    });
    try {
        d->worker = std::thread([this, monitor, frame = std::move(frame), error] {
            try {
                d->run(monitor, frame, error);
            } catch (const std::exception&) {
                if (!(d->state.load() & Impl::stopped))
                    error("Не удалось обработать кадр выбранного монитора.");
            }
        });
    } catch (const std::system_error&) {
        stop();
        error("Не удалось создать поток захвата экрана.");
    }
}

void HdrCaptureWin::setPaused(bool paused) {
    std::lock_guard<std::mutex> lock(d->publishing);
    if (bool(d->state.load() & 1) != paused) {
        d->state.fetch_add(1);
        SetEvent(d->wake.get());
    }
}

void HdrCaptureWin::stop() {
    QObject::disconnect(d->disconnected);
    d->state.fetch_or(Impl::stopped);
    if (d->worker.joinable()) {
        SetEvent(d->wake.get());
        d->worker.join();
    }
}
} // namespace screen
