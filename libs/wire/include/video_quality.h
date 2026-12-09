#pragma once

namespace crossdesk {

inline constexpr int kVideoQualityLow = 0;
inline constexpr int kVideoQualityHigh = 2;
inline constexpr int kVideoQualityUltraLow = 3;
inline constexpr int kVideoQualityOriginal = 4;

inline constexpr bool IsVideoQuality(int quality) {
  return quality >= kVideoQualityLow && quality <= kVideoQualityOriginal;
}

}  // namespace crossdesk
