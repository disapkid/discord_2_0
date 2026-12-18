#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "screen_nvenc_win.hpp"
#include "screen_encoder.hpp"
#include "vp8.hpp"
#include <QtEndian>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include "../vendor/nvcodec/nvEncodeAPI.h"
#include <libyuv.h>
#include <algorithm>
#include <cstring>
#include <new>

namespace screen {
namespace {
using Microsoft::WRL::ComPtr;
constexpr int width = 1920, height = 1080, fps = 60;
constexpr uint32_t rates[] = {12000000, 8000000, 4500000};

// Inspect the actual Annex B access unit. A new viewer must be able to start
// at any packet flagged as a keyframe, including an IDR chosen by the driver.
QByteArray packet(const NV_ENC_LOCK_BITSTREAM& output, quint32 sequence, bool requireIdr) {
    const auto* bytes = static_cast<const uint8_t*>(output.bitstreamBufferPtr);
    const uint32_t size = output.bitstreamSizeInBytes;
    if (!bytes || size > packetLimit - videoHeader)
        return {};
    bool sps = false, pps = false;
    for (uint32_t i = 2; i + 2 < size; ++i) {
        if (bytes[i] != 1 || bytes[i - 1] || bytes[i - 2])
            continue;
        const int type = bytes[i + 1] & 31;
        if (type == 7)
            sps = true;
        if (type == 8)
            pps = true;
        if (type != 5 && type != 1)
            continue;
        const bool idr = type == 5;
        if ((idr && !(sps && pps)) || (requireIdr && !idr))
            return {};
        QByteArray data(videoHeader + int(size), Qt::Uninitialized);
        std::memcpy(data.data(), "\x02KH26", 5);
        data[5] = idr ? 1 : 0;
        qToLittleEndian<quint32>(sequence, data.data() + 6);
        std::memcpy(data.data() + videoHeader, bytes, size);
        return data;
    }
    return {};
}
} // namespace

struct NvEncoder::State {
    HMODULE library = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> texture;
    void* session = nullptr;
    NV_ENC_INITIALIZE_PARAMS init{};
    NV_ENC_CONFIG config{};
    NV_ENC_REGISTERED_PTR resource = nullptr;
    NV_ENC_INPUT_PTR mapped = nullptr;
    NV_ENC_OUTPUT_PTR output = nullptr;
    bool initialized = false, locked = false;
    QImage scaled;
    QByteArray nv12;
    QSize content;
    qint64 lastKey = -1;

    ~State() {
        // Also covers partially opened sessions and errors during readback.
        if (locked)
            api.nvEncUnlockBitstream(session, output);
        if (initialized) {
            NV_ENC_PIC_PARAMS eos{};
            eos.version = NV_ENC_PIC_PARAMS_VER;
            eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
            api.nvEncEncodePicture(session, &eos);
        }
        if (mapped)
            api.nvEncUnmapInputResource(session, mapped);
        if (resource)
            api.nvEncUnregisterResource(session, resource);
        if (output)
            api.nvEncDestroyBitstreamBuffer(session, output);
        if (session)
            api.nvEncDestroyEncoder(session);
        if (library)
            FreeLibrary(library);
    }

    bool loadDriver() {
        library = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library)
            return false;
        auto version = reinterpret_cast<decltype(&NvEncodeAPIGetMaxSupportedVersion)>(
            GetProcAddress(library, "NvEncodeAPIGetMaxSupportedVersion"));
        auto create = reinterpret_cast<decltype(&NvEncodeAPICreateInstance)>(
            GetProcAddress(library, "NvEncodeAPICreateInstance"));
        uint32_t supported = 0;
        constexpr uint32_t required = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
        if (!version || !create || version(&supported) != NV_ENC_SUCCESS || supported < required)
            return false;
        api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        return create(&api) == NV_ENC_SUCCESS && api.nvEncOpenEncodeSessionEx &&
               api.nvEncGetEncodePresetConfigEx && api.nvEncInitializeEncoder && api.nvEncRegisterResource &&
               api.nvEncCreateBitstreamBuffer && api.nvEncMapInputResource && api.nvEncEncodePicture &&
               api.nvEncLockBitstream && api.nvEncUnlockBitstream && api.nvEncUnmapInputResource &&
               api.nvEncUnregisterResource && api.nvEncDestroyBitstreamBuffer && api.nvEncDestroyEncoder;
    }

    bool openSession() {
        // Capture may run on the integrated GPU. Never share its immediate
        // context with the encoder or assume that adapter zero is NVIDIA.
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return false;
        ComPtr<IDXGIFactory6> modern;
        factory.As(&modern);
        for (UINT n = 0;; ++n) {
            ComPtr<IDXGIAdapter1> adapter;
            HRESULT hr = modern ? modern->EnumAdapterByGpuPreference(n, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                     IID_PPV_ARGS(&adapter))
                                : factory->EnumAdapters1(n, &adapter);
            if (FAILED(hr))
                return false;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter->GetDesc1(&desc)) || desc.VendorId != 0x10de ||
                (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                continue;
            const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
            if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
                                         D3D11_SDK_VERSION, &device, nullptr, &context)))
                continue;
            NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
            open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
            open.apiVersion = NVENCAPI_VERSION;
            open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
            open.device = device.Get();
            void* handle = nullptr;
            if (api.nvEncOpenEncodeSessionEx(&open, &handle) == NV_ENC_SUCCESS && handle) {
                session = handle;
                return true;
            }
        }
    }

    void setRate(uint32_t rate) {
        auto& rc = config.rcParams;
        rc.averageBitRate = rc.maxBitRate = rate;
        rc.vbvBufferSize = rc.vbvInitialDelay = 2 * rate / fps;
    }

    bool reconfigure(uint32_t rate) {
        if (config.rcParams.averageBitRate == rate)
            return true;
        setRate(rate);
        NV_ENC_RECONFIGURE_PARAMS change{};
        change.version = NV_ENC_RECONFIGURE_PARAMS_VER;
        change.reInitEncodeParams = init;
        return api.nvEncReconfigureEncoder && api.nvEncReconfigureEncoder(session, &change) == NV_ENC_SUCCESS;
    }

    bool start(uint32_t rate) {
        if (!loadDriver() || !openSession())
            return false;
        init.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init.encodeGUID = NV_ENC_CODEC_H264_GUID;
        init.presetGUID = NV_ENC_PRESET_P3_GUID;
        init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init.encodeWidth = init.darWidth = init.maxEncodeWidth = width;
        init.encodeHeight = init.darHeight = init.maxEncodeHeight = height;
        init.frameRateNum = fps;
        init.frameRateDen = 1;
        init.enableEncodeAsync = 0;
        init.enablePTD = 1;
        init.encodeConfig = &config;
        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        if (api.nvEncGetEncodePresetConfigEx(session, init.encodeGUID, init.presetGUID, init.tuningInfo,
                                             &preset) != NV_ENC_SUCCESS)
            return false;
        config = preset.presetCfg;
        config.version = NV_ENC_CONFIG_VER;
        config.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        config.frameFieldMode = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;
        config.gopLength = 45;
        config.frameIntervalP = 1; // IPPP, no B frames
        auto& rc = config.rcParams;
        rc.version = NV_ENC_RC_PARAMS_VER;
        rc.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        rc.multiPass = NV_ENC_MULTI_PASS_DISABLED;
        rc.enableLookahead = rc.lookaheadDepth = 0;
        rc.zeroReorderDelay = 1;
        setRate(rate);
        auto& h264 = config.encodeCodecConfig.h264Config;
        h264.idrPeriod = config.gopLength;
        h264.chromaFormatIDC = 1;
        h264.disableSPSPPS = 0;
        h264.repeatSPSPPS = 1;
        h264.useBFramesAsRef = NV_ENC_BFRAME_REF_MODE_DISABLED;
        auto& vui = h264.h264VUIParameters;
        vui.videoSignalTypePresentFlag = vui.colourDescriptionPresentFlag = 1;
        vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        vui.videoFullRangeFlag = 0;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        if (api.nvEncInitializeEncoder(session, &init) != NV_ENC_SUCCESS)
            return false;
        initialized = true;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)))
            return false;
        NV_ENC_REGISTER_RESOURCE reg{};
        reg.version = NV_ENC_REGISTER_RESOURCE_VER;
        reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.resourceToRegister = texture.Get();
        reg.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
        reg.bufferUsage = NV_ENC_INPUT_IMAGE;
        reg.width = width;
        reg.height = height;
        if (api.nvEncRegisterResource(session, &reg) != NV_ENC_SUCCESS || !reg.registeredResource)
            return false;
        resource = reg.registeredResource;
        NV_ENC_CREATE_BITSTREAM_BUFFER buffer{};
        buffer.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (api.nvEncCreateBitstreamBuffer(session, &buffer) != NV_ENC_SUCCESS || !buffer.bitstreamBuffer)
            return false;
        output = buffer.bitstreamBuffer;
        nv12.resize(width * height * 3 / 2);
        return true;
    }

    bool upload(const QImage& image) {
        const bool bgra = image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32 ||
                          image.format() == QImage::Format_ARGB32_Premultiplied;
        QImage src = bgra ? image : image.convertToFormat(QImage::Format_RGB32);
        if (src.isNull())
            return false;
        const auto size = src.size().scaled(width, height, Qt::KeepAspectRatio);
        const int w = std::max(2, size.width() & ~1), h = std::max(2, size.height() & ~1);
        if (src.size() != QSize(w, h)) {
            if (scaled.size() != QSize(w, h))
                scaled = QImage(w, h, QImage::Format_RGB32);
            if (scaled.isNull() || libyuv::ARGBScale(src.constBits(), int(src.bytesPerLine()), src.width(),
                                                     src.height(), scaled.bits(), int(scaled.bytesPerLine()),
                                                     w, h, libyuv::kFilterBilinear) != 0)
                return false;
            src = scaled;
        }
        // Explicit limited-range BT.709 conversion avoids driver-dependent RGB
        // matrices and reduces the CPU-to-GPU transfer to 1.5 bytes per pixel.
        auto* y = reinterpret_cast<uint8_t*>(nv12.data());
        auto* uv = y + width * height;
        if (content != src.size()) {
            std::memset(y, 16, width * height);
            std::memset(uv, 128, width * height / 2);
            content = src.size();
            lastKey = -1;
        }
        const int left = ((width - w) / 2) & ~1, top = ((height - h) / 2) & ~1;
        if (libyuv::ARGBToNV12Matrix(src.constBits(), int(src.bytesPerLine()), y + top * width + left, width,
                                     uv + (top / 2) * width + left, width, &libyuv::kArgbH709Constants, w,
                                     h) != 0)
            return false;
        context->UpdateSubresource(texture.Get(), 0, nullptr, y, width, 0);
        return SUCCEEDED(device->GetDeviceRemovedReason());
    }

    QByteArray submit(quint32 sequence, qint64 now, bool forceKey) {
        // One in-flight surface. Synchronous readback happens in the worker
        // and completes before either the texture or bitstream can be reused.
        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = resource;
        if (api.nvEncMapInputResource(session, &map) != NV_ENC_SUCCESS || !map.mappedResource)
            return {};
        mapped = map.mappedResource;
        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputWidth = pic.inputPitch = width;
        pic.inputHeight = height;
        pic.inputBuffer = mapped;
        pic.bufferFmt = map.mappedBufferFmt;
        pic.outputBitstream = output;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.inputTimeStamp = sequence;
        pic.inputDuration = 1;
        const bool key = forceKey || lastKey < 0 || now - lastKey >= 750;
        if (key)
            pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        if (api.nvEncEncodePicture(session, &pic) != NV_ENC_SUCCESS)
            return {};
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = output;
        if (api.nvEncLockBitstream(session, &lock) != NV_ENC_SUCCESS)
            return {};
        locked = true;
        auto data = packet(lock, sequence, key);
        if (api.nvEncUnlockBitstream(session, output) != NV_ENC_SUCCESS)
            return {};
        locked = false;
        if (api.nvEncUnmapInputResource(session, mapped) != NV_ENC_SUCCESS)
            return {};
        mapped = nullptr;
        if (!data.isEmpty() && data.at(5))
            lastKey = now;
        return data;
    }
};

NvEncoder::NvEncoder() = default;
NvEncoder::~NvEncoder() = default;

QByteArray NvEncoder::encode(const QImage& image, qint64 nowMs, int pressure, bool forceKey) try {
    if (image.isNull())
        return {};
    const auto rate = rates[std::clamp(pressure, 0, 2)];
    if (state && !state->reconfigure(rate))
        state.reset(); // Some drivers cannot change VBV size mid-stream.
    if (!state) {
        auto next = std::make_unique<State>();
        if (!next->start(rate))
            return {};
        state = std::move(next);
    }
    QByteArray data;
    if (state->upload(image))
        data = state->submit(sequence, nowMs, forceKey);
    if (data.isEmpty())
        state.reset();
    else
        ++sequence;
    return data;
} catch (const std::bad_alloc&) {
    state.reset();
    return {};
}
} // namespace screen
