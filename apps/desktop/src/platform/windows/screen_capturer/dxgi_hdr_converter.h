#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <vector>
#include "cpu_p010_frame.h"
#include "capture_dib.h"

namespace crossdesk {
// Capture-thread conversion of linear scRGB desktop textures to HDR P010.
// Owns its render state on the capture device's immediate context. The caller
// owns one reference to the returned frame, which survives later conversions.
class DxgiHdrConverter {
 public:
  explicit DxgiHdrConverter(ID3D11Device* device) : device_(device) {}
  minirtc::CpuP010Frame* Convert(ID3D11Texture2D* source, unsigned rotation = 0,
      const CURSORINFO* cursor = nullptr, int desktop_left = 0, int desktop_top = 0);
  // rotation is clockwise quarter turns. Cursor coordinates are logical desktop pixels.
 private:
  bool Initialize(const D3D11_TEXTURE2D_DESC& source, unsigned rotation);
  bool UpdateCursor(const CURSORINFO* cursor, int left, int top);
  struct Parameters {
    uint32_t source_width = 0, source_height = 0, rotation = 0, cursor_enabled = 0;
    int32_t cursor_x = 0, cursor_y = 0;
    uint32_t cursor_width = 0, cursor_height = 0;
  } parameters_;
  std::unique_ptr<CaptureDib> cursor_dib_;
  std::vector<uint8_t> cursor_pixels_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> cursor_texture_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursor_view_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  struct Plane {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> output, staging;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
  };
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source_view_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> luma_, chroma_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
  Plane y_, uv_;
  UINT width_ = 0, height_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
};
}  // namespace crossdesk
