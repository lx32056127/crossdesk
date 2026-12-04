#pragma once

#include <atomic>
#include <memory>
#include <vector>
#include <libyuv.h>
#include "native_video_frame.h"

namespace minirtc {
// Owned SDR full-chroma pixels. Conversion to NV12 is only a compatibility
// path; scaling, full-chroma encoding and display retain all color samples.
class CpuBgraFrame final {
 public:
  static CpuBgraFrame* Create(uint32_t width, uint32_t height) {
    size_t bytes = 0;
    if (!GetNv12FrameSize(width, height, &bytes) || width > 16384 || height > 16384 ||
        uint64_t(width) * height > 64U * 1024U * 1024U) return nullptr;
    try { return new CpuBgraFrame(width, height); } catch (const std::bad_alloc&) { return nullptr; }
  }
  static CpuBgraFrame* Copy(const MiniRtcNativeVideoFrame& frame) {
    if (!GetNativeVideoFrame(&frame)) return nullptr;
    auto* result = Create(frame.width, frame.height);
    if (!result) return nullptr;
    int copied = -1;
    if (frame.type == MiniRtcNativeVideoFrameCpuBgra)
      copied = libyuv::ARGBCopy(frame.payload.cpu_bgra.pixels, frame.payload.cpu_bgra.stride,
          result->Pixels(), frame.width * 4, frame.width, frame.height);
    else if (frame.type == MiniRtcNativeVideoFrameD3D11Bgra && frame.payload.d3d11_nv12.copy_to_bgra)
      copied = frame.payload.d3d11_nv12.copy_to_bgra(frame.owner, result->Pixels(), result->pixels_.size());
    if (copied != 0) { result->Release(); return nullptr; }
    return result;
  }
  static CpuBgraFrame* FromNv12(const uint8_t* pixels, size_t size, uint32_t width, uint32_t height) {
    size_t needed = 0;
    if (!pixels || !GetNv12FrameSize(width, height, &needed) || size < needed) return nullptr;
    auto* result = Create(width, height);
    if (!result) return nullptr;
    if (libyuv::NV12ToARGB(pixels, width, pixels + size_t(width) * height, width,
        result->Pixels(), width * 4, width, height) != 0) { result->Release(); return nullptr; }
    return result;
  }
  const MiniRtcNativeVideoFrame* Descriptor() const { return &frame_; }
  uint8_t* Pixels() { return pixels_.data(); } // Only before publishing the descriptor.
  void Release() { if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }
  static const MiniRtcNativeVideoFrame* Scale(void* owner, uint32_t width, uint32_t height) {
    const auto& source = *static_cast<CpuBgraFrame*>(owner);
    if (width > source.frame_.width || height > source.frame_.height) return nullptr;
    auto* scaled = Create(width, height);
    if (!scaled) return nullptr;
    if (libyuv::ARGBScale(source.pixels_.data(), source.frame_.width * 4,
        source.frame_.width, source.frame_.height, scaled->Pixels(), width * 4,
        width, height, libyuv::kFilterBox) != 0) { scaled->Release(); return nullptr; }
    return scaled->Descriptor();
  }
 private:
  CpuBgraFrame(uint32_t width, uint32_t height) : pixels_(size_t(width) * height * 4) {
    frame_.struct_size = sizeof(frame_);
    frame_.type = MiniRtcNativeVideoFrameCpuBgra;
    frame_.width = width; frame_.height = height;
    frame_.payload.cpu_bgra = {pixels_.data(), width * 4, &Scale};
    frame_.owner = this;
    frame_.retain = [](void* p) { static_cast<CpuBgraFrame*>(p)->refs_.fetch_add(1, std::memory_order_relaxed); };
    frame_.release = [](void* p) { static_cast<CpuBgraFrame*>(p)->Release(); };
    frame_.copy_to_nv12 = [](void* p, uint8_t* destination, size_t size) {
      const auto& source = *static_cast<CpuBgraFrame*>(p);
      const auto w = source.frame_.width, h = source.frame_.height;
      const size_t pixels = size_t(w) * h;
      if (!destination || size < pixels + pixels / 2) return -1;
      return libyuv::ARGBToNV12(source.pixels_.data(), w * 4, destination, w,
          destination + pixels, w, w, h);
    };
  }
  std::atomic<uint32_t> refs_{1};
  std::vector<uint8_t> pixels_;
  MiniRtcNativeVideoFrame frame_{};
};
}  // namespace minirtc
