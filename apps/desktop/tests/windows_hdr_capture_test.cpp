#include "dxgi_hdr_converter.h"
#include "d3d11_hdr_video.h"
#include <DirectXPackedVector.h>
#include <dxgi1_2.h>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
}
int main() {
  try {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "factory");
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;; ++i) {
      ComPtr<IDXGIAdapter1> candidate;
      Check(factory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND, "NVIDIA adapter missing");
      DXGI_ADAPTER_DESC1 desc{}; candidate->GetDesc1(&desc);
      if (desc.VendorId == 0x10de) { adapter = candidate; break; }
    }
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    Check(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "capture device");
    const auto release = [](minirtc::CpuP010Frame* p) { if (p) p->Release(); };
    std::unique_ptr<minirtc::CpuP010Frame, decltype(release)> retained(nullptr, release);
    uint16_t old_sample = 0;
    {
      crossdesk::DxgiHdrConverter converter(device.Get());
      crossdesk::D3D11HdrVideo presenter(device.Get());
      for (unsigned round = 0; round < 4; ++round) {
        const UINT w = round % 2 ? 128 : 64, h = w / 2;
        const bool half = round < 2;
        const std::array<std::array<float, 3>, 8> colors{{{0, 0, 0}, {1, 1, 1}, {2.5375f, 2.5375f, 2.5375f},
            {12.5f, 12.5f, 12.5f}, {125, 125, 125}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        std::vector<float> pixels(size_t(w) * h * 4);
        std::vector<uint16_t> halves(pixels.size());
        for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) for (UINT c = 0; c < 4; ++c) {
          const size_t index = (size_t(y) * w + x) * 4 + c;
          float value = c == 3 ? 1 : colors[x / (w / 8)][c];
          halves[index] = DirectX::PackedVector::XMConvertFloatToHalf(value);
          pixels[index] = half ? DirectX::PackedVector::XMConvertHalfToFloat(halves[index]) : value;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w; desc.Height = h; desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = half ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
        ComPtr<ID3D11Texture2D> source;
        Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &source)), "synthetic HDR texture");
        context->UpdateSubresource(source.Get(), 0, nullptr,
            half ? static_cast<void*>(halves.data()) : static_cast<void*>(pixels.data()), w * (half ? 8 : 16), 0);
        std::unique_ptr<minirtc::CpuP010Frame, decltype(release)> output(converter.Convert(source.Get()), release);
        Check(bool(output), "GPU HDR conversion");
        std::vector<uint16_t> reference(size_t(w) * h * 3 / 2);
        Check(minirtc::hdr::ScRgbToP010(pixels.data(), w * 4, reference.data(), reference.data() + size_t(w) * h,
                w * 2, w, h), "CPU HDR reference");
        for (size_t i = 0; i < reference.size(); ++i)
          Check((output->Pixels()[i] & 63) == 0 && std::abs(int(output->Pixels()[i] >> 6) - int(reference[i] >> 6)) <= 1,
                "GPU PQ/gamut/range/UV averaging differs from reference");
        auto* display = presenter.Convert(*output->Descriptor());
        Check(display, "GPU PQ to scRGB display conversion");
        D3D11_TEXTURE2D_DESC display_desc{}; display->GetDesc(&display_desc);
        Check(display_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT, "HDR output lost floating-point format");
        display_desc.Usage = D3D11_USAGE_STAGING; display_desc.BindFlags = display_desc.MiscFlags = 0;
        display_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> readable;
        Check(SUCCEEDED(device->CreateTexture2D(&display_desc, nullptr, &readable)), "HDR display readback allocation");
        context->CopyResource(readable.Get(), display);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Check(SUCCEEDED(context->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "HDR display readback");
        bool correct = true;
        for (size_t color = 0; color < colors.size(); ++color) {
          const unsigned x = unsigned((color * 2 + 1) * w / 16);
          const auto* pixel = reinterpret_cast<const uint16_t*>(
              static_cast<const uint8_t*>(mapped.pData) + size_t(h / 3) * mapped.RowPitch) + x * 4;
          for (unsigned channel = 0; channel < 3; ++channel) {
            const double actual = DirectX::PackedVector::XMConvertHalfToFloat(pixel[channel]);
            const double expected = pixels[(size_t(h / 3) * w + x) * 4 + channel];
            correct &= std::abs(actual - expected) <= 0.03 * std::max(1.0, expected);
          }
          correct &= DirectX::PackedVector::XMConvertHalfToFloat(pixel[3]) == 1.0f;
        }
        context->Unmap(readable.Get(), 0);
        Check(correct, "HDR display clipped highlights or changed absolute luminance/primaries");
        if (!retained) {
          old_sample = output->Pixels()[w / 8];
          retained.reset(output.release());
        }
      }
      D3D11_TEXTURE2D_DESC desc{}; desc.Width = 64; desc.Height = 32;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      ComPtr<ID3D11Texture2D> sdr;
      Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &sdr)) && !converter.Convert(sdr.Get()),
            "SDR texture silently accepted as linear HDR");
    }
    Check(retained->Pixels()[8] == old_sample, "capture resize/destruction changed a retained HDR frame");
    std::cout << "GPU scRGB FP16/FP32 -> P010 PQ -> HDR FP16, luminance, gamut, chroma, resize and retained pixels passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
