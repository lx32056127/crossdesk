/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POINTER_MOTION_H_
#define _POINTER_MOTION_H_

#include <algorithm>

#include "rendering/video_geometry.h"

namespace crossdesk {

class PointerMotion {
 public:
  // Positions and viewport dimensions are in logical pixels.
  VideoPoint Update(VideoPoint local, VideoPoint viewport, int percent) {
    if (percent == 100 || !previous_ || viewport.x != size_.x || viewport.y != size_.y) {
      x_ = local.x;
      y_ = local.y;
    } else {
      const double gain = percent / 100.0;
      x_ = std::clamp<double>(x_ + (local.x - previous_->x) * gain, 0, viewport.x);
      y_ = std::clamp<double>(y_ + (local.y - previous_->y) * gain, 0, viewport.y);
    }
    previous_ = local;
    size_ = viewport;
    return {static_cast<float>(x_), static_cast<float>(y_)};
  }

  // Slint can replay a hover after a button grab or wheel event. Compare
  // video-mapped local coordinates, not the corrected host hotspot we sent.
  bool Stationary(VideoPoint mapped) const {
    return last_mapped_ && last_mapped_->x == mapped.x && last_mapped_->y == mapped.y;
  }

  std::optional<VideoPoint> Target(VideoPoint mapped, bool motion,
                                   std::optional<VideoPoint> held,
                                   std::optional<VideoPoint> host) {
    const bool stationary = Stationary(mapped);
    last_mapped_ = mapped;
    if (motion) {
      if (stationary) return std::nullopt;
      return mapped;
    }
    // A newer host sample cannot change the endpoint of a drag or chord.
    if (held) return held;
    return host.value_or(mapped);
  }

 private:
  std::optional<VideoPoint> last_mapped_;
  std::optional<VideoPoint> previous_;
  VideoPoint size_{};
  double x_ = 0, y_ = 0;
};

}  // namespace crossdesk

#endif
