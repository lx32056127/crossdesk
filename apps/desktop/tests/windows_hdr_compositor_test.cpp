#include "d3d11_hdr_compositor.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
}
int main() {
  try {
    using Microsoft::WRL::ComPtr;
    using DirectX::PackedVector::XMConvertFloatToHalf;
    using DirectX::PackedVector::XMConvertHalfToFloat;
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "device");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 64; desc.Height = 32; desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> video;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &video)), "video texture");
    std::vector<uint16_t> pixels(64 * 32 * 4);
    for (size_t i = 0; i < pixels.size(); i += 4) {
      pixels[i] = XMConvertFloatToHalf(12.5f); pixels[i + 1] = XMConvertFloatToHalf(2);
      pixels[i + 2] = XMConvertFloatToHalf(0.5f); pixels[i + 3] = XMConvertFloatToHalf(1);
    }
    context->UpdateSubresource(video.Get(), 0, nullptr, pixels.data(), 64 * 8, 0);
    std::vector<uint8_t> ui(64 * 64 * 4, 0), reversed(ui.size());
    for (unsigned y = 0; y < 16; ++y) for (unsigned x = 0; x < 64; ++x) {
      ui[(y * 64 + x) * 4 + 1] = ui[(y * 64 + x) * 4 + 3] = 255;
    }
    ui[(32 * 64 + 32) * 4] = ui[(32 * 64 + 32) * 4 + 3] = 128;
    for (unsigned y = 0; y < 64; ++y)
      std::copy_n(ui.data() + y * 64 * 4, 64 * 4, reversed.data() + (63 - y) * 64 * 4);
    crossdesk::D3D11HdrCompositor compositor(device.Get());
    for (bool flip : {false, true}) {
      auto* output = compositor.Compose(video.Get(), flip ? reversed.data() : ui.data(), 64 * 4, 64, 64, 16, flip, 203);
      Check(output, "HDR UI composition");
      output->GetDesc(&desc); desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> readback;
      Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)), "readback");
      context->CopyResource(readback.Get(), output);
      D3D11_MAPPED_SUBRESOURCE map{};
      Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &map)), "map");
      const auto sample = [&](unsigned x, unsigned y, unsigned channel) {
        const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch);
        return XMConvertHalfToFloat(row[x * 4 + channel]);
      };
      const double alpha = 128.0 / 255;
      const bool bar = sample(32, 8, 0) == 0 && std::abs(sample(32, 8, 1) - 203.0 / 80) < 0.005;
      const bool letterbox = sample(32, 20, 0) == 0 && sample(32, 20, 1) == 0;
      const bool hdr = sample(30, 32, 0) == 12.5f && sample(30, 32, 1) == 2.0f;
      const bool blend = std::abs(sample(32, 32, 0) - (12.5 * (1 - alpha) + alpha * 203 / 80)) < 0.01 &&
          std::abs(sample(32, 32, 1) - 2 * (1 - alpha)) < 0.005 && sample(32, 32, 3) == 1;
      context->Unmap(readback.Get(), 0);
      Check(bar && letterbox && hdr && blend, "HDR UI brightness, orientation, letterbox or premultiplied blend changed");
    }
    Check(!compositor.Compose(video.Get(), ui.data(), 1, 64, 64, 16, false) &&
          !compositor.Compose(video.Get(), ui.data(), 256, 64, 64, 64, false), "invalid compositor bounds accepted");
    std::cout << "HDR highlights, UI white level, premultiplied blending, GL row orientation and letterbox passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
