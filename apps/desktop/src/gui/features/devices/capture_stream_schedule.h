#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace crossdesk {
// The delivery mutex owns this schedule. Interleaved monitors must neither
// consume each other's frame budget nor force a keyframe on every callback.
class CaptureStreamSchedule {
 public:
  using Clock = std::chrono::steady_clock;
  struct Admission { bool send, keyframe; };
  Admission Admit(const std::string& stream, Clock::time_point now, int fps, bool secure) {
    auto& state = states_[stream];
    const bool changed = !state.initialized || state.generation != generation_ || state.secure != secure;
    const auto interval = std::chrono::nanoseconds(1'000'000'000 / (fps > 0 ? fps : 1));
    if (!changed && now + std::chrono::milliseconds(1) < state.next) return {false, false};
    state.next = changed || state.next == Clock::time_point{} ? now + interval : state.next + interval;
    if (state.next <= now) state.next = now + interval;
    state.initialized = true; state.generation = generation_; state.secure = secure;
    return {true, changed};
  }
  void Reset() { ++generation_; }
  void Forget(const std::string& stream) { states_.erase(stream); }
 private:
  struct State { Clock::time_point next{}; uint64_t generation = 0; bool initialized = false, secure = false; };
  uint64_t generation_ = 0;
  std::unordered_map<std::string, State> states_;
};
}  // namespace crossdesk
