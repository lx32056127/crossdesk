#pragma once

#include <algorithm>
#include <cstdint>

#include "minirtc.h"
#include "video_frame_rate.h"

namespace minirtc {

// Admission only: never discard an encoded reference frame to meet a deadline.
// Keep office/camera policy unchanged; gaming budgets follow the frame period.
struct VideoLatencyBudget {
  int64_t admission_ms = 80;
  int64_t oldest_packet_ms = 100;
  int64_t encode_queue_ms = 0;  // Zero disables expiration before encoding.

  static VideoLatencyBudget For(MiniRtcVideoContentType content,
                                MiniRtcVideoDegradationPreference preference,
                                int fps) {
    if (content != MiniRtcVideoContentType::ScreenContent ||
        preference != MiniRtcVideoDegradationPreference::MaintainFrameRate)
      return {};
    const int64_t period = std::clamp((1000 + NormalizeVideoFrameRate(fps) - 1) /
                                      NormalizeVideoFrameRate(fps), 8, 34);
    return {period, 2 * period, period};
  }

  bool EncodeExpired(int64_t queued_ms) const {
    return encode_queue_ms > 0 && queued_ms >= encode_queue_ms;
  }
};

}  // namespace minirtc
