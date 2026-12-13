/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CURSOR_PRESENTATION_H_
#define _CURSOR_PRESENTATION_H_

#include <remote_action.h>

#include <cstdint>
#include <memory>
#include <optional>

namespace crossdesk {

enum class CursorMode { local, remote, smart, game };

// All times use one monotonic millisecond clock. The owning session's cursor
// mutex protects this policy from the transport and UI threads.
class CursorPresentation {
 public:
  static constexpr uint64_t kStateTimeoutMs = 1500;  // Three 500ms heartbeats.
  static constexpr uint64_t kInputActivityMs = 1500;

  static constexpr uint64_t kPredictionMs = 64;

  void Observe(const CursorState& state, uint64_t now, const CursorBitmap& image = {}) {
    if (state.render_mode == CursorRenderMode::unknown) {
      // Only an actual sample can establish or extend the recovery deadline.
      sample_unavailable_ = true;
      return;
    }
    sample_unavailable_ = false;
    stale_at_ = now + kStateTimeoutMs;
    const bool separate =
        state.render_mode == CursorRenderMode::separate ||
        (state.render_mode == CursorRenderMode::legacy && state.visible);
    if (!separate || !state.bitmap_id || state.bitmap_id != bitmap_id_) {
      bitmap_.reset();
      bitmap_id_ = 0;
    }
    if (separate && state.bitmap_id && !bitmap_ && !image.argb_runs.empty() &&
        image.Id() == state.bitmap_id && image.Valid()) {
      bitmap_ = std::make_shared<const CursorBitmap>(image);
      bitmap_id_ = state.bitmap_id;
    }
    if (state.position_update) position_at_ = state.position_valid ? std::optional(now) : std::nullopt;
    hidden_reason_ = state.render_mode == CursorRenderMode::hidden
                         ? state.hidden_reason : CursorHiddenReason::unspecified;
    if (separate) {
      mac_locator_allowed_ = state.shape != RemoteCursorShape::none;
    } else if (hidden_reason_ != CursorHiddenReason::system_hidden) {
      // Embedded cursors and other hiding policies end the separate-cursor
      // history. A later system_hidden sample must not revive that overlay.
      mac_locator_allowed_ = false;
    }
    held_shape_ = separate ? state.shape : RemoteCursorShape::none;
    if (held_shape_ != RemoteCursorShape::none) {
      last_visible_shape_ = held_shape_;
    }
    if (hidden_reason_ != CursorHiddenReason::no_pointing_device)
      fallback_engaged_ = false;
  }

  void NoteInput(uint64_t now) { last_input_ = now; }

  bool Fresh(uint64_t now) const { return stale_at_ && now < *stale_at_; }
  bool HasPosition(uint64_t now) const {
    return Fresh(now) && position_at_ && now - *position_at_ < kStateTimeoutMs;
  }
  bool Follow(CursorMode mode, uint64_t now, bool dragging) const {
    if (!HasPosition(now) || mode == CursorMode::local) return false;
    if (mode != CursorMode::smart) return true;
    // Do not switch back to a position that pre-dates the latest local input.
    return !dragging && (!last_input_ || (*position_at_ >= *last_input_ &&
                                         now - *last_input_ >= kPredictionMs));
  }
  std::shared_ptr<const CursorBitmap> Bitmap(uint64_t now) const {
    return Fresh(now) ? bitmap_ : nullptr;
  }

  RemoteCursorShape Resolve(uint64_t now, HostPlatform remote_platform) {
    if (!stale_at_) return RemoteCursorShape::default_cursor;

    // macOS can keep its system cursor hidden after typing even while remote
    // mouse events move it. Keep a previously separate desktop locator across
    // those heartbeats; the video has no pointer to fall back to. On a new
    // connection, use an arrow until the first visible shape arrives. The
    // protocol cannot distinguish typing from other system_hidden cases;
    // restrict this policy to identified Mac hosts and stop on any explicit
    // embedded cursor or other hiding policy.
    if (remote_platform == HostPlatform::MacOS &&
        hidden_reason_ == CursorHiddenReason::system_hidden &&
        mac_locator_allowed_) {
      return last_visible_shape_;
    }

    const bool recent_input =
        last_input_ && now - *last_input_ < kInputActivityMs;
    // Windows may keep the cursor suppressed after touch or pen input even
    // while a remote mouse is moving. Give that controller a local pointer.
    if (remote_platform == HostPlatform::Windows && recent_input &&
        !sample_unavailable_ && hidden_reason_ == CursorHiddenReason::system_suppressed)
      return RemoteCursorShape::default_cursor;
    const bool can_recover =
        now >= *stale_at_ || (!sample_unavailable_ &&
                              hidden_reason_ == CursorHiddenReason::no_pointing_device);
    if (can_recover && recent_input) {
      fallback_engaged_ = true;
    }
    // Once needed, retain the locator while idle until a good non-compatibility
    // sample arrives. Otherwise it would blink off whenever input pauses.
    return fallback_engaged_ ? last_visible_shape_ : held_shape_;
  }

 private:
  bool sample_unavailable_ = false;
  CursorHiddenReason hidden_reason_ = CursorHiddenReason::unspecified;
  bool mac_locator_allowed_ = true;
  bool fallback_engaged_ = false;
  std::optional<uint64_t> stale_at_;
  std::optional<uint64_t> last_input_, position_at_;
  std::shared_ptr<const CursorBitmap> bitmap_;
  uint32_t bitmap_id_ = 0;
  RemoteCursorShape held_shape_ = RemoteCursorShape::default_cursor;
  RemoteCursorShape last_visible_shape_ = RemoteCursorShape::default_cursor;
};

}  // namespace crossdesk

#endif
