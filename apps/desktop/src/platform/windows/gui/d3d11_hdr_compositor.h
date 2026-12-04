#pragma once
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>

namespace crossdesk {
// Composites Slint's premultiplied sRGB UI over linear HDR video without
// clamping video highlights. The UI buffer may use OpenGL's bottom-up rows.
class D3D11HdrCompositor {
 public:
  explicit D3D11HdrCompositor(ID3D11Device* device) : device_(device) {}
  ID3D11Texture2D* Compose(ID3D11Texture2D* video, const uint8_t* rgba,
      UINT stride, UINT width, UINT height, UINT top, bool bottom_up,
      float ui_white_nits = 80);
 private:
  bool Initialize(UINT width, UINT height);
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> ui_, output_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ui_view_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  UINT width_ = 0, height_ = 0;
};
}  // namespace crossdesk
