#include "runtime/desktop_microphone.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <deque>
#include <mutex>
#include <optional>

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::string_view magic = "CDMC1";
std::string Packet(Json value) { return std::string(magic) + value.dump(); }
}
struct DesktopMicrophone::State {
  struct Entry {
    Link link;
    Status status;
    uint32_t output = 0;
    uint64_t last = 0, awaiting = 0;
    std::string reply, operation, local_error;
    Clock::time_point sent{}, query{};
  };
  struct Incoming { Link link; std::string bytes; Clock::time_point received; };
  std::unique_ptr<MicrophoneDevices> devices;
  std::vector<Entry> entries;
  std::optional<Link> capture, playback;
  Clock::time_point last_audio{}, last_capture{};
  uint64_t next = 0;
  std::mutex mutex;
  std::vector<Link> active;
  std::optional<Link> audio_owner;  // Protected by mutex for decoder callbacks.
  std::deque<Incoming> control, audio;
  Entry* Find(const Link& link) {
    for (auto& entry : entries) if (entry.link == link) return &entry;
    return nullptr;
  }
  void StopCapture() {
    if (devices) devices->StopCapture();
    if (capture) if (auto* entry = Find(*capture)) entry->status.sending = false;
    capture.reset();
  }
  void StopPlayback() {
    if (devices) devices->StopPlayback();
    if (playback) if (auto* entry = Find(*playback)) entry->status.receiving = false;
    playback.reset();
    std::lock_guard lock(mutex);
    audio_owner.reset(); audio.clear();
  }
  bool Request(Entry& entry, std::string operation, const Send& send, Clock::time_point now) {
    if (!++next) ++next;
    entry.awaiting = next;
    entry.operation = std::move(operation);
    entry.status.waiting = true;
    entry.sent = now;
    entry.query = now + std::chrono::seconds(2);
    if (send(entry.link, Packet({{"id", next}, {"op", entry.operation}}))) return true;
    entry.awaiting = 0; entry.status.waiting = false;
    entry.status.error = "send_failed";
    return false;
  }
  void Dispatch(const Incoming& incoming, const Send& send, Clock::time_point now) {
    auto* entry = Find(incoming.link);
    if (!entry) return;
    const auto p = Json::parse(incoming.bytes.begin() + magic.size(), incoming.bytes.end(), nullptr, false);
    if (!p.is_object() || !p.contains("id") || !p["id"].is_number_unsigned()) return;
    const auto id = p["id"].get<uint64_t>();
    if (!id) return;
    if (!entry->link.host) {
      if (id != entry->awaiting || !p.contains("available") || !p["available"].is_boolean() ||
          !p.contains("allowed") || !p["allowed"].is_boolean() || !p.contains("receiving") ||
          !p["receiving"].is_boolean() || !p.contains("error") || !p["error"].is_string() ||
          p["error"].get_ref<const std::string&>().size() > 128) return;
      entry->status.known = true;
      entry->status.available = p["available"].get<bool>();
      entry->status.allowed = p["allowed"].get<bool>();
      entry->status.receiving = p["receiving"].get<bool>();
      entry->status.error = entry->local_error.empty()
          ? p["error"].get<std::string>() : entry->local_error;
      entry->status.waiting = false; entry->awaiting = 0;
      if (capture == entry->link) {
        const bool was_sending = entry->status.sending;
        entry->status.sending = entry->status.allowed && entry->status.receiving && entry->status.error.empty();
        if (entry->status.sending && !was_sending) last_capture = now;
        if (!entry->status.sending) StopCapture();
      }
      return;
    }
    if (id <= entry->last) {
      if (id == entry->last && !entry->reply.empty()) send(entry->link, entry->reply);
      return;
    }
    if (!p.contains("op") || !p["op"].is_string()) return;
    const auto op = p["op"].get<std::string>();
    if (op != "query" && op != "start" && op != "stop") return;
    entry->last = id;
    entry->status.available = !devices->CableOutputs().empty();
    if (op != "query") {
      entry->status.error.clear();
      if (op == "stop") {
        if (playback == entry->link) StopPlayback();
      } else if (!entry->status.allowed) entry->status.error = "permission_required";
      else if (!entry->status.available) entry->status.error = "cable_unavailable";
      else if (playback && playback != entry->link) entry->status.error = "busy";
      else if (playback != entry->link) {
        if (devices->Play(entry->output)) {
          playback = entry->link;
          entry->status.receiving = true;
          last_audio = now;
          std::lock_guard lock(mutex);
          audio_owner = entry->link;
        } else entry->status.error = "output_failed";
      }
    }
    entry->reply = Packet({{"id", id}, {"available", entry->status.available},
        {"allowed", entry->status.allowed}, {"receiving", entry->status.receiving}, {"error", entry->status.error}});
    send(entry->link, entry->reply);
  }
};

DesktopMicrophone::DesktopMicrophone(std::unique_ptr<MicrophoneDevices> devices)
    : state_(std::make_unique<State>()) { state_->devices = std::move(devices); }
DesktopMicrophone::~DesktopMicrophone() { Shutdown(); }
void DesktopMicrophone::Shutdown() {
  {
    std::lock_guard lock(state_->mutex);
    state_->active.clear(); state_->control.clear(); state_->audio.clear();
  }
  state_->StopCapture(); state_->StopPlayback(); state_->devices.reset();
  state_->entries.clear();
}
bool DesktopMicrophone::IsFrame(const char* data, size_t size) {
  return data && size >= magic.size() && size <= 2048 && std::string_view(data, magic.size()) == magic;
}
void DesktopMicrophone::Receive(const Link& link, const char* data, size_t size, Clock::time_point now) {
  if (!IsFrame(data, size)) return;
  std::lock_guard lock(state_->mutex);
  if (state_->control.size() >= 64 || std::find(state_->active.begin(), state_->active.end(), link) == state_->active.end()) return;
  state_->control.push_back({link, std::string(data, size), now});
}
void DesktopMicrophone::ReceivePcm(const Link& link, const char* data, size_t size, Clock::time_point now) {
  if (!link.host || !data || !size || size > 9600 || (size & 1)) return;
  std::lock_guard lock(state_->mutex);
  if (state_->audio_owner != link || std::find(state_->active.begin(), state_->active.end(), link) == state_->active.end()) return;
  if (state_->audio.size() >= 16) state_->audio.pop_front();
  state_->audio.push_back({link, std::string(data, size), now});
}
std::vector<MicrophoneDevices::Device> DesktopMicrophone::Inputs() { return state_->devices ? state_->devices->Inputs() : std::vector<MicrophoneDevices::Device>{}; }
std::vector<MicrophoneDevices::Device> DesktopMicrophone::Outputs() { return state_->devices ? state_->devices->CableOutputs() : std::vector<MicrophoneDevices::Device>{}; }
bool DesktopMicrophone::Grant(const Link& link, bool allowed, uint32_t output) {
  auto& state = *state_;
  auto* entry = state.Find(link);
  if (!entry || !link.host) return false;
  if (allowed) {
    const auto devices = Outputs();
    if (std::none_of(devices.begin(), devices.end(), [&](const auto& item) { return item.id == output; })) return false;
  }
  if (state.playback == link && (!allowed || entry->output != output)) state.StopPlayback();
  entry->output = output;
  entry->status.allowed = allowed;
  entry->status.error.clear();
  return true;
}
bool DesktopMicrophone::Start(const Link& link, uint32_t input, const Send& send, Clock::time_point now) {
  auto& state = *state_;
  auto* entry = state.Find(link);
  if (!entry || link.host || entry->awaiting || !entry->status.known || !entry->status.allowed ||
      !entry->status.available || state.capture) return false;
  entry->status.error.clear();
  entry->local_error.clear();
  if (!state.devices->Capture(input)) { entry->status.error = "capture_failed"; return false; }
  state.capture = link;
  if (state.Request(*entry, "start", send, now)) return true;
  state.StopCapture(); return false;
}
void DesktopMicrophone::Stop(const Link& link, const Send& send, Clock::time_point now) {
  auto& state = *state_;
  if (state.capture == link) state.StopCapture();
  auto* entry = state.Find(link);
  if (entry && !link.host) state.Request(*entry, "stop", send, now);
}
DesktopMicrophone::Status DesktopMicrophone::Snapshot(const Link& link) const {
  const auto* entry = state_->Find(link);
  auto status = entry ? entry->status : Status{};
  status.starting = state_->capture == link && !status.sending;
  return status;
}
void DesktopMicrophone::Tick(const std::vector<Link>& active, const Send& send, const Send& send_audio, Clock::time_point now) {
  auto& state = *state_;
  if (!state.devices) return;
  std::deque<State::Incoming> control, audio;
  {
    std::lock_guard lock(state.mutex);
    state.active = active;
    control.swap(state.control); audio.swap(state.audio);
  }
  const auto contains = [&](const Link& link) { return std::find(active.begin(), active.end(), link) != active.end(); };
  if (state.capture && !contains(*state.capture)) state.StopCapture();
  if (state.playback && !contains(*state.playback)) state.StopPlayback();
  std::erase_if(state.entries, [&](const auto& entry) { return !contains(entry.link); });
  for (const auto& link : active) if (!state.Find(link)) {
    State::Entry entry{link}; entry.status.known = link.host;
    state.entries.push_back(std::move(entry));
  }
  for (const auto& packet : control)
    if (now - packet.received < std::chrono::seconds(5)) state.Dispatch(packet, send, now);
  for (const auto& packet : audio) {
    if (state.playback != packet.link || now - packet.received > std::chrono::milliseconds(100)) continue;
    auto* entry = state.Find(packet.link);
    if (!entry || !entry->status.allowed || !entry->status.receiving) continue;
    if (!state.devices->Push(packet.bytes.data(), packet.bytes.size())) {
      entry->status.error = "output_failed";
      state.StopPlayback();
    } else state.last_audio = now;
  }
  if (state.playback && now - state.last_audio >= std::chrono::seconds(5)) {
    if (auto* entry = state.Find(*state.playback)) entry->status.error = "audio_timeout";
    state.StopPlayback();
  }
  if (state.capture) {
    auto* entry = state.Find(*state.capture);
    if (entry && entry->status.sending) {
      std::array<char, 960> pcm;
      for (int i = 0; i < 8; ++i) {
        if (state.devices->Read(pcm.data(), pcm.size()) != pcm.size()) break;
        state.last_capture = now;
        if (!send_audio(*state.capture, std::string_view(pcm.data(), pcm.size()))) {
          entry->status.error = entry->local_error = "audio_send_failed";
          Stop(entry->link, send, now); break;
        }
      }
      // Silence still produces PCM. A missing stream means the device stalled
      // or was unplugged, and must not leave recording marked as active.
      if (state.capture && now - state.last_capture >= std::chrono::seconds(5)) {
        entry->status.error = entry->local_error = "capture_timeout";
        Stop(entry->link, send, now);
      }
    }
  }
  for (auto& entry : state.entries) {
    if (entry.link.host) continue;
    if (entry.awaiting && now - entry.sent >= std::chrono::seconds(10)) {
      entry.awaiting = 0; entry.status.waiting = false;
      entry.status.known = entry.status.allowed = false;
      entry.status.error = "timeout";
      entry.query = now + std::chrono::seconds(10);
      if (state.capture == entry.link) state.StopCapture();
    }
    if (!entry.awaiting && now >= entry.query) state.Request(entry, "query", send, now);
  }
}
}  // namespace crossdesk
