#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace minirtc::hdr {

// ST 2084 uses absolute luminance: PQ 1.0 represents 10000 cd/m2.
inline double PqToNits(double pq) {
  constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 32.0;
  constexpr double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 128.0, c3 = 2392.0 / 128.0;
  if (!std::isfinite(pq)) return 0;
  const double p = std::pow(std::clamp(pq, 0.0, 1.0), 1.0 / m2);
  return 10000.0 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}
inline double NitsToPq(double nits) {
  constexpr double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 32.0;
  constexpr double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 128.0, c3 = 2392.0 / 128.0;
  if (!std::isfinite(nits) || nits <= 0) return 0;
  const double p = std::pow(std::min(nits, 10000.0) / 10000.0, m1);
  return std::pow((c1 + c2 * p) / (1.0 + c3 * p), m2);
}

struct Rgb { double r, g, b; };
inline Rgb Rec709To2020(Rgb rgb) {
  return {0.627403896 * rgb.r + 0.329283038 * rgb.g + 0.043313066 * rgb.b,
          0.069097289 * rgb.r + 0.919540395 * rgb.g + 0.011362316 * rgb.b,
          0.016391439 * rgb.r + 0.088013308 * rgb.g + 0.895595253 * rgb.b};
}
inline Rgb Rec2020To709(Rgb rgb) {
  return {1.660491002 * rgb.r - 0.587641139 * rgb.g - 0.072849863 * rgb.b,
         -0.124550475 * rgb.r + 1.132899897 * rgb.g - 0.008349422 * rgb.b,
         -0.018150763 * rgb.r - 0.100578898 * rgb.g + 1.118729661 * rgb.b};
}
inline bool ValidImage(uint32_t width, uint32_t height) {
  return width && height && !((width | height) & 1U) &&
      width <= 16384 && height <= 16384 && uint64_t(width) * height <= 64U * 1024U * 1024U;
}
inline uint16_t QuantizeP010(double value) {
  return uint16_t(std::clamp(std::lround(value), 0L, 1023L) << 6);
}

// Windows scRGB is linear Rec.709, with 1.0 = 80 cd/m2. P010 stores limited
// range BT.2020 non-constant-luminance PQ, ten significant bits in bits 15..6.
// Strides are bytes; source_stride is a number of float elements.
inline bool ScRgbToP010(const float* source, size_t source_stride,
                       uint16_t* y_plane, uint16_t* uv_plane, uint32_t stride,
                       uint32_t width, uint32_t height) {
  if (!source || !y_plane || !uv_plane || !ValidImage(width, height) ||
      source_stride < size_t(width) * 4 || stride < width * 2 || (stride & 1)) return false;
  for (uint32_t y = 0; y < height; y += 2) for (uint32_t x = 0; x < width; x += 2) {
    double cb = 0, cr = 0;
    for (uint32_t dy = 0; dy < 2; ++dy) for (uint32_t dx = 0; dx < 2; ++dx) {
      const auto* p = source + size_t(y + dy) * source_stride + (x + dx) * 4;
      const auto finite = [](double v) { return std::isfinite(v) ? std::clamp(v, -125.0, 125.0) : 0.0; };
      const Rgb linear = Rec709To2020({finite(p[0]) * 80, finite(p[1]) * 80, finite(p[2]) * 80});
      const Rgb pq{NitsToPq(linear.r), NitsToPq(linear.g), NitsToPq(linear.b)};
      const double luma = 0.2627 * pq.r + 0.6780 * pq.g + 0.0593 * pq.b;
      y_plane[size_t(y + dy) * (stride / 2) + x + dx] = QuantizeP010(64 + 876 * luma);
      cb += (pq.b - luma) / 1.8814;
      cr += (pq.r - luma) / 1.4746;
    }
    auto* uv = uv_plane + size_t(y / 2) * (stride / 2) + x;
    uv[0] = QuantizeP010(512 + 224 * cb);
    uv[1] = QuantizeP010(512 + 224 * cr);
  }
  return true;
}

// SDR desktop fallback (lock/UAC/SDR displays) keeps its actual SDR range in
// the PQ stream. It does not invent highlights or reinterpret eight-bit bytes.
inline double SrgbLinear(double value) {
  return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
}
inline bool SdrBgraToP010(const uint8_t* source, uint32_t source_stride,
                        uint16_t* y_plane, uint16_t* uv_plane, uint32_t stride,
                        uint32_t width, uint32_t height, double white_nits = 203) {
  if (!source || !y_plane || !uv_plane || !ValidImage(width, height) ||
      source_stride < width * 4 || stride < width * 2 || (stride & 1) ||
      !std::isfinite(white_nits) || white_nits <= 0 || white_nits > 10000) return false;
  static const auto linear = [] {
    std::array<double, 256> result{};
    for (size_t i = 0; i < result.size(); ++i) result[i] = SrgbLinear(i / 255.0);
    return result;
  }();
  for (uint32_t y = 0; y < height; y += 2) for (uint32_t x = 0; x < width; x += 2) {
    double cb = 0, cr = 0;
    for (uint32_t dy = 0; dy < 2; ++dy) for (uint32_t dx = 0; dx < 2; ++dx) {
      const auto* p = source + size_t(y + dy) * source_stride + (x + dx) * 4;
      const auto rgb = Rec709To2020({linear[p[2]] * white_nits, linear[p[1]] * white_nits,
                                     linear[p[0]] * white_nits});
      const Rgb pq{NitsToPq(rgb.r), NitsToPq(rgb.g), NitsToPq(rgb.b)};
      const double luma = 0.2627 * pq.r + 0.6780 * pq.g + 0.0593 * pq.b;
      y_plane[size_t(y + dy) * (stride / 2) + x + dx] = QuantizeP010(64 + 876 * luma);
      cb += (pq.b - luma) / 1.8814; cr += (pq.r - luma) / 1.4746;
    }
    auto* uv = uv_plane + size_t(y / 2) * (stride / 2) + x;
    uv[0] = QuantizeP010(512 + 224 * cb); uv[1] = QuantizeP010(512 + 224 * cr);
  }
  return true;
}

// BT.2390-style PQ-domain Hermite shoulder, with black fixed at zero.
// The SDR fallback uses a 100-nit target and a 1000-nit mastering assumption
// when content metadata is unavailable. HDR storage remains unchanged.
inline double ToneMapNits(double luminance, double source_peak = 1000, double target_peak = 100) {
  if (!std::isfinite(luminance) || luminance <= 0) return 0;
  if (!std::isfinite(source_peak) || !std::isfinite(target_peak) ||
      source_peak <= 0 || target_peak <= 0) return 0;
  if (source_peak <= target_peak) return std::min(luminance, target_peak);
  const double pq_peak = NitsToPq(source_peak);
  const double maximum = NitsToPq(target_peak) / pq_peak;
  const double knee = std::clamp(1.5 * maximum - 0.5, 0.0, 1.0);
  double value = NitsToPq(std::min(luminance, source_peak)) / pq_peak;
  if (value > knee) {
    const double t = (value - knee) / (1 - knee), t2 = t * t, t3 = t2 * t;
    value = (2 * t3 - 3 * t2 + 1) * knee + (t3 - 2 * t2 + t) * (1 - knee) +
        (-2 * t3 + 3 * t2) * maximum;
  }
  return PqToNits(std::clamp(value, 0.0, maximum) * pq_peak);
}
inline uint8_t SrgbByte(double linear) {
  linear = std::clamp(linear, 0.0, 1.0);
  const double value = linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
  return uint8_t(std::clamp(std::lround(value * 255), 0L, 255L));
}
inline bool P010ToSdrBgra(const uint16_t* y_plane, const uint16_t* uv_plane,
                         uint32_t stride, uint8_t* bgra, uint32_t bgra_stride,
                         uint32_t width, uint32_t height, double source_peak = 1000) {
  if (!y_plane || !uv_plane || !bgra || !ValidImage(width, height) ||
      stride < width * 2 || (stride & 1) || bgra_stride < width * 4 ||
      !std::isfinite(source_peak) || source_peak <= 0 || source_peak > 10000) return false;
  for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
    const double luma = (int(y_plane[size_t(y) * (stride / 2) + x] >> 6) - 64) / 876.0;
    const auto* uv = uv_plane + size_t(y / 2) * (stride / 2) + (x & ~1U);
    const double cb = (int(uv[0] >> 6) - 512) / 896.0;
    const double cr = (int(uv[1] >> 6) - 512) / 896.0;
    const double rp = luma + 1.4746 * cr, bp = luma + 1.8814 * cb;
    const double gp = (luma - 0.2627 * rp - 0.0593 * bp) / 0.6780;
    const Rgb linear{PqToNits(rp), PqToNits(gp), PqToNits(bp)};
    const double nits = 0.2627 * linear.r + 0.6780 * linear.g + 0.0593 * linear.b;
    const double scale = nits > 0 ? ToneMapNits(nits, source_peak) / (100.0 * nits) : 0;
    const auto rgb = Rec2020To709(linear);
    auto* p = bgra + size_t(y) * bgra_stride + x * 4;
    p[0] = SrgbByte(rgb.b * scale); p[1] = SrgbByte(rgb.g * scale);
    p[2] = SrgbByte(rgb.r * scale); p[3] = 255;
  }
  return true;
}
}  // namespace minirtc::hdr
