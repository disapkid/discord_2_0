#include "audio/desktop_audio.hpp"
#include <QOperatingSystemVersion>
#include <qt_windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#endif
#include <algorithm>
#include <atomic>
#include <climits>
#include <thread>

namespace {
using Microsoft::WRL::ComPtr;
using Event = std::unique_ptr<void, decltype(&CloseHandle)>;

Event makeEvent(bool manual = false) {
    return Event(CreateEventW(nullptr, manual, FALSE, nullptr), CloseHandle);
}

// Activation may complete after a share is stopped. Windows retains this COM object
// until then. It owns only a wakeup event, never a pointer back to DesktopAudio.
class Activation final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
    std::atomic<ULONG> references{1};

  public:
    Event ready = makeEvent();
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out)
            return E_POINTER;
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (id == __uuidof(IAgileObject))
            *out = static_cast<IAgileObject*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references;
        if (!count)
            delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(ready.get());
        return S_OK;
    }
};

bool activate(HANDLE quit, ComPtr<IAudioClient>& client) {
#ifdef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
    const auto device = VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK;
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
#else
    // Older MinGW headers omit audioclientactivationparams.h. Match the Windows SDK wire layout.
    constexpr auto device = L"VAD\\Process_Loopback";
    struct {
        DWORD processLoopback, targetProcessId, excludeProcessTree;
    } params{1, GetCurrentProcessId(), 1};
#endif
    static_assert(sizeof(params) == 12);
    PROPVARIANT request{};
    request.vt = VT_BLOB;
    request.blob.cbSize = sizeof(params);
    request.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    ComPtr<Activation> callback;
    callback.Attach(new Activation);
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    if (!callback.Get()->ready ||
        FAILED(ActivateAudioInterfaceAsync(device, __uuidof(IAudioClient), &request, callback.Get(),
                                           operation.GetAddressOf())))
        return false;
    HANDLE events[]{quit, callback.Get()->ready.get()};
    if (WaitForMultipleObjects(2, events, FALSE, 10000) != WAIT_OBJECT_0 + 1)
        return false;
    HRESULT result = E_FAIL;
    ComPtr<IUnknown> audio;
    return SUCCEEDED(operation->GetActivateResult(&result, audio.GetAddressOf())) && SUCCEEDED(result) &&
           audio.Get() && SUCCEEDED(audio->QueryInterface(IID_PPV_ARGS(client.GetAddressOf())));
}
} // namespace

struct DesktopAudio::Impl {
    Event quit = makeEvent(true);
    std::thread worker;

    bool stopped() const { return WaitForSingleObject(quit.get(), 0) == WAIT_OBJECT_0; }

    bool read(DesktopAudio& target, IAudioCaptureClient* capture, HANDLE samples) {
        HANDLE events[]{quit.get(), samples};
        while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            while (!stopped()) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                const auto hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (hr == AUDCLNT_S_BUFFER_EMPTY)
                    break;
                if (FAILED(hr))
                    return false;
                const bool silent = flags & AUDCLNT_BUFFERFLAGS_SILENT;
                const bool valid = frames <= INT_MAX / 4 && (silent || data);
                if (valid && frames) {
                    int bytes = int(frames) * 4;
                    if (silent) {
                        static constexpr char zeros[pcmBytes]{};
                        while (bytes > 0 && !stopped()) {
                            const int n = (std::min)(bytes, pcmBytes);
                            target.push(zeros, n);
                            bytes -= n;
                        }
                    } else {
                        target.push(reinterpret_cast<const char*>(data), bytes);
                    }
                }
                if (FAILED(capture->ReleaseBuffer(frames)) || !valid)
                    return false;
                if (!frames)
                    break;
            }
        }
        return stopped();
    }

    bool capture(DesktopAudio& target) {
        auto samples = makeEvent();
        ComPtr<IAudioClient> client;
        if (!samples || !activate(quit.get(), client) || stopped())
            return false;
        WAVEFORMATEX pcm{WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
        ComPtr<IAudioCaptureClient> input;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &pcm, nullptr)) ||
            FAILED(client->GetService(IID_PPV_ARGS(input.GetAddressOf()))) ||
            FAILED(client->SetEventHandle(samples.get())) || FAILED(client->Start()))
            return false;
        const bool ok = read(target, input.Get(), samples.get());
        client->Stop();
        return ok;
    }

    void run(DesktopAudio& target) {
        const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool ok = SUCCEEDED(hr) && capture(target);
        if (SUCCEEDED(hr))
            CoUninitialize();
        if (!ok && !stopped())
            target.fail("Не удалось захватить звук приложений. Показ экрана продолжится без звука.");
    }
};

DesktopAudio::DesktopAudio() : d(std::make_unique<Impl>()) {}
DesktopAudio::~DesktopAudio() { stop(); }

void DesktopAudio::start() {
    if (d->worker.joinable())
        return;
    if (QOperatingSystemVersion::current() < QOperatingSystemVersion::Windows11)
        return fail("Для передачи звука приложений без голосов из «Доскорда» нужна Windows 11.");
    if (!d->quit || !ResetEvent(d->quit.get()))
        return fail("Не удалось подготовить захват звука приложений.");
    try {
        d->worker = std::thread([this] { d->run(*this); });
    } catch (const std::system_error&) {
        fail("Не удалось запустить захват звука приложений.");
    }
}

void DesktopAudio::stop() {
    if (d->worker.joinable()) {
        SetEvent(d->quit.get());
        d->worker.join();
    }
}
