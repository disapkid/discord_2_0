#include "platform/windows/screen_gpu_win.hpp"
#include "video/screen_color.hpp"
#include <QColorSpace>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstring>

namespace screen {
using Microsoft::WRL::ComPtr;
namespace {
// Perform scaling in linear light for FP16. BGRA8 duplication surfaces are already SDR.
// Store B,G,R,A in the byte order required by QImage::Format_RGB32 on Windows.
constexpr char shader[] = R"hlsl(
Texture2D<float4> desktop : register(t0);
SamplerState linearClamp : register(s0);
RWTexture2D<unorm float4> outputImage : register(u0);
cbuffer Options : register(b0) {
    uint2 outputSize;
    float whiteScale;
    uint scRGB;
};
float transfer(float value) {
    float x = max(value * whiteScale, 0.0);
    float tone = x <= 0.6 ? x : 1.0 - 0.16 / (x - 0.2);
    return tone <= 0.0031308 ? 12.92 * tone : 1.055 * pow(tone, 1.0 / 2.4) - 0.055;
}
[numthreads(8,8,1)]
void main(uint3 pos : SV_DispatchThreadID) {
    if (any(pos.xy >= outputSize)) return;
    float2 uv = (float2(pos.xy) + 0.5) / float2(outputSize);
    float3 c = desktop.SampleLevel(linearClamp, uv, 0).rgb;
    if (scRGB != 0)
        c = float3(transfer(c.r), transfer(c.g), transfer(c.b));
    outputImage[pos.xy] = float4(c.bgr, 1.0);
}
)hlsl";
bool compile(ID3D11Device* device, ID3D11ComputeShader** out) {
    HMODULE library = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library)
        return false;
    bool ok = false;
    {
        auto fn = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(library, "D3DCompile"));
        ComPtr<ID3DBlob> code;
        if (fn && SUCCEEDED(fn(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0",
                               D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr)))
            ok = SUCCEEDED(
                device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, out));
    }
    FreeLibrary(library);
    return ok;
}
} // namespace

struct GpuConverter::State {
    ComPtr<ID3D11ComputeShader> conversion;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Texture2D> input, output, staging;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    QSize srcSize, dstSize;
    struct Options {
        UINT width, height;
        float scale;
        UINT hdr;
    };
    static_assert(sizeof(Options) == 16);

    bool init(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& src, QSize dst) {
        if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 || !compile(device, &conversion))
            return false;
        D3D11_SAMPLER_DESC sample{};
        sample.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sample.AddressU = sample.AddressV = sample.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sample.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sample.MaxAnisotropy = 1;
        if (FAILED(device->CreateSamplerState(&sample, &sampler)))
            return false;
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(Options);
        cb.Usage = D3D11_USAGE_DEFAULT;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&cb, nullptr, &constants)))
            return false;
        // DXGI does not promise BIND_SHADER_RESOURCE on an acquired desktop surface.
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = src.Width;
        desc.Height = src.Height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.Format = src.Format;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &input)) ||
            FAILED(device->CreateShaderResourceView(input.Get(), nullptr, &srv)))
            return false;
        desc.Width = UINT(dst.width());
        desc.Height = UINT(dst.height());
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &output)) ||
            FAILED(device->CreateUnorderedAccessView(output.Get(), nullptr, &uav)))
            return false;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
            return false;
        format = src.Format;
        srcSize = QSize(int(src.Width), int(src.Height));
        dstSize = dst;
        return true;
    }
};

GpuConverter::GpuConverter() = default;
GpuConverter::~GpuConverter() = default;
QImage GpuConverter::convert(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* source,
                             float nits, bool rotated) {
    if (!device || !ctx || !source)
        return {};
    D3D11_TEXTURE2D_DESC src;
    source->GetDesc(&src);
    const bool hdr = src.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if ((!hdr && src.Format != DXGI_FORMAT_B8G8R8A8_UNORM && src.Format != DXGI_FORMAT_B8G8R8X8_UNORM &&
         src.Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
        src.MipLevels != 1 || src.ArraySize != 1 || src.SampleDesc.Count != 1 || !src.Width || !src.Height)
        return {};
    const QSize sourceSize(int(src.Width), int(src.Height));
    const auto dst = captureSize(sourceSize.width(), sourceSize.height(), rotated);
    if (dst.isEmpty())
        return {};
    if (!state || state->srcSize != sourceSize || state->format != src.Format || state->dstSize != dst) {
        auto next = std::make_unique<State>();
        if (!next->init(device, src, dst))
            return {};
        state = std::move(next);
    }
    auto& s = *state;
    const State::Options options{UINT(dst.width()), UINT(dst.height()), whiteScale(nits), hdr ? 1u : 0u};
    ctx->CopyResource(s.input.Get(), source);
    ctx->UpdateSubresource(s.constants.Get(), 0, nullptr, &options, 0, 0);
    ctx->CSSetShader(s.conversion.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, s.constants.GetAddressOf());
    ctx->CSSetShaderResources(0, 1, s.srv.GetAddressOf());
    ctx->CSSetUnorderedAccessViews(0, 1, s.uav.GetAddressOf(), nullptr);
    ctx->CSSetSamplers(0, 1, s.sampler.GetAddressOf());
    ctx->Dispatch((options.width + 7) / 8, (options.height + 7) / 8, 1);
    ID3D11UnorderedAccessView* noTarget = nullptr;
    ID3D11ShaderResourceView* noInput = nullptr;
    ctx->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
    ctx->CSSetShaderResources(0, 1, &noInput);
    ctx->CopyResource(s.staging.Get(), s.output.Get());
    QImage image(dst, QImage::Format_RGB32);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (image.isNull() || FAILED(ctx->Map(s.staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
        return {};
    const size_t bytes = size_t(dst.width()) * 4;
    if (!map.pData || map.RowPitch < bytes) {
        ctx->Unmap(s.staging.Get(), 0);
        return {};
    }
    for (int y = 0; y < dst.height(); ++y)
        std::memcpy(image.scanLine(y), static_cast<const char*>(map.pData) + size_t(y) * map.RowPitch, bytes);
    ctx->Unmap(s.staging.Get(), 0);
    image.setColorSpace(QColorSpace::SRgb);
    return image;
}
} // namespace screen
