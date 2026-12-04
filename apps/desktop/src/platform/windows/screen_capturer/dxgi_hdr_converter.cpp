#include "dxgi_hdr_converter.h"

#include <d3d10.h>
#include <d3dcompiler.h>
#include <cstring>
#include "rd_log.h"

namespace crossdesk {
using Microsoft::WRL::ComPtr;
namespace {
constexpr char shader[] = R"hlsl(
Texture2D<float4> desktop : register(t0);
Texture2D<float4> cursorMask : register(t1);
cbuffer Geometry : register(b0) {
  uint sourceWidth, sourceHeight, rotation, cursorEnabled;
  int cursorX, cursorY;
  uint cursorWidth, cursorHeight;
};
float3 Linear(float3 value) {
  return float3(value.r <= 0.04045 ? value.r / 12.92 : pow((value.r + 0.055) / 1.055, 2.4),
                value.g <= 0.04045 ? value.g / 12.92 : pow((value.g + 0.055) / 1.055, 2.4),
                value.b <= 0.04045 ? value.b / 12.92 : pow((value.b + 0.055) / 1.055, 2.4));
}
float3 DesktopPixel(int2 logical) {
  int2 p = logical;
  if (rotation == 1) p = int2(logical.y, int(sourceHeight) - 1 - logical.x);
  if (rotation == 2) p = int2(int(sourceWidth) - 1 - logical.x, int(sourceHeight) - 1 - logical.y);
  if (rotation == 3) p = int2(int(sourceWidth) - 1 - logical.y, logical.x);
  float3 rgb = desktop.Load(int3(p, 0)).rgb;
  int2 c = logical - int2(cursorX, cursorY);
  if (cursorEnabled && all(c >= 0) && c.x < int(cursorWidth) && c.y < int(cursorHeight)) {
    // DrawIconEx on black/white preserves color alpha and monochrome AND/XOR.
    float3 black = cursorMask.Load(int3(c, 0)).rgb;
    float3 white = cursorMask.Load(int3(c + int2(0, cursorHeight), 0)).rgb;
    float3 delta = white - black;
    float3 alpha = saturate(1.0 - delta);
    float3 color = Linear(saturate(black / max(alpha, 0.0001)));
    float3 mixed = color * (203.0 / 80.0) * alpha + rgb * (1.0 - alpha);
    float3 inverted = max((203.0 / 80.0) - rgb, 0.0);
    rgb = float3(delta.r < 0 ? inverted.r : mixed.r,
                 delta.g < 0 ? inverted.g : mixed.g,
                 delta.b < 0 ? inverted.b : mixed.b);
  }
  return rgb;
}
float4 Vertex(uint id : SV_VertexID) : SV_Position {
  return float4(id == 2 ? 3.0 : -1.0, id == 1 ? 3.0 : -1.0, 0, 1);
}
float3 PQ(float3 nits) {
  float3 p = pow(clamp(nits, 0.0, 10000.0) / 10000.0, 2610.0 / 16384.0);
  return pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) /
             (1.0 + (2392.0 / 128.0) * p), 2523.0 / 32.0);
}
float3 YUV(int2 position) {
  float3 rgb = DesktopPixel(position);
  rgb = float3(isfinite(rgb.r) ? rgb.r : 0, isfinite(rgb.g) ? rgb.g : 0, isfinite(rgb.b) ? rgb.b : 0);
  rgb = clamp(rgb, -125.0, 125.0) * 80.0;
  float3 wide = float3(dot(rgb, float3(0.627403896, 0.329283038, 0.043313066)),
                       dot(rgb, float3(0.069097289, 0.919540395, 0.011362316)),
                       dot(rgb, float3(0.016391439, 0.088013308, 0.895595253)));
  float3 pq = PQ(wide);
  float y = dot(pq, float3(0.2627, 0.6780, 0.0593));
  return float3(y, (pq.b - y) / 1.8814, (pq.r - y) / 1.4746);
}
float Luma(float4 position : SV_Position) : SV_Target {
  float code = clamp(round(64.0 + 876.0 * YUV(int2(position.xy)).x), 0.0, 1023.0);
  return code * (64.0 / 65535.0);
}
float2 Chroma(float4 position : SV_Position) : SV_Target {
  int2 p = int2(position.xy) * 2;
  float2 sum = YUV(p).yz + YUV(p + int2(1, 0)).yz + YUV(p + int2(0, 1)).yz + YUV(p + int2(1, 1)).yz;
  float2 code = clamp(round(512.0 + 224.0 * sum), 0.0, 1023.0);
  return code * (64.0 / 65535.0);
}
)hlsl";
bool Compile(const char* entry, const char* profile, ComPtr<ID3DBlob>& code) {
  ComPtr<ID3DBlob> error;
  if (SUCCEEDED(D3DCompile(shader, sizeof(shader) - 1, "crossdesk-hdr", nullptr, nullptr,
      entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
      0, &code, &error))) return true;
  LOG_WARN("HDR capture shader failed: {}", error ? static_cast<const char*>(error->GetBufferPointer()) : entry);
  return false;
}
}
bool DxgiHdrConverter::Initialize(const D3D11_TEXTURE2D_DESC& source, unsigned rotation) {
  if (!device_ || device_->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 ||
      !minirtc::hdr::ValidImage(source.Width, source.Height) || source.ArraySize != 1 ||
      source.MipLevels != 1 || source.SampleDesc.Count != 1 ||
      (source.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && source.Format != DXGI_FORMAT_R32G32B32A32_FLOAT))
    return false;
  device_->GetImmediateContext(&context_);
  ComPtr<ID3D10Multithread> multithread;
  if (FAILED(context_.As(&multithread))) return false;
  multithread->SetMultithreadProtected(TRUE);
  ComPtr<ID3DBlob> vs, ys, uvs;
  if (!Compile("Vertex", "vs_5_0", vs) || !Compile("Luma", "ps_5_0", ys) || !Compile("Chroma", "ps_5_0", uvs) ||
      FAILED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex_)) ||
      FAILED(device_->CreatePixelShader(ys->GetBufferPointer(), ys->GetBufferSize(), nullptr, &luma_)) ||
      FAILED(device_->CreatePixelShader(uvs->GetBufferPointer(), uvs->GetBufferSize(), nullptr, &chroma_))) return false;
  D3D11_RASTERIZER_DESC raster{};
  raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
  if (FAILED(device_->CreateRasterizerState(&raster, &rasterizer_))) return false;
  auto desc = source;
  desc.Usage = D3D11_USAGE_DEFAULT; desc.CPUAccessFlags = desc.MiscFlags = 0;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &source_)) ||
      FAILED(device_->CreateShaderResourceView(source_.Get(), nullptr, &source_view_))) return false;
  const auto plane = [&](Plane& output, UINT w, UINT h, DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC pd{};
    pd.Width = w; pd.Height = h; pd.Format = format;
    pd.ArraySize = pd.MipLevels = pd.SampleDesc.Count = 1;
    pd.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&pd, nullptr, &output.output)) ||
        FAILED(device_->CreateRenderTargetView(output.output.Get(), nullptr, &output.target))) return false;
    pd.Usage = D3D11_USAGE_STAGING; pd.BindFlags = 0; pd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device_->CreateTexture2D(&pd, nullptr, &output.staging));
  };
  width_ = rotation & 1 ? source.Height : source.Width;
  height_ = rotation & 1 ? source.Width : source.Height;
  if (!plane(y_, width_, height_, DXGI_FORMAT_R16_UNORM) ||
      !plane(uv_, width_ / 2, height_ / 2, DXGI_FORMAT_R16G16_UNORM)) return false;
  parameters_.source_width = source.Width; parameters_.source_height = source.Height;
  parameters_.rotation = rotation; format_ = source.Format;
  D3D11_BUFFER_DESC cb{}; cb.ByteWidth = sizeof(parameters_); cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&cb, nullptr, &constants_))) return false;
  return true;
}

bool DxgiHdrConverter::UpdateCursor(const CURSORINFO* cursor, int left, int top) {
  parameters_.cursor_enabled = 0;
  if (!cursor) return true;
  struct Icon : ICONINFO {
    Icon() : ICONINFO{} {}
    ~Icon() { if (hbmColor) DeleteObject(hbmColor); if (hbmMask) DeleteObject(hbmMask); }
  } icon;
  BITMAP bitmap{};
  if (!GetIconInfo(cursor->hCursor, &icon) ||
      !GetObject(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(bitmap), &bitmap)) return false;
  const int w = bitmap.bmWidth, h = icon.hbmColor ? bitmap.bmHeight : bitmap.bmHeight / 2;
  if (w <= 0 || h <= 0 || w > 512 || h > 512) return false;
  if (!cursor_dib_) cursor_dib_ = std::make_unique<CaptureDib>();
  if (!cursor_dib_->EnsureSize(w, h)) return false;
  const size_t bytes = size_t(w) * h * 4;
  cursor_pixels_.resize(bytes * 2);
  for (int background = 0; background < 2; ++background) {
    std::memset(cursor_dib_->bits(), background ? 255 : 0, bytes);
    if (!DrawIconEx(cursor_dib_->dc(), 0, 0, cursor->hCursor, w, h, 0, nullptr, DI_NORMAL)) return false;
    GdiFlush();
    std::memcpy(cursor_pixels_.data() + background * bytes, cursor_dib_->bits(), bytes);
  }
  if (!cursor_texture_ || parameters_.cursor_width != uint32_t(w) || parameters_.cursor_height != uint32_t(h)) {
    cursor_view_.Reset(); cursor_texture_.Reset();
    D3D11_TEXTURE2D_DESC desc{}; desc.Width = w; desc.Height = h * 2;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &cursor_texture_)) ||
        FAILED(device_->CreateShaderResourceView(cursor_texture_.Get(), nullptr, &cursor_view_))) return false;
  }
  context_->UpdateSubresource(cursor_texture_.Get(), 0, nullptr, cursor_pixels_.data(), w * 4, 0);
  parameters_.cursor_x = cursor->ptScreenPos.x - left - int(icon.xHotspot);
  parameters_.cursor_y = cursor->ptScreenPos.y - top - int(icon.yHotspot);
  parameters_.cursor_width = w; parameters_.cursor_height = h; parameters_.cursor_enabled = 1;
  return true;
}

minirtc::CpuP010Frame* DxgiHdrConverter::Convert(ID3D11Texture2D* input, unsigned rotation,
    const CURSORINFO* cursor, int desktop_left, int desktop_top) {
  if (!input || rotation > 3) return nullptr;
  D3D11_TEXTURE2D_DESC desc{}; input->GetDesc(&desc);
  ComPtr<ID3D11Device> input_device; input->GetDevice(&input_device);
  if (input_device.Get() != device_.Get()) return nullptr;
  if (parameters_.source_width != desc.Width || parameters_.source_height != desc.Height ||
      parameters_.rotation != rotation || format_ != desc.Format) {
    // Partial initialization must not leave a previously valid geometry cached.
    auto device = device_; *this = DxgiHdrConverter(device.Get());
    if (!Initialize(desc, rotation)) return nullptr;
  }
  const auto release = [](minirtc::CpuP010Frame* p) { if (p) p->Release(); };
  std::unique_ptr<minirtc::CpuP010Frame, decltype(release)> frame(minirtc::CpuP010Frame::Create(width_, height_), release);
  if (!frame) return nullptr;
  if (!UpdateCursor(cursor, desktop_left, desktop_top)) return nullptr;
  context_->UpdateSubresource(constants_.Get(), 0, nullptr, &parameters_, 0, 0);
  auto* cb = constants_.Get(); context_->PSSetConstantBuffers(0, 1, &cb);
  context_->CopyResource(source_.Get(), input);
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(vertex_.Get(), nullptr, 0);
  context_->GSSetShader(nullptr, nullptr, 0);
  context_->RSSetState(rasterizer_.Get());
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  context_->OMSetDepthStencilState(nullptr, 0);
  ID3D11ShaderResourceView* views[]{source_view_.Get(), cursor_view_.Get()};
  context_->PSSetShaderResources(0, 2, views);
  const auto render = [&](Plane& plane, ID3D11PixelShader* ps, UINT w, UINT h) {
    D3D11_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
    context_->RSSetViewports(1, &viewport);
    auto* target = plane.target.Get(); context_->OMSetRenderTargets(1, &target, nullptr);
    context_->PSSetShader(ps, nullptr, 0); context_->Draw(3, 0);
  };
  render(y_, luma_.Get(), width_, height_);
  render(uv_, chroma_.Get(), width_ / 2, height_ / 2);
  views[0] = views[1] = nullptr; context_->PSSetShaderResources(0, 2, views);
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  context_->CopyResource(y_.staging.Get(), y_.output.Get());
  context_->CopyResource(uv_.staging.Get(), uv_.output.Get());
  const auto read = [&](Plane& plane, uint16_t* output, UINT rows) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(plane.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    for (UINT y = 0; y < rows; ++y)
      std::memcpy(output + size_t(y) * width_, static_cast<uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch, width_ * 2);
    context_->Unmap(plane.staging.Get(), 0);
    return true;
  };
  if (!read(y_, frame->Pixels(), height_) || !read(uv_, frame->Pixels() + size_t(width_) * height_, height_ / 2)) return nullptr;
  return frame.release();
}
}  // namespace crossdesk
