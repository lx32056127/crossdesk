// Hidden, owned test window; no desktop capture or display setting changes.
#include "d3d11_hdr_surface.h"
#include "cpu_p010_frame.h"
#include <iostream>
#include <stdexcept>

namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Window {
  HWND handle = CreateWindowExW(0, L"STATIC", L"CrossDesk HDR surface test", WS_OVERLAPPEDWINDOW,
      0, 0, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  ~Window() { if (handle) DestroyWindow(handle); }
};
}
int main() {
  try {
    Window window;
    Check(window.handle && !IsWindowVisible(window.handle), "hidden window allocation");
    const auto style = GetWindowLongPtrW(window.handle, GWL_STYLE);
    crossdesk::D3D11HdrSurface surface;
    Check(!surface.Prepare(nullptr) && !crossdesk::D3D11HdrSurface::OutputIsHdr(nullptr), "invalid HWND accepted");
    std::cout << "Current output HDR enabled: " << crossdesk::D3D11HdrSurface::OutputIsHdr(window.handle) << '\n';
    Check(surface.Prepare(window.handle), "FP16 composition swap chain preparation");
    auto* owner = minirtc::CpuP010Frame::Create(320, 180);
    Check(owner, "P010 source");
    const auto release = [](minirtc::CpuP010Frame* p) { if (p) p->Release(); };
    std::unique_ptr<minirtc::CpuP010Frame, decltype(release)> frame(owner, release);
    std::fill_n(frame->Pixels(), 320 * 180, uint16_t(501 << 6));
    std::fill_n(frame->Pixels() + 320 * 180, 320 * 90, uint16_t(512 << 6));
    for (unsigned w : {320U, 640U, 320U}) {
      const unsigned h = w * 9 / 16 + 32;
      std::vector<uint8_t> ui(w * h * 4, 0);
      std::fill_n(ui.data(), w * 32 * 4, uint8_t(255));
      const auto result = surface.Present(*frame->Descriptor(), ui.data(), w * 4, w, h, 32, 12, false);
      Check(result != crossdesk::D3D11HdrSurface::Result::failed, "FP16 swap chain present/resize");
      surface.Hide();
      Check(!surface.IsVisible() && surface.Prepare(window.handle), "HDR surface hide/reuse");
    }
    surface.Reset();
    Check(!surface.IsVisible() && !IsWindowVisible(window.handle) && !GetWindow(window.handle, GW_CHILD) &&
          GetWindowLongPtrW(window.handle, GWL_STYLE) == style, "HDR composition altered parent input or visibility");
    std::cout << "Hidden HWND FP16 DirectComposition, resize, hide/reuse and parent isolation passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
