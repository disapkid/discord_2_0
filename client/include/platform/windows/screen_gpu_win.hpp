#pragma once
#include <QImage>
#include <memory>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace screen {
// One instance per desktop duplication session. Only the capture thread touches the device.
class GpuConverter {
    struct State;
    std::unique_ptr<State> state;

  public:
    GpuConverter();
    ~GpuConverter();
    QImage convert(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source,
                   float sdrWhiteNits, bool rotated = false);
};
} // namespace screen
