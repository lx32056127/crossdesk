#include "hdr_color.h"
#include "cpu_p010_frame.h"
#include "raw_frame.h"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
bool Near(double a, double b, double tolerance) { return std::abs(a - b) < tolerance; }
}
int main() {
  try {
    using namespace minirtc::hdr;
    Check(Near(NitsToPq(100), 0.50807842, 0.000001) &&
          Near(NitsToPq(1000), 0.75182710, 0.000001) &&
          Near(PqToNits(1), 10000, 0.001), "ST2084 reference luminance mismatch");
    for (double nits : {0.0, 0.001, 0.1, 1.0, 80.0, 203.0, 1000.0, 10000.0})
      Check(Near(PqToNits(NitsToPq(nits)), nits, 0.0001), "PQ absolute luminance lost");
    const auto red = Rec709To2020({1, 0, 0});
    Check(Near(red.r, 0.627404, 0.000001) && Near(red.g, 0.0690973, 0.000001), "Rec709 primary conversion");
    const auto restored = Rec2020To709(red);
    Check(Near(restored.r, 1, 0.000001) && Near(restored.g, 0, 0.000001), "gamut conversion changed primary");
    double previous = -1;
    for (int nits = 0; nits <= 10000; ++nits) {
      const double mapped = ToneMapNits(nits);
      Check(std::isfinite(mapped) && mapped >= previous - 0.000001 && mapped <= 100.00001,
            "SDR shoulder reversed or clipped to an invalid range");
      previous = mapped;
    }
    constexpr uint32_t width = 16, height = 4, stride = 40;
    std::vector<float> sc(width * height * 4, 1);
    for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
      const float nits = float(x / 2) * 200;
      auto* p = &sc[(y * width + x) * 4];
      p[0] = p[1] = p[2] = nits / 80;
    }
    std::vector<uint16_t> planes(stride / 2 * height * 3 / 2, 0xdead);
    auto* uv = planes.data() + stride / 2 * height;
    Check(ScRgbToP010(sc.data(), width * 4, planes.data(), uv, stride, width, height), "scRGB capture conversion");
    for (uint32_t y = 0; y < height; ++y) {
      Check(planes[y * stride / 2] == (64 << 6), "P010 black must use studio range");
      Check(planes[y * stride / 2 + width] == 0xdead, "conversion overwrote padded row");
    }
    for (uint32_t x = 0; x < width; ++x) {
      Check(uv[x] == (512 << 6), "neutral HDR ramp gained chroma");
      Check((planes[x] & 63) == 0, "P010 significant bits not left aligned");
    }
    std::vector<uint8_t> sdr(width * height * 4);
    Check(P010ToSdrBgra(planes.data(), uv, stride, sdr.data(), width * 4, width, height), "SDR fallback conversion");
    for (uint32_t x = 0; x < width; ++x) {
      Check(sdr[x * 4] == sdr[x * 4 + 1] && sdr[x * 4] == sdr[x * 4 + 2] && sdr[x * 4 + 3] == 255,
            "neutral HDR gained tint or transparency");
      if (x) Check(sdr[x * 4] >= sdr[(x - 1) * 4], "HDR ramp reversed after tone mapping");
    }
    Check(!ScRgbToP010(sc.data(), 1, planes.data(), uv, stride, width, height) &&
          !P010ToSdrBgra(planes.data(), uv, 1, sdr.data(), width * 4, width, height) &&
          !ValidImage(UINT32_MAX, UINT32_MAX), "unsafe HDR bounds accepted");
    Check(NitsToPq(std::numeric_limits<double>::quiet_NaN()) == 0 &&
          PqToNits(std::numeric_limits<double>::infinity()) == 0, "nonfinite HDR samples escaped validation");
    auto* owner = minirtc::CpuP010Frame::Create(16, 8);
    Check(owner, "HDR frame allocation");
    // This code value cannot survive an eight-bit intermediate unchanged.
    std::fill_n(owner->Pixels(), 16 * 8, uint16_t(501 << 6));
    std::fill_n(owner->Pixels() + 16 * 8, 16 * 4, uint16_t(512 << 6));
    minirtc::RawFrame original(*owner->Descriptor()); owner->Release();
    original.SetCapturedTimestamp(123456);
    minirtc::RawFrame scaled(original);
    Check(scaled.TryScaleNativeFrame(10, 6) && scaled.NativeFrame()->type == MiniRtcNativeVideoFrameCpuP010 &&
          scaled.NativeFrame()->payload.cpu_p010.pixels[0] == (501 << 6) &&
          scaled.CapturedTimestamp() == 123456 && original.Width() == 16,
          "arbitrary HDR scaling lost ten-bit samples, ownership or time");
    auto invalid = *original.NativeFrame(); invalid.payload.cpu_p010.stride = 33;
    Check(!minirtc::GetNativeVideoFrame(&invalid), "unaligned P010 pitch accepted");
    Check(scaled.MaterializeNativeFrame() && scaled.Size() == 90 && !scaled.NativeFrame(),
          "HDR compatibility snapshot failed");
    std::vector<uint8_t> desktop(8 * 4 * 4, 255);
    auto* white = minirtc::CpuP010Frame::FromSdrBgra(desktop.data(), 8 * 4, 8, 4);
    Check(white && std::abs(PqToNits((double(white->Pixels()[0] >> 6) - 64) / 876) - 203) < 2,
          "SDR white was reinterpreted as HDR highlight");
    Check(white->Pixels()[8 * 4] == (512 << 6), "SDR neutral converted with tint");
    white->Release();
    std::vector<uint8_t> lock_screen(8 * 4 * 3 / 2, 128);
    std::fill_n(lock_screen.data(), 8 * 4, 16);
    auto* lock = minirtc::CpuP010Frame::FromSdrNv12(lock_screen.data(), lock_screen.size(), 8, 4);
    Check(lock && lock->Pixels()[0] == (64 << 6), "secure desktop NV12 black mapped incorrectly");
    lock->Release();
    Check(!minirtc::CpuP010Frame::FromSdrNv12(lock_screen.data(), 1, 8, 4) &&
          !minirtc::CpuP010Frame::FromSdrBgra(desktop.data(), 1, 8, 4), "short SDR input accepted");
    // Compare against the independent floating-point scRGB path, including
    // padded source rows and chroma averaging over unequal colors.
    constexpr unsigned sw = 6, sh = 4, pitch = 32;
    std::vector<uint8_t> mixed(pitch * sh, 0xcd);
    std::vector<float> linear(sw * sh * 4);
    for (unsigned y = 0; y < sh; ++y) for (unsigned x = 0; x < sw; ++x) {
      auto* p = mixed.data() + y * pitch + x * 4;
      p[0] = uint8_t(x * 39); p[1] = uint8_t(y * 61); p[2] = uint8_t((x + y) * 27); p[3] = 255;
      for (unsigned c = 0; c < 3; ++c) linear[(y * sw + x) * 4 + c] = float(SrgbLinear(p[2 - c] / 255.0) * 203 / 80);
    }
    std::vector<uint16_t> expected(sw * sh * 3 / 2);
    Check(ScRgbToP010(linear.data(), sw * 4, expected.data(), expected.data() + sw * sh, sw * 2, sw, sh),
          "SDR PQ float reference failed");
    auto* converted = minirtc::CpuP010Frame::FromSdrBgra(mixed.data(), pitch, sw, sh);
    Check(converted, "SDR colored fallback failed");
    for (size_t i = 0; i < expected.size(); ++i)
      Check(std::abs(int(expected[i] >> 6) - int(converted->Pixels()[i] >> 6)) <= 1,
            "SDR fallback differs from scRGB color reference");
    converted->Release();
    std::cout << "HDR PQ references, gamut, P010 range/stride and monotonic SDR fallback passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
