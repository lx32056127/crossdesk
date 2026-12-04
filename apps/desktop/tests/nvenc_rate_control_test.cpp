#include "nvenc_rate_control.h"
#include <iostream>
#include <stdexcept>

using namespace minirtc;
int main() {
  try {
    NV_ENC_RC_PARAMS rc{};
    for (uint32_t fps : {30, 60, 120, 144}) for (uint32_t bitrate : {1u, 500000u, 15000000u, 30000000u, UINT32_MAX}) {
      ApplyNvencLatencyBudget(rc, MiniRtcVideoContentType::ScreenContent,
                             MiniRtcVideoDegradationPreference::MaintainFrameRate, bitrate, fps);
      if (!rc.vbvBufferSize || uint64_t(rc.vbvBufferSize) * fps < bitrate ||
          uint64_t(rc.vbvBufferSize - 1) * fps >= bitrate || rc.vbvInitialDelay != rc.vbvBufferSize || !rc.zeroReorderDelay)
        throw std::runtime_error("game VBV exceeds one frame or overflows");
      for (const auto mode : {MiniRtcVideoDegradationPreference::MaintainResolution, MiniRtcVideoDegradationPreference::Balanced}) {
        const auto preset_reorder = rc.zeroReorderDelay;
        ApplyNvencLatencyBudget(rc, MiniRtcVideoContentType::ScreenContent, mode, bitrate, fps);
        if (rc.vbvBufferSize || rc.vbvInitialDelay || rc.zeroReorderDelay != preset_reorder)
          throw std::runtime_error("office/balanced retained game rate-control state");
      }
    }
    ApplyNvencLatencyBudget(rc, MiniRtcVideoContentType::RealtimeVideo,
                           MiniRtcVideoDegradationPreference::MaintainFrameRate, 15000000, 60);
    if (rc.vbvBufferSize) throw std::runtime_error("camera encoding was changed");
    ApplyNvencLatencyBudget(rc, MiniRtcVideoContentType::ScreenContent,
                           MiniRtcVideoDegradationPreference::MaintainFrameRate, 15000000, 0);
    if (rc.vbvBufferSize) throw std::runtime_error("invalid FPS divided by zero");
    std::cout << "NVENC game VBV, bitrate/FPS boundaries and office fallback passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
