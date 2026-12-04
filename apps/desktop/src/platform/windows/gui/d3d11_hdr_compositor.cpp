#include "d3d11_hdr_compositor.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include "rd_log.h"

namespace crossdesk {
using Microsoft::WRL::ComPtr;
namespace {
constexpr char shader[] = R"hlsl(
Texture2D<float4> video : register(t0);
Texture2D<float4> overlay : register(t1);
SamplerState sampling : register(s0);
cbuffer Geometry : register(b0) { float4 rect; float4 screen; };
struct VertexOutput { float4 position : SV_Position; float2 uv : TEXCOORD0; };
VertexOutput Vertex(uint id : SV_VertexID) {
  VertexOutput result;
  result.position = float4(id == 2 ? 3.0 : -1.0, id == 1 ? 3.0 : -1.0, 0, 1);
  result.uv = float2((result.position.x + 1) * 0.5, (1 - result.position.y) * 0.5);
  return result;
}
float3 Linear(float3 srgb) {
  return float3(srgb.r <= 0.04045 ? srgb.r / 12.92 : pow((srgb.r + 0.055) / 1.055, 2.4),
                srgb.g <= 0.04045 ? srgb.g / 12.92 : pow((srgb.g + 0.055) / 1.055, 2.4),
                srgb.b <= 0.04045 ? srgb.b / 12.92 : pow((srgb.b + 0.055) / 1.055, 2.4));
}
float4 Pixel(VertexOutput input) : SV_Target {
  float2 position = input.uv;
  float2 v = (position - rect.xy) / rect.zw;
  float3 scene = all(v >= 0) && all(v <= 1) ? video.Sample(sampling, v).rgb : 0;
  int2 location = int2(input.position.xy);
  if (screen.z > 0.5) location.y = int(screen.y) - 1 - location.y;
  float4 ui = overlay.Load(int3(location, 0));
  float3 color = ui.a > 0 ? saturate(ui.rgb / ui.a) : 0;
  return float4(scene * (1.0 - ui.a) + Linear(color) * ui.a * screen.w, 1.0);
}
)hlsl";
}
bool D3D11HdrCompositor::Initialize(UINT width, UINT height) {
  if (!device_ || !width || !height || width > 16384 || height > 16384 ||
      uint64_t(width) * height > 64U * 1024U * 1024U) return false;
  device_->GetImmediateContext(&context_);
  ComPtr<ID3DBlob> vs, ps, error;
  const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& result) {
    error.Reset();
    if (SUCCEEDED(D3DCompile(shader, sizeof(shader) - 1, "crossdesk-hdr-compositor", nullptr, nullptr,
        entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &result, &error))) return true;
    LOG_WARN("HDR UI shader failed: {}", error ? static_cast<const char*>(error->GetBufferPointer()) : entry);
    return false;
  };
  if (!compile("Vertex", "vs_5_0", vs) || !compile("Pixel", "ps_5_0", ps) ||
      FAILED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex_)) ||
      FAILED(device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel_))) return false;
  D3D11_RASTERIZER_DESC raster{};
  raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
  D3D11_SAMPLER_DESC sample{};
  sample.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sample.AddressU = sample.AddressV = sample.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sample.MaxLOD = D3D11_FLOAT32_MAX;
  D3D11_BUFFER_DESC buffer{}; buffer.ByteWidth = 32; buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateRasterizerState(&raster, &rasterizer_)) ||
      FAILED(device_->CreateSamplerState(&sample, &sampler_)) ||
      FAILED(device_->CreateBuffer(&buffer, nullptr, &constants_))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width; desc.Height = height; desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &ui_)) ||
      FAILED(device_->CreateShaderResourceView(ui_.Get(), nullptr, &ui_view_))) return false;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &output_)) ||
      FAILED(device_->CreateRenderTargetView(output_.Get(), nullptr, &target_))) return false;
  width_ = width; height_ = height;
  return true;
}
ID3D11Texture2D* D3D11HdrCompositor::Compose(ID3D11Texture2D* video, const uint8_t* rgba,
    UINT stride, UINT width, UINT height, UINT top, bool bottom_up, float ui_white_nits) {
  if (!video || !rgba || width > UINT32_MAX / 4 || stride < width * 4 ||
      top >= height || !std::isfinite(ui_white_nits) || ui_white_nits <= 0 || ui_white_nits > 1000) return nullptr;
  ComPtr<ID3D11Device> device; video->GetDevice(&device);
  D3D11_TEXTURE2D_DESC desc{}; video->GetDesc(&desc);
  if (device.Get() != device_.Get() || desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
      !desc.Width || !desc.Height) return nullptr;
  if (width_ != width || height_ != height) {
    *this = D3D11HdrCompositor(device.Get());
    if (!Initialize(width, height)) return nullptr;
  }
  ComPtr<ID3D11ShaderResourceView> video_view;
  if (FAILED(device_->CreateShaderResourceView(video, nullptr, &video_view))) return nullptr;
  const double factor = std::min(double(width) / desc.Width, double(height - top) / desc.Height);
  const float vw = float(desc.Width * factor), vh = float(desc.Height * factor);
  const float constants[]{(width - vw) / (2 * width), (top + (height - top - vh) / 2) / height,
      vw / width, vh / height, float(width), float(height), bottom_up ? 1.f : 0.f, ui_white_nits / 80.f};
  context_->UpdateSubresource(constants_.Get(), 0, nullptr, constants, 0, 0);
  context_->UpdateSubresource(ui_.Get(), 0, nullptr, rgba, stride, 0);
  context_->IASetInputLayout(nullptr); context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(vertex_.Get(), nullptr, 0); context_->PSSetShader(pixel_.Get(), nullptr, 0);
  context_->GSSetShader(nullptr, nullptr, 0); context_->RSSetState(rasterizer_.Get());
  const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1}; context_->RSSetViewports(1, &viewport);
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffff); context_->OMSetDepthStencilState(nullptr, 0);
  auto* target = target_.Get(); context_->OMSetRenderTargets(1, &target, nullptr);
  auto* buffer = constants_.Get(); context_->PSSetConstantBuffers(0, 1, &buffer);
  auto* sampler = sampler_.Get(); context_->PSSetSamplers(0, 1, &sampler);
  ID3D11ShaderResourceView* views[]{video_view.Get(), ui_view_.Get()};
  context_->PSSetShaderResources(0, 2, views); context_->Draw(3, 0);
  views[0] = views[1] = nullptr; context_->PSSetShaderResources(0, 2, views);
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  return output_.Get();
}
}  // namespace crossdesk
