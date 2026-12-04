#include "clipboard_controller.h"

#include <SDL3/SDL_events.h>
#include "runtime/gui_runtime.h"

namespace crossdesk {

std::string ClipboardController::PolicyKey(const std::string& remote) {
  if (const auto viewer = owner_.FindRemoteSession(remote))
    return viewer->device_preference_key_;
  const auto events = owner_.ControllerEvents(remote);
  return nlohmann::json::array({events && events->IsDirect() ? "lan-controller" : "controller",
      owner_.config_center_->GetSignalServerHost(),
      events ? events->WireId(remote) : remote}).dump();
}

ClipboardPolicy ClipboardController::LocalPolicy(const std::string& remote) {
  return owner_.config_center_->GetClipboardPolicy(PolicyKey(remote));
}

ClipboardPolicy ClipboardController::EffectivePolicy(const std::string& remote) {
  const auto local = LocalPolicy(remote);
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  std::lock_guard lock(policy_mutex_);
  const auto found = peer_policies_.find(remote);
  return found != peer_policies_.end() && found->second.events.lock() == events
      ? EffectiveClipboardPolicy(local, found->second.policy) : local;
}

bool ClipboardController::SelectedPeer(const std::string& remote) {
  if (!events_enabled_.load() || owner_.unattended_host_) return false;
  if (const auto viewer = owner_.FindRemoteSession(remote))
    return !viewer->closing_ && viewer->stream_window_open_ && viewer->last_focused_stream_ &&
        viewer->peer_events_ && viewer->peer_events_->DataAllowed();
  const auto events = owner_.ControllerEvents(remote);
  return owner_.IsAuthorizedController(remote) && events && events->DataAllowed();
}

bool ClipboardController::CanSend(const std::string& remote, bool selected) {
  return (!selected || SelectedPeer(remote)) && EffectivePolicy(remote).send;
}

bool ClipboardController::CanReceive(const std::string& remote, bool selected) {
  return (!selected || SelectedPeer(remote)) && EffectivePolicy(remote).receive;
}

bool ClipboardController::SetLocalPolicy(const std::string& remote, ClipboardPolicy policy) {
  const auto key = PolicyKey(remote);
  if (owner_.config_center_->SetClipboardPolicy(key, policy) != 0) return false;
  std::vector<std::string> peers;
  {
    std::lock_guard lock(policy_mutex_);
    for (const auto& [id, entry] : peer_policies_) if (entry.supported) peers.push_back(id);
  }
  for (const auto& id : peers) if (PolicyKey(id) == key) SendPolicy(id);
  EnforceFilePolicy();
  HandleLocalUpdate();
  return true;
}

void ClipboardController::SetPolicySupport(const std::string& remote,
                                         PeerEventHandler* source, bool supported) {
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events_enabled_.load() || !events || events.get() != source || !events->DataAllowed()) return;
  bool changed = false;
  {
    std::lock_guard lock(policy_mutex_);
    auto& entry = peer_policies_[remote];
    changed = entry.events.lock() != events || entry.supported != supported;
    if (entry.events.lock() != events) entry = PeerPolicy{events, {}, supported};
    else entry.supported = supported;
  }
  if (changed && supported) SendPolicy(remote);
}

bool ClipboardController::SendPolicy(const std::string& remote) {
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || !events->DataAllowed()) return false;
  auto packet = ClipboardPolicyJson(LocalPolicy(remote));
  packet["version"] = 1;
#ifndef __OHOS__
  packet["rich_version"] = rich_clipboard::kVersion;
  packet["file_tree_version"] = 1;
  packet["file_manifest_version"] = 1;
#endif
  const auto message = packet.dump();
  if (!viewer) return owner_.IsAuthorizedController(remote) &&
      owner_.SendControllerData(remote, message.data(), message.size(), kClipboardPolicyStream) == 0;
  auto callback = events->EnterCallback();
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  return callback && !viewer->closing_ && viewer->peer_ &&
      MiniRtcSendReliableDataFrame(viewer->peer_, message.data(), message.size(), kClipboardPolicyStream) == 0;
}

void ClipboardController::ReceivePolicy(const char* data, size_t size,
                                       const std::string& remote, PeerEventHandler* source) {
  if (!events_enabled_.load() || !data || !size || size > 256 || owner_.unattended_host_) return;
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != source || !events->DataAllowed() ||
      (!viewer && !owner_.IsAuthorizedController(remote))) return;
  const auto message = nlohmann::json::parse(data, data + size, nullptr, false);
  const auto policy = ReadClipboardPolicy(message);
  if (!policy || !message.contains("version") || message["version"] != 1) return;
  {
    std::lock_guard lock(policy_mutex_);
    auto& entry = peer_policies_[remote];
    if (entry.events.lock() != events) entry = PeerPolicy{events, {}, false};
    entry.policy = *policy;
    entry.rich = message.value("rich_version", nlohmann::json{}) == rich_clipboard::kVersion;
    entry.file_tree = message.value("file_tree_version", nlohmann::json{}) == 1;
    entry.file_manifest = entry.file_tree && message.value("file_manifest_version", nlohmann::json{}) == 1;
  }
  WakeProgress(true);
}

void ClipboardController::WakeProgress(bool finished) {
  if (!events_enabled_.load() || !event_type_) return;
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  auto previous = progress_wake_ms_.load();
  if (!finished && (now - previous < 100 || !progress_wake_ms_.compare_exchange_strong(previous, now))) return;
  if (finished) progress_wake_ms_.store(now);
  SDL_Event event{};
  event.type = event_type_;
  SDL_PushEvent(&event);
}

}  // namespace crossdesk
