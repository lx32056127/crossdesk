#include "d3d11_hdr_video.h"

#include <d3dcompiler.h>
#include "native_video_frame.h"
#include "hdr_color.h"
#include "rd_log.h"

namespace crossdesk {
using Microsoft::WRL::ComPtr;
namespace {
constexpr char shader[] = R"hlsl(
Texture2D<float> y_plane : register(t0);
Texture2D<float2> uv_plane : register(t1);
float4 Vertex(uint id : SV_VertexID) : SV_Position {
  return float4(id == 2 ? 3.0 : -1.0, id == 1 ? 3.0 : -1.0, 0, 1);
}
float3 ToNits(float3 pq) {
  float3 p = pow(saturate(pq), 32.0 / 2523.0);
  return 10000.0 * pow(max(p - (3424.0 / 4096.0), 0.0) /
      ((2413.0 / 128.0) - (2392.0 / 128.0) * p), 16384.0 / 2610.0);
}
float4 Pixel(float4 position : SV_Position) : SV_Target {
  int2 p = int2(position.xy);
  float y = (y_plane.Load(int3(p, 0)) * (65535.0 / 64.0) - 64.0) / 876.0;
  float2 uv = (uv_plane.Load(int3(p / 2, 0)) * (65535.0 / 64.0) - 512.0) / 896.0;
  float r = y + 1.4746 * uv.y, b = y + 1.8814 * uv.x;
  float g = (y - 0.2627 * r - 0.0593 * b) / 0.6780;
  float3 wide = ToNits(float3(r, g, b));
  // Negative scRGB values encode colors outside Rec.709 and are retained.
  float3 rgb = float3(dot(wide, float3(1.660491002, -0.587641139, -0.072849863)),
                     dot(wide, float3(-0.124550475, 1.132899897, -0.008349422)),
                     dot(wide, float3(-0.018150763, -0.100578898, 1.118729661)));
  return float4(rgb / 80.0, 1.0);
}
)hlsl";
}
bool D3D11HdrVideo::Initialize(UINT width, UINT height) {
  if (!device_ || device_->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 ||
      !minirtc::hdr::ValidImage(width, height)) return false;
  device_->GetImmediateContext(&context_);
  ComPtr<ID3DBlob> vs, ps, error;
  const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& result) {
    error.Reset();
    if (SUCCEEDED(D3DCompile(shader, sizeof(shader) - 1, "crossdesk-hdr-display", nullptr, nullptr,
        entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &result, &error))) return true;
    LOG_WARN("HDR display shader failed: {}", error ? static_cast<const char*>(error->GetBufferPointer()) : entry);
    return false;
  };
  if (!compile("Vertex", "vs_5_0", vs) || !compile("Pixel", "ps_5_0", ps) ||
      FAILED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex_)) ||
      FAILED(device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel_))) return false;
  D3D11_RASTERIZER_DESC raster{};
  raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
  if (FAILED(device_->CreateRasterizerState(&raster, &rasterizer_))) return false;
  const auto plane = [&](UINT w, UINT h, DXGI_FORMAT format, ComPtr<ID3D11Texture2D>& texture,
                         ComPtr<ID3D11ShaderResourceView>& view) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w; desc.Height = h; desc.Format = format;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &texture)) &&
        SUCCEEDED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view));
  };
  if (!plane(width, height, DXGI_FORMAT_R16_UNORM, y_, y_view_) ||
      !plane(width / 2, height / 2, DXGI_FORMAT_R16G16_UNORM, uv_, uv_view_)) return false;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width; desc.Height = height; desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &output_)) ||
      FAILED(device_->CreateRenderTargetView(output_.Get(), nullptr, &target_))) return false;
  width_ = width; height_ = height;
  return true;
}
ID3D11Texture2D* D3D11HdrVideo::Convert(const MiniRtcNativeVideoFrame& frame) {
  if (!minirtc::GetNativeVideoFrame(&frame) || frame.type != MiniRtcNativeVideoFrameCpuP010) return nullptr;
  if (width_ != frame.width || height_ != frame.height) {
    auto device = device_; *this = D3D11HdrVideo(device.Get());
    if (!Initialize(frame.width, frame.height)) return nullptr;
  }
  const auto& source = frame.payload.cpu_p010;
  context_->UpdateSubresource(y_.Get(), 0, nullptr, source.pixels, source.stride, 0);
  context_->UpdateSubresource(uv_.Get(), 0, nullptr, source.pixels + size_t(source.stride / 2) * height_, source.stride, 0);
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(vertex_.Get(), nullptr, 0); context_->PSSetShader(pixel_.Get(), nullptr, 0);
  context_->GSSetShader(nullptr, nullptr, 0);
  context_->RSSetState(rasterizer_.Get());
  const D3D11_VIEWPORT viewport{0, 0, float(width_), float(height_), 0, 1};
  context_->RSSetViewports(1, &viewport);
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffff); context_->OMSetDepthStencilState(nullptr, 0);
  auto* target = target_.Get(); context_->OMSetRenderTargets(1, &target, nullptr);
  ID3D11ShaderResourceView* views[]{y_view_.Get(), uv_view_.Get()};
  context_->PSSetShaderResources(0, 2, views); context_->Draw(3, 0);
  views[0] = views[1] = nullptr; context_->PSSetShaderResources(0, 2, views);
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  return output_.Get();
}
}  // namespace crossdesk
