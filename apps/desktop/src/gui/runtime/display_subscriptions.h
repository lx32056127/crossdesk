#pragma once

#include <display_subscription.h>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace crossdesk {
// State is per authorized connection, including its transport epoch. Legacy
// clients see only the primary capture; extra outputs never get broadcast.
class DisplaySubscriptions {
 public:
  bool Set(const std::string& id, const DisplaySubscription& request, size_t slots) {
    const auto normalized = DisplaySubscription::Parse(request.ToJson());
    if (!normalized || id.empty() ||
        std::any_of(request.displays.begin(), request.displays.end(),
                    [slots](int index) { return size_t(index) >= slots; })) return false;
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    if (found != states_.end()) {
      const auto& old = found->second;
      if (request.request_id == old.request_id) return normalized->displays == old.displays;
      if (static_cast<int32_t>(request.request_id - old.request_id) <= 0) return false;
    }
    std::set<int> combined(normalized->displays.begin(), normalized->displays.end());
    for (const auto& [other, state] : states_)
      if (other != id) combined.insert(state.displays.begin(), state.displays.end());
    if (combined.size() > kMaxSubscribedDisplays) return false;
    states_[id] = *normalized;
    return true;
  }
  bool Subscribed(const std::string& id, int display) const {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    return found != states_.end() && Contains(found->second, display);
  }
  bool Wants(const std::string& id, int display, int legacy_display) const {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    return found == states_.end() ? display == legacy_display : Contains(found->second, display);
  }
  std::vector<int> Targets(const std::string& id, int legacy_display) const {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    return found == states_.end() ? std::vector<int>{legacy_display} : found->second.displays;
  }
  std::set<int> Wanted(const std::vector<std::string>& connected) const {
    std::lock_guard lock(mutex_);
    std::set<int> result;
    for (const auto& id : connected) if (auto found = states_.find(id); found != states_.end())
      result.insert(found->second.displays.begin(), found->second.displays.end());
    return result;
  }
  void Remove(const std::string& id) { std::lock_guard lock(mutex_); states_.erase(id); }
 private:
  static bool Contains(const DisplaySubscription& request, int display) {
    return std::find(request.displays.begin(), request.displays.end(), display) != request.displays.end();
  }
  mutable std::mutex mutex_;
  std::unordered_map<std::string, DisplaySubscription> states_;
};
}  // namespace crossdesk
