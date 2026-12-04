#pragma once
#include "runtime/desktop_tcp_forward.h"
#include <algorithm>
#include <chrono>
#include <optional>

namespace crossdesk {
// UI-thread owned. A limit belongs to the authenticated connection, never a
// saved device ID. Expire before dispatching queued privileged tool requests.
class ToolAccessDeadlines {
 public:
  using Link = DesktopTcpForward::Link;
  using Clock = std::chrono::steady_clock;
  bool Arm(const Link& link, unsigned minutes, Clock::time_point now = Clock::now()) {
    if (!link.host || link.peer.empty() || link.session.empty() || !minutes || minutes > 1440) return false;
    Clear(link);
    entries_.push_back({link, now + std::chrono::minutes(minutes), false});
    return true;
  }
  void Block(const Link& link) {
    if (!link.host) return;
    Clear(link); entries_.push_back({link, Clock::time_point::min(), true});
  }
  void Clear(const Link& link) { std::erase_if(entries_, [&](const auto& entry) { return entry.link == link; }); }
  bool CanGrant(const Link& link, Clock::time_point now = Clock::now()) const {
    const auto* entry = Find(link);
    return !entry || (!entry->expired && now < entry->deadline);
  }
  // nullopt: no limit; zero: blocked/expired; positive: seconds remaining.
  std::optional<int64_t> Remaining(const Link& link, Clock::time_point now = Clock::now()) const {
    const auto* entry = Find(link); if (!entry) return {};
    if (entry->expired || now >= entry->deadline) return 0;
    return std::chrono::ceil<std::chrono::seconds>(entry->deadline - now).count();
  }
  std::vector<Link> Expire(const std::vector<Link>& active, Clock::time_point now = Clock::now()) {
    std::vector<Link> expired;
    std::erase_if(entries_, [&](const auto& entry) {
      if (std::find(active.begin(), active.end(), entry.link) != active.end()) return false;
      // A limited terminal must not outlive its deadline via disconnected
      // session recovery. Revoke while the old backend entry still exists.
      if (!entry.expired) expired.push_back(entry.link);
      return true;
    });
    for (auto& entry : entries_) if (!entry.expired && now >= entry.deadline) {
      entry.expired = true; expired.push_back(entry.link);
    }
    return expired;
  }
 private:
  struct Entry { Link link; Clock::time_point deadline; bool expired; };
  const Entry* Find(const Link& link) const {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const auto& entry) { return entry.link == link; });
    return found == entries_.end() ? nullptr : &*found;
  }
  std::vector<Entry> entries_;
};
}  // namespace crossdesk
