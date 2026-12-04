#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <algorithm>

namespace crossdesk {
// Capture is shared. Reserve before creating codecs, retaining the old mode
// until the whole request succeeds. No mutex is held across hardware work.
class VideoColorRequests {
 public:
  struct Mode { bool full_chroma = false, hdr = false; };
  struct Ticket { std::string id; uint64_t serial; Mode mode; };
  std::optional<Ticket> Begin(const std::string& id, int full_chroma, int hdr) {
    if (id.empty() || full_chroma < -1 || full_chroma > 1 || hdr < -1 || hdr > 1) return {};
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(id);
    if (found != entries_.end() && found->second.pending) return {};
    Mode next = found == entries_.end() ? Mode{} : found->second.active;
    if (full_chroma >= 0) next.full_chroma = full_chroma != 0;
    if (hdr >= 0) next.hdr = hdr != 0;
    if (next.full_chroma && next.hdr) return {};
    for (const auto& [other, state] : entries_) {
      if (other == id) continue;
      const auto conflicts = [&](Mode mode) {
        return (next.hdr && mode.full_chroma) || (next.full_chroma && mode.hdr);
      };
      if (conflicts(state.active) || (state.pending && conflicts(*state.pending))) return {};
    }
    auto& state = entries_[id];
    state.serial = ++serial_; state.pending = next;
    return Ticket{id, state.serial, next};
  }
  bool Complete(const Ticket& ticket, bool success) {
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(ticket.id);
    if (found == entries_.end() || found->second.serial != ticket.serial || !found->second.pending) return false;
    auto& state = found->second;
    if (success) state.active = *state.pending;
    state.pending.reset();
    if (!state.active.full_chroma && !state.active.hdr) entries_.erase(found);
    return true;
  }
  void Remove(const std::string& id) { std::lock_guard lock(mutex_); entries_.erase(id); }
  Mode Capture(const std::vector<std::string>& controllers) {
    std::lock_guard lock(mutex_);
    Mode result;
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (std::find(controllers.begin(), controllers.end(), it->first) == controllers.end()) {
        it = entries_.erase(it); continue;
      }
      result.full_chroma |= it->second.active.full_chroma;
      result.hdr |= it->second.active.hdr;
      ++it;
    }
    return result;
  }
 private:
  struct State { Mode active; std::optional<Mode> pending; uint64_t serial = 0; };
  std::mutex mutex_;
  uint64_t serial_ = 0;
  std::map<std::string, State> entries_;
};
}  // namespace crossdesk
