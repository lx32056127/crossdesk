#include "runtime/desktop_power_control.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <deque>
#include <mutex>
#include <optional>

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::string_view kMagic = "CDPW1";
constexpr unsigned kMaxDelay = 24 * 60 * 60;
bool Action(std::string_view action) {
  return action == "lock" || action == "restart" || action == "shutdown";
}
std::string Packet(Json value) { return std::string(kMagic) + value.dump(); }
}

struct DesktopPowerControl::State {
  struct Entry {
    Link link;
    Status status;
    uint64_t last_request = 0, awaiting = 0;
    std::string cached_reply;
    Clock::time_point sent{}, query_at{};
  };
  struct Incoming { Link link; std::string packet; Clock::time_point received; };
  struct Scheduled { Link link; std::string action; Clock::time_point when; };
  bool supported;
  Execute execute;
  uint64_t next = 0;
  std::vector<Entry> entries;
  std::optional<Scheduled> scheduled;
  std::mutex mutex;
  std::vector<Link> active;
  std::deque<Incoming> incoming;

  Entry* Find(const Link& link) {
    for (auto& entry : entries) if (entry.link == link) return &entry;
    return nullptr;
  }
  Status Get(const Entry& entry, Clock::time_point now) const {
    auto status = entry.status;
    if (entry.link.host && scheduled && scheduled->link == entry.link) {
      status.state = "scheduled";
      status.action = scheduled->action;
      status.remaining_seconds = static_cast<int>(std::max<int64_t>(0,
          std::chrono::ceil<std::chrono::seconds>(scheduled->when - now).count()));
    }
    return status;
  }
  Json Value(const Entry& entry, Clock::time_point now) const {
    const auto status = Get(entry, now);
    return {{"supported", status.supported}, {"allowed", status.allowed},
            {"state", status.state}, {"action", status.action},
            {"remaining", status.remaining_seconds}, {"error", status.error}};
  }
  bool SendRequest(Entry& entry, std::string_view operation, unsigned delay,
                   const Send& send, Clock::time_point now) {
    if (entry.awaiting) return false;
    if (!++next) ++next;
    entry.awaiting = next;
    entry.sent = now;
    entry.query_at = now + std::chrono::seconds(2);
    entry.status.waiting = true;
    const bool sent = send(entry.link, Packet({{"id", next}, {"op", operation}, {"delay", delay}}));
    if (!sent) {
      entry.awaiting = 0;
      entry.status.waiting = false;
      entry.status.error = "send_failed";
    }
    return sent;
  }
  void Dispatch(const Incoming& message, const Send& send, Clock::time_point now) {
    auto* entry = Find(message.link);
    if (!entry) return;
    const auto packet = Json::parse(message.packet.begin() + kMagic.size(), message.packet.end(), nullptr, false);
    if (!packet.is_object() || !packet.contains("id") || !packet["id"].is_number_unsigned()) return;
    const auto id = packet["id"].get<uint64_t>();
    if (!id) return;
    if (!entry->link.host) {
      if (id != entry->awaiting || !packet.contains("status")) return;
      const auto& value = packet["status"];
      if (!value.is_object() || !value.contains("supported") || !value["supported"].is_boolean() ||
          !value.contains("allowed") || !value["allowed"].is_boolean() ||
          !value.contains("state") || !value["state"].is_string() ||
          !value.contains("action") || !value["action"].is_string() ||
          !value.contains("error") || !value["error"].is_string() ||
          !value.contains("remaining") || !value["remaining"].is_number_integer() ||
          value["remaining"] < 0 || value["remaining"] > kMaxDelay) return;
      const auto state = value["state"].get<std::string>();
      const auto action = value["action"].get<std::string>();
      if ((state != "idle" && state != "scheduled" && state != "accepted" && state != "failed" && state != "cancelled") ||
          (!action.empty() && !Action(action)) || value["error"].get_ref<const std::string&>().size() > 128) return;
      entry->status = {true, value["supported"].get<bool>(), value["allowed"].get<bool>(), false,
                       state, action, value["error"].get<std::string>(), value["remaining"].get<int>()};
      entry->awaiting = 0;
      return;
    }
    if (id <= entry->last_request) {
      if (id == entry->last_request && !entry->cached_reply.empty()) send(entry->link, entry->cached_reply);
      return;  // Replayed operations never execute twice.
    }
    if (!packet.contains("op") || !packet["op"].is_string() ||
        !packet.contains("delay") || !packet["delay"].is_number_integer() ||
        packet["delay"] < 0 || packet["delay"] > kMaxDelay) return;
    const auto operation = packet["op"].get<std::string>();
    const auto delay = packet["delay"].get<unsigned>();
    if (operation != "query" && operation != "cancel" && !Action(operation)) return;
    entry->last_request = id;
    if (operation != "query") {
      entry->status.error.clear();
      if (!supported) entry->status.error = "unsupported";
      else if (!entry->status.allowed) entry->status.error = "permission_required";
      else if (operation == "cancel") {
        if (scheduled && scheduled->link == entry->link) {
          scheduled.reset();
          entry->status.state = "cancelled";
          entry->status.action.clear();
        } else entry->status.error = "no_scheduled_operation";
      } else if (scheduled) entry->status.error = "busy";
      else {
        entry->status.state = "scheduled";
        entry->status.action = operation;
        scheduled = Scheduled{entry->link, operation, now + std::chrono::seconds(delay)};
      }
    }
    entry->cached_reply = Packet({{"id", id}, {"status", Value(*entry, now)}});
    send(entry->link, entry->cached_reply);
  }
};

DesktopPowerControl::DesktopPowerControl(bool supported, Execute execute)
    : state_(std::make_unique<State>()) {
  state_->supported = supported;
  state_->execute = std::move(execute);
}
DesktopPowerControl::~DesktopPowerControl() = default;
bool DesktopPowerControl::IsFrame(const char* data, size_t size) {
  return data && size >= kMagic.size() && size <= 4096 && std::string_view(data, kMagic.size()) == kMagic;
}
void DesktopPowerControl::Receive(const Link& link, const char* data, size_t size, Clock::time_point now) {
  if (!IsFrame(data, size)) return;
  auto& state = *state_;
  std::lock_guard lock(state.mutex);
  if (state.incoming.size() >= 64 || std::find(state.active.begin(), state.active.end(), link) == state.active.end()) return;
  state.incoming.push_back({link, std::string(data, size), now});
}
void DesktopPowerControl::Tick(const std::vector<Link>& active, const Send& send, Clock::time_point now) {
  auto& state = *state_;
  std::deque<State::Incoming> incoming;
  {
    std::lock_guard lock(state.mutex);
    state.active = active;
    incoming.swap(state.incoming);
  }
  const auto contains = [&](const Link& link) { return std::find(active.begin(), active.end(), link) != active.end(); };
  if (state.scheduled && !contains(state.scheduled->link)) state.scheduled.reset();
  std::erase_if(state.entries, [&](const auto& entry) { return !contains(entry.link); });
  for (const auto& link : active) {
    if (state.Find(link)) continue;
    State::Entry entry{link};
    entry.status.known = link.host;
    entry.status.supported = link.host && state.supported;
    state.entries.push_back(std::move(entry));
  }
  for (const auto& message : incoming)
    if (now - message.received < std::chrono::seconds(5))
      state.Dispatch(message, send, now);
  if (state.scheduled && now >= state.scheduled->when) {
    const auto operation = std::move(*state.scheduled);
    state.scheduled.reset();
    auto* entry = state.Find(operation.link);
    if (entry && entry->status.allowed) {
      try { entry->status.error = state.execute ? state.execute(operation.action) : "unsupported"; }
      catch (...) { entry->status.error = "execution_failed"; }
      entry->status.state = entry->status.error.empty() ? "accepted" : "failed";
    }
  }
  for (auto& entry : state.entries) {
    if (entry.link.host) continue;
    if (entry.awaiting && now - entry.sent >= std::chrono::seconds(10)) {
      entry.awaiting = 0;
      entry.status.waiting = false;
      entry.status.known = false;
      entry.status.allowed = false;
      entry.status.error = "timeout";
      entry.query_at = now + std::chrono::seconds(10);
    }
    if (!entry.awaiting && now >= entry.query_at) state.SendRequest(entry, "query", 0, send, now);
  }
}
bool DesktopPowerControl::Grant(const Link& link, bool allowed) {
  auto& state = *state_;
  auto* entry = state.Find(link);
  if (!entry || !link.host || !state.supported) return false;
  entry->status.allowed = allowed;
  entry->status.error.clear();
  if (!allowed && state.scheduled && state.scheduled->link == link) {
    state.scheduled.reset();
    entry->status.state = "cancelled";
    entry->status.action.clear();
  }
  return true;
}
bool DesktopPowerControl::Request(const Link& link, std::string_view action, unsigned delay,
                                   const Send& send, Clock::time_point now) {
  auto* entry = state_->Find(link);
  if (!entry || link.host || !entry->status.known || !entry->status.supported || !entry->status.allowed ||
      (!Action(action) && action != "cancel") || delay > kMaxDelay) return false;
  entry->status.error.clear();
  return state_->SendRequest(*entry, action, delay, send, now);
}
DesktopPowerControl::Status DesktopPowerControl::Snapshot(const Link& link, Clock::time_point now) const {
  const auto* entry = state_->Find(link);
  return entry ? state_->Get(*entry, now) : Status{};
}
}  // namespace crossdesk
