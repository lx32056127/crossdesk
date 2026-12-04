#include "runtime/desktop_wake_on_lan.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <deque>
#include <mutex>

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::string_view magic = "CDWL1";
std::string Packet(Json value) { return std::string(magic) + value.dump(); }
}
struct DesktopWakeOnLan::State {
  struct Entry {
    Link link;
    Status status;
    uint64_t last = 0, waiting = 0;
    std::string reply;
    Clock::time_point query{}, sent{}, last_wake{};
  };
  struct Incoming { Link link; std::string bytes; Clock::time_point at; };
  bool supported = false;
  Execute execute;
  uint64_t next = 0, grant = 0;
  std::vector<Entry> entries;
  std::mutex mutex;
  std::vector<Link> active;
  std::deque<Incoming> incoming;
  Entry* Find(const Link& link) {
    for (auto& entry : entries) if (entry.link == link) return &entry;
    return nullptr;
  }
  bool Ask(Entry& entry, bool wake, const Send& send, Clock::time_point now) {
    if (entry.waiting) return false;
    if (!++next) ++next;
    entry.waiting = next; entry.sent = now; entry.query = now + std::chrono::seconds(2);
    entry.status.waiting = true;
    if (send(entry.link, Packet({{"id", next}, {"op", wake ? "wake" : "query"}, {"grant", entry.status.grant}}))) return true;
    entry.waiting = 0; entry.status.waiting = false; entry.status.error = "send_failed"; return false;
  }
  void Dispatch(const Incoming& incoming, const Send& send, Clock::time_point now) {
    auto* entry = Find(incoming.link); if (!entry) return;
    const auto value = Json::parse(incoming.bytes.begin() + magic.size(), incoming.bytes.end(), nullptr, false);
    if (!value.is_object() || !value.contains("id") || !value["id"].is_number_unsigned()) return;
    const auto id = value["id"].get<uint64_t>(); if (!id) return;
    if (!entry->link.host) {
      if (id != entry->waiting || !value.contains("status") || !value["status"].is_object()) return;
      const auto& status = value["status"];
      for (const auto* key : {"supported", "allowed", "sent"})
        if (!status.contains(key) || !status[key].is_boolean()) return;
      for (const auto* key : {"mac", "broadcast", "error"})
        if (!status.contains(key) || !status[key].is_string() || status[key].get_ref<const std::string&>().size() > 128) return;
      if (!status.contains("grant") || !status["grant"].is_number_unsigned()) return;
      Target target{status["mac"].get<std::string>(), status["broadcast"].get<std::string>()};
      if (status["allowed"].get<bool>() && !wake_on_lan::Normalize(target)) return;
      entry->status = {true, status["supported"].get<bool>(), status["allowed"].get<bool>(), false,
          status["sent"].get<bool>(), target, status["error"].get<std::string>(), status["grant"].get<uint64_t>()};
      entry->waiting = 0; return;
    }
    if (id <= entry->last) {
      if (id == entry->last && !entry->reply.empty()) send(entry->link, entry->reply);
      return;
    }
    if (!value.contains("op") || !value["op"].is_string() ||
        !value.contains("grant") || !value["grant"].is_number_unsigned()) return;
    const auto op = value["op"].get<std::string>();
    if (op != "query" && op != "wake") return;
    entry->last = id;
    if (op == "wake") {
      entry->status.sent = false;
      if (!supported) entry->status.error = "unsupported";
      else if (!entry->status.allowed || value["grant"] != entry->status.grant) entry->status.error = "permission_required";
      else if (entry->last_wake != Clock::time_point{} && now - entry->last_wake < std::chrono::seconds(3)) entry->status.error = "rate_limited";
      else {
        entry->last_wake = now;
        try { entry->status.error = execute ? execute(entry->status.target) : "unsupported"; }
        catch (...) { entry->status.error = "send_failed"; }
        entry->status.sent = entry->status.error.empty();
      }
    }
    const auto& status = entry->status;
    entry->reply = Packet({{"id", id}, {"status", {
        {"supported", status.supported}, {"allowed", status.allowed}, {"sent", status.sent},
        {"mac", status.allowed ? status.target.mac : ""}, {"broadcast", status.allowed ? status.target.broadcast : ""},
        {"error", status.error}, {"grant", status.grant}}}});
    send(entry->link, entry->reply);
  }
};
DesktopWakeOnLan::DesktopWakeOnLan(bool supported, Execute execute) : state_(std::make_unique<State>()) {
  state_->supported = supported; state_->execute = std::move(execute);
}
DesktopWakeOnLan::~DesktopWakeOnLan() = default;
bool DesktopWakeOnLan::IsFrame(const char* data, size_t size) {
  return data && size >= magic.size() && size <= 2048 && std::string_view(data, magic.size()) == magic;
}
void DesktopWakeOnLan::Receive(const Link& link, const char* data, size_t size, Clock::time_point now) {
  if (!IsFrame(data, size)) return;
  std::lock_guard lock(state_->mutex);
  if (state_->incoming.size() >= 32 || std::find(state_->active.begin(), state_->active.end(), link) == state_->active.end()) return;
  state_->incoming.push_back({link, std::string(data, size), now});
}
void DesktopWakeOnLan::Tick(const std::vector<Link>& links, const Send& send, Clock::time_point now) {
  auto& state = *state_;
  std::deque<State::Incoming> incoming;
  { std::lock_guard lock(state.mutex); state.active = links; incoming.swap(state.incoming); }
  std::erase_if(state.entries, [&](const auto& entry) { return std::find(links.begin(), links.end(), entry.link) == links.end(); });
  for (const auto& link : links) if (!state.Find(link)) {
    State::Entry entry{link}; entry.status.known = link.host; entry.status.supported = link.host && state.supported;
    state.entries.push_back(std::move(entry));
  }
  for (const auto& packet : incoming) if (now - packet.at < std::chrono::seconds(5)) state.Dispatch(packet, send, now);
  for (auto& entry : state.entries) if (!entry.link.host) {
    if (entry.waiting && now - entry.sent >= std::chrono::seconds(10)) {
      entry.waiting = 0; entry.status.waiting = entry.status.allowed = entry.status.known = false;
      entry.status.error = "timeout"; entry.query = now + std::chrono::seconds(10);
    }
    if (!entry.waiting && now >= entry.query) state.Ask(entry, false, send, now);
  }
}
bool DesktopWakeOnLan::Grant(const Link& link, bool allowed, const Target& target) {
  auto* entry = state_->Find(link);
  const auto valid = wake_on_lan::Normalize(target);
  if (!entry || !link.host || !state_->supported || (allowed && !valid)) return false;
  entry->status.allowed = allowed; entry->status.sent = false; entry->status.error.clear();
  entry->status.target = allowed ? *valid : Target{};
  entry->status.grant = ++state_->grant;
  // Cached replies never continue advertising a superseded grant.
  entry->reply.clear();
  return true;
}
bool DesktopWakeOnLan::Request(const Link& link, const Send& send, Clock::time_point now) {
  auto* entry = state_->Find(link);
  if (!entry || link.host || !entry->status.known || !entry->status.supported || !entry->status.allowed) return false;
  return state_->Ask(*entry, true, send, now);
}
DesktopWakeOnLan::Status DesktopWakeOnLan::Snapshot(const Link& link) const {
  const auto* entry = state_->Find(link); return entry ? entry->status : Status{};
}
}  // namespace crossdesk
