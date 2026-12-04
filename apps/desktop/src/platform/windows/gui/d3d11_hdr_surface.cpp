#include "d3d11_hdr_surface.h"
#include "d3d11_hdr_video.h"
#include "d3d11_hdr_compositor.h"
#include "rd_log.h"
#include <dcomp.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <vector>

namespace crossdesk {
using Microsoft::WRL::ComPtr;
namespace {
ComPtr<IDXGIAdapter1> FindOutput(HMONITOR monitor, DXGI_OUTPUT_DESC1* description = nullptr) {
  ComPtr<IDXGIFactory1> factory;
  if (!monitor || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
  for (UINT a = 0;; ++a) {
    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(a, &adapter) != S_OK) break;
    for (UINT o = 0;; ++o) {
      ComPtr<IDXGIOutput> output;
      if (adapter->EnumOutputs(o, &output) != S_OK) break;
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor) continue;
      if (description) {
        ComPtr<IDXGIOutput6> extended;
        if (FAILED(output.As(&extended)) || FAILED(extended->GetDesc1(description))) return {};
      }
      return adapter;
    }
  }
  return {};
}
float SdrWhite(HMONITOR monitor) {
  MONITORINFOEXW info{}; info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return 80;
  // Topology can change between sizing and reading. Retry only that race.
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS ||
        paths > 1024 || modes > 4096) return 80;
    std::vector<DISPLAYCONFIG_PATH_INFO> active(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> details(modes);
    const auto status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, active.data(), &modes, details.data(), nullptr);
    if (status == ERROR_INSUFFICIENT_BUFFER) continue;
    if (status != ERROR_SUCCESS) return 80;
    for (UINT32 i = 0; i < paths; ++i) {
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), active[i].sourceInfo.adapterId, active[i].sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || _wcsicmp(source.viewGdiDeviceName, info.szDevice)) continue;
      DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
      white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white), active[i].targetInfo.adapterId, active[i].targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS)
        return std::clamp(80.f * white.SDRWhiteLevel / 1000.f, 80.f, 1000.f);
    }
    break;
  }
  return 80;
}
}
struct D3D11HdrSurface::Impl {
  HWND window = nullptr;
  HMONITOR monitor = nullptr;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGISwapChain3> swap;
  ComPtr<IDCompositionDevice> composition;
  ComPtr<IDCompositionTarget> target;
  ComPtr<IDCompositionVisual> visual;
  ComPtr<IDCompositionRectangleClip> clip;
  std::unique_ptr<D3D11HdrVideo> video;
  std::unique_ptr<D3D11HdrCompositor> compositor;
  UINT width = 1, height = 1;
  bool visible = false;
  float white = 80;
  ULONGLONG next_white_check = 0;
  bool Create(HWND owner, HMONITOR output) {
    auto adapter = FindOutput(output);
    if (!adapter) return false;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device.As(&dxgi)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIDevice1> latency;
    if (SUCCEEDED(dxgi.As(&latency))) latency->SetMaximumFrameLatency(1);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 1; desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1; desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2; desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.Scaling = DXGI_SCALING_STRETCH; desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    ComPtr<IDXGISwapChain1> base;
    UINT supported = 0;
    constexpr auto color = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    if (FAILED(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &base)) ||
        FAILED(base.As(&swap)) || FAILED(swap->CheckColorSpaceSupport(color, &supported)) ||
        !(supported & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) || FAILED(swap->SetColorSpace1(color))) return false;
    if (FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))) ||
        FAILED(composition->CreateTargetForHwnd(owner, TRUE, &target)) ||
        FAILED(composition->CreateVisual(&visual)) || FAILED(composition->CreateRectangleClip(&clip)) ||
        FAILED(visual->SetContent(swap.Get())) || FAILED(visual->SetClip(clip.Get()))) return false;
    video = std::make_unique<D3D11HdrVideo>(device.Get());
    compositor = std::make_unique<D3D11HdrCompositor>(device.Get());
    window = owner; monitor = output; white = SdrWhite(output); next_white_check = GetTickCount64() + 1000;
    return true;
  }
};
D3D11HdrSurface::D3D11HdrSurface() = default;
D3D11HdrSurface::~D3D11HdrSurface() { Reset(); }
bool D3D11HdrSurface::OutputIsHdr(HWND window) {
  DXGI_OUTPUT_DESC1 desc{};
  return window && IsWindow(window) && FindOutput(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &desc) &&
      desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}
bool D3D11HdrSurface::Prepare(HWND window) {
  if (!window || !IsWindow(window)) { Reset(); return false; }
  const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  if (impl_ && impl_->window == window && impl_->monitor == monitor) return true;
  Reset();
  auto result = std::make_unique<Impl>();
  if (!result->Create(window, monitor)) return false;
  impl_ = std::move(result);
  return true;
}
D3D11HdrSurface::Result D3D11HdrSurface::Present(const MiniRtcNativeVideoFrame& frame,
    const uint8_t* ui_rgba, uint32_t stride, uint32_t width, uint32_t height,
    uint32_t top, uint32_t corner_radius, bool bottom_up) {
  if (!impl_ || !IsWindow(impl_->window) || !width || !height || width > 16384 || height > 16384)
    return Result::failed;
  auto& state = *impl_;
  if (GetTickCount64() >= state.next_white_check) {
    state.white = SdrWhite(state.monitor); state.next_white_check = GetTickCount64() + 1000;
  }
  auto* scene = state.video->Convert(frame);
  auto* composed = scene ? state.compositor->Compose(scene, ui_rgba, stride, width, height, top, bottom_up, state.white) : nullptr;
  if (!composed) return Result::failed;
  if (width != state.width || height != state.height) {
    if (FAILED(state.swap->ResizeBuffers(2, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 0))) return Result::failed;
    state.width = width; state.height = height;
    if (FAILED(state.swap->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709))) return Result::failed;
  }
  ComPtr<ID3D11Texture2D> back;
  if (FAILED(state.swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return Result::failed;
  state.context->CopyResource(back.Get(), composed);
  const auto presented = state.swap->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
  if (presented == DXGI_ERROR_WAS_STILL_DRAWING || presented == DXGI_STATUS_OCCLUDED) return Result::busy;
  if (FAILED(presented)) return Result::failed;
  const float radius = float(std::min(corner_radius, std::min(width, height) / 2));
  if (FAILED(state.clip->SetLeft(0.f)) || FAILED(state.clip->SetTop(0.f)) ||
      FAILED(state.clip->SetRight(float(width))) || FAILED(state.clip->SetBottom(float(height))) ||
      FAILED(state.clip->SetTopLeftRadiusX(radius)) || FAILED(state.clip->SetTopLeftRadiusY(radius)) ||
      FAILED(state.clip->SetTopRightRadiusX(radius)) || FAILED(state.clip->SetTopRightRadiusY(radius)) ||
      FAILED(state.clip->SetBottomLeftRadiusX(radius)) || FAILED(state.clip->SetBottomLeftRadiusY(radius)) ||
      FAILED(state.clip->SetBottomRightRadiusX(radius)) || FAILED(state.clip->SetBottomRightRadiusY(radius)) ||
      (!state.visible && FAILED(state.target->SetRoot(state.visual.Get()))) || FAILED(state.composition->Commit()))
    return Result::failed;
  state.visible = true;
  return Result::submitted; // Submitted to DWM, not a measured scan-out timestamp.
}
void D3D11HdrSurface::Hide() {
  if (!impl_ || !impl_->visible) return;
  impl_->target->SetRoot(nullptr); impl_->composition->Commit(); impl_->visible = false;
}
void D3D11HdrSurface::Reset() { Hide(); impl_.reset(); }
bool D3D11HdrSurface::IsVisible() const { return impl_ && impl_->visible; }
}  // namespace crossdesk
