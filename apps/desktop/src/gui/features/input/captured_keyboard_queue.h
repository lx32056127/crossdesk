/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURED_KEYBOARD_QUEUE_H_
#define _CAPTURED_KEYBOARD_QUEUE_H_

#include <array>
#include <cstddef>
#include <chrono>
#include <mutex>
#include <vector>

#include "keyboard_state.h"

namespace crossdesk {

class CapturedKeyboardQueue {
 public:
  using Clock = std::chrono::steady_clock;
  struct Batch {
    std::vector<KeyboardInput> events;
    bool resync = false;
    PressedKeys pressed;
    Clock::time_point oldest_at{};
  };

  // True only on an empty -> pending transition. The hook may post a UI wake
  // after releasing this mutex; it must never send network data itself.
  bool Push(const KeyboardInput& input, Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    const int slot = KeyboardKeySlot(input.key_code, input.scan_code, input.extended);
    const auto held = pressed_.find(slot);
    const bool repeat = input.is_down && input.key_code != kUnicodePacket &&
                        held != pressed_.end() &&
                        held->second.scan_code == input.scan_code &&
                        held->second.extended == input.extended;
    if (input.is_down)
      pressed_[slot] = {input.key_code, input.scan_code, input.extended};
    else
      pressed_.erase(slot);

    if (resync_) return false;
    const bool wake = count_ == 0;
    if (wake) oldest_at_ = now;
    if (count_ == kCapacity) {
      // The event history is incomplete. Retain the authoritative state,
      // including releases, rather than dropping arbitrary key edges.
      count_ = 0;
      resync_ = true;
      return false;
    }
    events_[count_++] = {input, now, repeat};
    return wake;
  }

  Batch Drain(Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    Batch batch;
    batch.oldest_at = oldest_at_;
    batch.resync = resync_;
    if (resync_) {
      batch.pressed = pressed_;
    } else {
      batch.events.reserve(count_);
      for (size_t i = 0; i < count_; ++i) {
        const auto& event = events_[i];
        // A stalled UI must not replay a burst of expired auto-repeats.
        // First presses, separate taps and every release are unconditional.
        if (event.repeat && now - event.at > kMaxQueuedKeyRepeatAge) continue;
        batch.events.push_back(event.input);
      }
    }
    count_ = 0;
    resync_ = false;
    oldest_at_ = {};
    return batch;
  }

  void Clear(const PressedKeys& inherited = {}) {
    std::lock_guard lock(mutex_);
    count_ = 0;
    resync_ = false;
    pressed_ = inherited;
    oldest_at_ = {};
  }

 private:
  static constexpr size_t kCapacity = 512;
  std::mutex mutex_;
  struct Event {
    KeyboardInput input;
    Clock::time_point at;
    bool repeat;
  };
  std::array<Event, kCapacity> events_{};
  size_t count_ = 0;
  bool resync_ = false;
  Clock::time_point oldest_at_{};
  PressedKeys pressed_;
};

}  // namespace crossdesk

#endif
