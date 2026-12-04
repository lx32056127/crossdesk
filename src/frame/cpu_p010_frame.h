#pragma once

#include <atomic>
#include <memory>
#include <vector>
#include <libyuv.h>
#include "native_video_frame.h"
#include "cpu_bgra_frame.h"
#include "../common/hdr_color.h"

namespace minirtc {
// Owned HDR pixels. Only compatibility snapshots tone map and reduce bit depth.
class CpuP010Frame final {
 public:
  static CpuP010Frame* Create(uint32_t width, uint32_t height) {
    if (!hdr::ValidImage(width, height)) return nullptr;
    try { return new CpuP010Frame(width, height); } catch (const std::bad_alloc&) { return nullptr; }
  }
  static CpuP010Frame* Copy(const MiniRtcNativeVideoFrame& frame) {
    if (!GetNativeVideoFrame(&frame) || frame.type != MiniRtcNativeVideoFrameCpuP010) return nullptr;
    auto* result = Create(frame.width, frame.height);
    if (!result) return nullptr;
    const auto& source = frame.payload.cpu_p010;
    for (uint32_t y = 0; y < frame.height * 3 / 2; ++y)
      std::copy_n(source.pixels + size_t(y) * source.stride / 2, frame.width,
                  result->pixels_.data() + size_t(y) * frame.width);
    return result;
  }
  static CpuP010Frame* FromSdrBgra(const uint8_t* pixels, uint32_t stride,
                                    uint32_t width, uint32_t height, double white_nits = 203) {
    auto* result = Create(width, height);
    if (!result) return nullptr;
    if (!hdr::SdrBgraToP010(pixels, stride, result->Pixels(),
            result->Pixels() + size_t(width) * height, width * 2, width, height, white_nits)) {
      result->Release(); return nullptr;
    }
    return result;
  }
  static CpuP010Frame* FromSdrNv12(const uint8_t* pixels, size_t size,
                                    uint32_t width, uint32_t height) {
    auto* bgra = CpuBgraFrame::FromNv12(pixels, size, width, height);
    if (!bgra) return nullptr;
    auto* result = FromSdrBgra(bgra->Pixels(), width * 4, width, height);
    bgra->Release(); return result;
  }
  const MiniRtcNativeVideoFrame* Descriptor() const { return &frame_; }
  uint16_t* Pixels() { return pixels_.data(); } // Before publishing only.
  void Release() { if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }
  static const MiniRtcNativeVideoFrame* Scale(void* owner, uint32_t width, uint32_t height) {
    const auto& source = *static_cast<CpuP010Frame*>(owner);
    const uint32_t sw = source.frame_.width, sh = source.frame_.height;
    if (width > sw || height > sh) return nullptr;
    const auto release = [](CpuP010Frame* p) { if (p) p->Release(); };
    std::unique_ptr<CpuP010Frame, decltype(release)> result(Create(width, height), release);
    if (!result) return nullptr;
    try {
      if (libyuv::ScalePlane_16(source.pixels_.data(), sw, sw, sh,
              result->Pixels(), width, width, height, libyuv::kFilterBox) != 0) return nullptr;
      // UVScale_16 does not implement all ratios; scale full 16-bit planes to
      // cover arbitrary viewport changes without reducing them to eight bits.
      std::vector<uint16_t> plane(size_t(sw) * sh / 4), scaled(size_t(width) * height / 4);
      const auto* uv = source.pixels_.data() + size_t(sw) * sh;
      auto* output_uv = result->Pixels() + size_t(width) * height;
      for (uint32_t channel = 0; channel < 2; ++channel) {
        for (size_t i = 0; i < plane.size(); ++i) plane[i] = uv[2 * i + channel];
        if (libyuv::ScalePlane_16(plane.data(), sw / 2, sw / 2, sh / 2,
                scaled.data(), width / 2, width / 2, height / 2, libyuv::kFilterBox) != 0) return nullptr;
        for (size_t i = 0; i < scaled.size(); ++i) output_uv[2 * i + channel] = scaled[i];
      }
      for (auto& sample : result->pixels_)
        sample = uint16_t(std::min((uint32_t(sample) + 32U) >> 6, 1023U) << 6);
    } catch (const std::bad_alloc&) { return nullptr; }
    return result.release()->Descriptor();
  }
 private:
  CpuP010Frame(uint32_t width, uint32_t height) : pixels_(size_t(width) * height * 3 / 2) {
    frame_.struct_size = sizeof(frame_); frame_.type = MiniRtcNativeVideoFrameCpuP010;
    frame_.width = width; frame_.height = height;
    frame_.payload.cpu_p010 = {pixels_.data(), width * 2, &Scale};
    frame_.owner = this;
    frame_.retain = [](void* p) { static_cast<CpuP010Frame*>(p)->refs_.fetch_add(1, std::memory_order_relaxed); };
    frame_.release = [](void* p) { static_cast<CpuP010Frame*>(p)->Release(); };
    frame_.copy_to_nv12 = [](void* p, uint8_t* destination, size_t size) {
      const auto& source = *static_cast<CpuP010Frame*>(p);
      const auto w = source.frame_.width, h = source.frame_.height;
      const size_t pixels = size_t(w) * h;
      if (!destination || size < pixels + pixels / 2) return -1;
      try {
        std::vector<uint8_t> bgra(pixels * 4);
        if (!hdr::P010ToSdrBgra(source.pixels_.data(), source.pixels_.data() + pixels,
                w * 2, bgra.data(), w * 4, w, h)) return -1;
        return libyuv::ARGBToNV12(bgra.data(), w * 4, destination, w, destination + pixels, w, w, h);
      } catch (const std::bad_alloc&) { return -1; }
    };
  }
  std::atomic<uint32_t> refs_{1};
  std::vector<uint16_t> pixels_;
  MiniRtcNativeVideoFrame frame_{};
};
}  // namespace minirtc
