#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include "minirtc.h"

namespace crossdesk {
// A DirectComposition layer on the existing Slint HWND. It adds no child
// window, so keyboard, pointer input and GL pixel ownership stay with Slint.
class D3D11HdrSurface {
 public:
  enum class Result { submitted, busy, failed };
  D3D11HdrSurface();
  ~D3D11HdrSurface();
  D3D11HdrSurface(const D3D11HdrSurface&) = delete;
  D3D11HdrSurface& operator=(const D3D11HdrSurface&) = delete;
  static bool OutputIsHdr(HWND window);
  // Uses the display's configured SDR white level for the Slint UI.
  // No OS display settings are changed. The caller gates HDR on OutputIsHdr.
  bool Prepare(HWND window);
  Result Present(const MiniRtcNativeVideoFrame& frame, const uint8_t* ui_rgba,
      uint32_t stride, uint32_t width, uint32_t height, uint32_t top,
      uint32_t corner_radius, bool bottom_up = true);
  void Hide();
  void Reset();
  bool IsVisible() const;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace crossdesk
