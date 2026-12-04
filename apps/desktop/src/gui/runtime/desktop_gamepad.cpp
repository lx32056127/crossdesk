#include "runtime/desktop_gamepad.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <deque>
#include <mutex>

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::string_view magic = "CDGP1";
std::string Packet(Json value) { return std::string(magic) + value.dump(); }
bool Unsigned(const Json& p, const char* key, uint64_t max = UINT64_MAX) {
  return p.contains(key) && p[key].is_number_unsigned() && p[key].get<uint64_t>() <= max;
}
bool Axis(const Json& p, size_t i) {
  return p[i].is_number_integer() &&
      (p[i].is_number_unsigned() ? p[i].get<uint64_t>() <= INT16_MAX
                               : p[i].get<int64_t>() >= INT16_MIN && p[i].get<int64_t>() <= INT16_MAX);
}
}
struct DesktopGamepad::State {
  struct Entry {
    Link link;
    Status status;
    uint64_t last = 0, awaiting = 0, run = 0, sequence = 0;
    std::string reply, operation, local_error;
    Clock::time_point sent{}, query{};
  };
  struct Incoming { Link link; std::string bytes; bool input; Clock::time_point received; };
  std::unique_ptr<GamepadDevices> devices;
  std::vector<Entry> entries;
  std::optional<Link> source, target;
  Clock::time_point last_input{}, last_sent{}, last_feedback{}, last_rumble{};
  std::optional<GamepadReport> previous;
  uint64_t next = 0, sequence = 0;
  std::mutex mutex;
  std::vector<Link> active;
  std::optional<Link> input_owner;
  std::deque<Incoming> incoming;
  Entry* Find(const Link& link) {
    for (auto& entry : entries) if (entry.link == link) return &entry;
    return nullptr;
  }
  void CloseSource() {
    if (devices) { devices->Rumble({}); devices->CloseInput(); }
    if (source) if (auto* entry = Find(*source)) entry->status.sending = false;
    source.reset(); previous.reset();
  }
  void CloseTarget() {
    if (devices) devices->DestroyTarget();
    if (target) if (auto* entry = Find(*target)) { entry->status.receiving = false; entry->run = 0; }
    target.reset();
    std::lock_guard lock(mutex);
    input_owner.reset();
    std::erase_if(incoming, [](const auto& item) { return item.input; });
  }
  bool Request(Entry& entry, std::string operation, const Send& send, Clock::time_point now) {
    if (!++next) ++next;
    entry.awaiting = next; entry.operation = std::move(operation);
    entry.status.waiting = true; entry.sent = now; entry.query = now + std::chrono::seconds(2);
    if (send(entry.link, Packet({{"id", next}, {"op", entry.operation}}))) return true;
    entry.awaiting = 0; entry.status.waiting = false; entry.status.error = "send_failed";
    return false;
  }
  void Dispatch(const Incoming& incoming, const Send& send, Clock::time_point now) {
    auto* entry = Find(incoming.link);
    if (!entry) return;
    const auto p = Json::parse(incoming.bytes.begin() + magic.size(), incoming.bytes.end(), nullptr, false);
    if (!p.is_object()) return;
    const auto op = p.contains("op") && p["op"].is_string() ? p["op"].get<std::string>() : "";
    if (incoming.input) {
      if (op != "state" || !entry->link.host || target != entry->link || !entry->status.allowed ||
          now - incoming.received > std::chrono::milliseconds(100) ||
          !Unsigned(p, "run") || p["run"] != entry->run || !Unsigned(p, "seq") ||
          p["seq"].get<uint64_t>() <= entry->sequence || !Unsigned(p, "buttons", 65535) ||
          !Unsigned(p, "lt", 255) || !Unsigned(p, "rt", 255) ||
          !p.contains("axes") || !p["axes"].is_array() || p["axes"].size() != 4) return;
      const auto& a = p["axes"];
      for (size_t i = 0; i < 4; ++i) if (!Axis(a, i)) return;
      entry->sequence = p["seq"].get<uint64_t>();
      const GamepadReport report{p["buttons"].get<uint16_t>(), p["lt"].get<uint8_t>(), p["rt"].get<uint8_t>(),
          a[0].get<int16_t>(), a[1].get<int16_t>(), a[2].get<int16_t>(), a[3].get<int16_t>()};
      if (!devices->UpdateTarget(report)) { entry->status.error = "output_failed"; CloseTarget(); }
      else last_input = now;
      return;
    }
    if (op == "rumble") {
      if (!entry->link.host && source == entry->link && entry->status.sending &&
          now - incoming.received <= std::chrono::milliseconds(100) &&
          Unsigned(p, "run") && p["run"] == entry->run && Unsigned(p, "large", 255) && Unsigned(p, "small", 255)) {
        devices->Rumble({p["large"].get<uint8_t>(), p["small"].get<uint8_t>()}); last_rumble = now;
      }
      return;
    }
    if (!Unsigned(p, "id") || p["id"] == 0) return;
    const auto id = p["id"].get<uint64_t>();
    if (!entry->link.host) {
      if (id != entry->awaiting || !Unsigned(p, "run") || !p.contains("available") || !p["available"].is_boolean() ||
          !p.contains("allowed") || !p["allowed"].is_boolean() || !p.contains("receiving") || !p["receiving"].is_boolean() ||
          !p.contains("error") || !p["error"].is_string() || p["error"].get_ref<const std::string&>().size() > 128) return;
      entry->status.known = true; entry->status.waiting = false; entry->awaiting = 0;
      entry->status.available = p["available"].get<bool>(); entry->status.allowed = p["allowed"].get<bool>();
      entry->status.receiving = p["receiving"].get<bool>();
      entry->status.error = entry->local_error.empty() ? p["error"].get<std::string>() : entry->local_error;
      if (source == entry->link) {
        if (entry->operation == "start") entry->run = id;
        entry->status.sending = entry->status.allowed && entry->status.receiving && entry->status.error.empty() && p["run"] == entry->run;
        if (!entry->status.sending) CloseSource();
      }
      return;
    }
    if (id <= entry->last) { if (id == entry->last && !entry->reply.empty()) send(entry->link, entry->reply); return; }
    if (op != "query" && op != "start" && op != "stop") return;
    entry->last = id;
    entry->status.available = devices->Available();
    if (op != "query") {
      entry->status.error.clear();
      if (op == "stop") { if (target == entry->link) CloseTarget(); }
      else if (!entry->status.allowed) entry->status.error = "permission_required";
      else if (!entry->status.available) entry->status.error = "driver_unavailable";
      else if (source || (target && target != entry->link)) entry->status.error = "busy";
      else if (!target) {
        if (!devices->CreateTarget()) entry->status.error = "output_failed";
        else {
          target = entry->link; entry->status.receiving = true; entry->run = id; entry->sequence = 0; last_input = now;
          std::lock_guard lock(mutex); input_owner = entry->link;
        }
      }
    }
    entry->reply = Packet({{"id", id}, {"run", entry->run}, {"available", entry->status.available},
        {"allowed", entry->status.allowed}, {"receiving", entry->status.receiving}, {"error", entry->status.error}});
    send(entry->link, entry->reply);
  }
};
DesktopGamepad::DesktopGamepad(std::unique_ptr<GamepadDevices> devices) : state_(std::make_unique<State>()) {
  state_->devices = std::move(devices);
}
DesktopGamepad::~DesktopGamepad() { Shutdown(); }
void DesktopGamepad::Shutdown() {
  { std::lock_guard lock(state_->mutex); state_->active.clear(); state_->incoming.clear(); }
  state_->CloseSource(); state_->CloseTarget(); state_->entries.clear(); state_->devices.reset();
}
bool DesktopGamepad::IsFrame(const char* data, size_t size) {
  return data && size >= magic.size() && size <= 1024 && std::string_view(data, magic.size()) == magic;
}
void DesktopGamepad::Receive(const Link& link, const char* data, size_t size, bool input, Clock::time_point now) {
  if (!IsFrame(data, size)) return;
  std::lock_guard lock(state_->mutex);
  if (std::find(state_->active.begin(), state_->active.end(), link) == state_->active.end()) return;
  if (input && state_->input_owner != link) return;
  if (state_->incoming.size() >= 128) return;
  state_->incoming.push_back({link, std::string(data, size), input, now});
}
std::vector<GamepadDevices::Device> DesktopGamepad::Inputs() {
  return state_->devices ? state_->devices->Inputs() : std::vector<GamepadDevices::Device>{};
}
bool DesktopGamepad::Grant(const Link& link, bool allowed) {
  auto* entry = state_->Find(link);
  if (!entry || !link.host || (allowed && !state_->devices->Available())) return false;
  entry->status.allowed = allowed; entry->status.error.clear();
  if (!allowed && state_->target == link) state_->CloseTarget();
  return true;
}
bool DesktopGamepad::Start(const Link& link, uint32_t input, const Send& send, Clock::time_point now) {
  auto& state = *state_; auto* entry = state.Find(link);
  if (!entry || link.host || entry->awaiting || !entry->status.known || !entry->status.allowed ||
      !entry->status.available || state.source || state.target) return false;
  entry->status.error.clear(); entry->local_error.clear();
  if (!state.devices->OpenInput(input)) { entry->status.error = "input_failed"; return false; }
  state.source = link; state.sequence = 0;
  if (state.Request(*entry, "start", send, now)) return true;
  state.CloseSource(); return false;
}
void DesktopGamepad::Stop(const Link& link, const Send& send, Clock::time_point now) {
  if (state_->source == link) state_->CloseSource();
  if (auto* entry = state_->Find(link); entry && !link.host) state_->Request(*entry, "stop", send, now);
}
DesktopGamepad::Status DesktopGamepad::Snapshot(const Link& link) const {
  const auto* entry = state_->Find(link);
  auto status = entry ? entry->status : Status{};
  status.starting = state_->source == link && !status.sending;
  return status;
}
void DesktopGamepad::Tick(const std::vector<Link>& active, const Send& send, const Send& input, Clock::time_point now) {
  auto& state = *state_; if (!state.devices) return;
  std::deque<State::Incoming> incoming;
  { std::lock_guard lock(state.mutex); state.active = active; incoming.swap(state.incoming); }
  const auto contains = [&](const Link& link) { return std::find(active.begin(), active.end(), link) != active.end(); };
  if (state.source && !contains(*state.source)) state.CloseSource();
  if (state.target && !contains(*state.target)) state.CloseTarget();
  std::erase_if(state.entries, [&](const auto& entry) { return !contains(entry.link); });
  for (const auto& link : active) if (!state.Find(link)) {
    State::Entry entry{link}; entry.status.known = link.host; state.entries.push_back(std::move(entry));
  }
  // A stalled UI must release the old virtual controller before consuming new
  // arrivals; packets from the expired run cannot revive held buttons.
  if (state.target && now - state.last_input >= std::chrono::milliseconds(500)) {
    if (auto* entry = state.Find(*state.target)) entry->status.error = "input_timeout";
    state.CloseTarget();
  }
  for (const auto& packet : incoming)
    if (now - packet.received < std::chrono::seconds(5)) state.Dispatch(packet, send, now);
  if (state.source) {
    auto* entry = state.Find(*state.source);
    if (entry && entry->status.sending) {
      const auto report = state.devices->Poll();
      bool failed = !report;
      if (report && (!state.previous || *report != *state.previous || now - state.last_sent >= std::chrono::milliseconds(50))) {
        const auto& r = *report;
        const auto bytes = Packet({{"op", "state"}, {"run", entry->run}, {"seq", ++state.sequence},
            {"buttons", r.buttons}, {"lt", r.left_trigger}, {"rt", r.right_trigger},
            {"axes", {r.left_x, r.left_y, r.right_x, r.right_y}}});
        failed = !input(entry->link, bytes); state.previous = report; state.last_sent = now;
      }
      if (failed) {
        entry->status.error = entry->local_error = report ? "send_failed" : "input_disconnected";
        Stop(entry->link, send, now);
      } else if (now - state.last_rumble > std::chrono::milliseconds(250)) state.devices->Rumble({});
    }
  }
  if (state.target && now - state.last_feedback >= std::chrono::milliseconds(100)) {
    auto* entry = state.Find(*state.target);
    const auto rumble = state.devices->Feedback();
    send(entry->link, Packet({{"op", "rumble"}, {"run", entry->run}, {"large", rumble.large_motor}, {"small", rumble.small_motor}}));
    state.last_feedback = now;
  }
  for (auto& entry : state.entries) if (!entry.link.host) {
    if (entry.awaiting && now - entry.sent >= std::chrono::seconds(5)) {
      entry.awaiting = 0; entry.status.waiting = false; entry.status.known = entry.status.allowed = false;
      entry.status.error = "timeout"; entry.query = now + std::chrono::seconds(10);
      if (state.source == entry.link) state.CloseSource();
    }
    if (!entry.awaiting && now >= entry.query) state.Request(entry, "query", send, now);
  }
}
}  // namespace crossdesk
