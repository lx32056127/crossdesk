#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include "minirtc.h"

namespace crossdesk {
// Converts defined PQ P010 frames into linear Rec.709 scRGB FP16 for an HDR
// swap chain. A value of 1.0 is 80 nits; values above one remain above one.
class D3D11HdrVideo {
 public:
  explicit D3D11HdrVideo(ID3D11Device* device) : device_(device) {}
  // Borrowed until the next Convert or destruction; runs on the render thread.
  ID3D11Texture2D* Convert(const MiniRtcNativeVideoFrame& frame);
 private:
  bool Initialize(UINT width, UINT height);
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> y_, uv_, output_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> y_view_, uv_view_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
  UINT width_ = 0, height_ = 0;
};
}  // namespace crossdesk
