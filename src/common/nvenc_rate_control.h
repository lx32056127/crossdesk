#pragma once

#include <cstdint>
#include "minirtc.h"
#include "nvEncodeAPI.h"

namespace minirtc {
// Bound the encoder's rate-control burst budget to one frame in game mode.
// This is a bit budget, not a measured or guaranteed end-to-end latency.
inline void ApplyNvencLatencyBudget(NV_ENC_RC_PARAMS& rc,
                                    MiniRtcVideoContentType content,
                                    MiniRtcVideoDegradationPreference preference,
                                    uint32_t bitrate, uint32_t frame_rate) {
  const bool game = content == MiniRtcVideoContentType::ScreenContent &&
                    preference == MiniRtcVideoDegradationPreference::MaintainFrameRate &&
                    bitrate && frame_rate;
  const auto bits = game ? static_cast<uint32_t>((uint64_t(bitrate) + frame_rate - 1) / frame_rate) : 0;
  rc.vbvBufferSize = bits;
  rc.vbvInitialDelay = bits;
  // Other modes retain the encoder preset's reorder indication. Switching
  // modes rebuilds the encoder, while a bitrate update keeps the current mode.
  if (game) rc.zeroReorderDelay = 1;
}
}  // namespace minirtc
