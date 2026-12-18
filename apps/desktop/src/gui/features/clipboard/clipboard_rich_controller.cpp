#include "clipboard_controller.h"
#include "runtime/gui_runtime.h"
#include <stream_names.h>

namespace crossdesk {
namespace {
int64_t RichNow() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}
struct ClipboardController::RichSession {
  std::weak_ptr<PeerEventHandler> events;
  std::weak_ptr<int> identity;
  rich_clipboard::Channel channel;
  uint64_t sent_revision = 0, receive_revision = 0, receive_sequence = 0, receive_id = 0;
};

void ClipboardController::ResetLocalRich() {
  last_rich_.clear(); rich_encoded_.reset(); local_rich_ = false;
}
void ClipboardController::StopRich() {
  rich_sessions_.clear(); ResetLocalRich();
  std::lock_guard lock(rich_mutex_); rich_packets_.clear();
}
bool ClipboardController::RichSupported(const std::string& remote) {
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  std::lock_guard lock(policy_mutex_);
  const auto found = peer_policies_.find(remote);
  return events && found != peer_policies_.end() && found->second.events.lock() == events && found->second.rich;
}
std::shared_ptr<int> ClipboardController::RichIdentity(const std::string& remote,
    const std::shared_ptr<PeerEventHandler>& events) {
  std::lock_guard lock(policy_mutex_);
  const auto found = peer_policies_.find(remote);
  return events && found != peer_policies_.end() && found->second.events.lock() == events
      ? found->second.identity : nullptr;
}
bool ClipboardController::SendRichPacket(const std::string& remote,
    const std::shared_ptr<PeerEventHandler>& events, const std::string& packet) {
  if (!events_enabled_.load() || !events || !events->DataAllowed()) return false;
  const auto viewer = owner_.FindRemoteSession(remote);
  if (!viewer) return events == owner_.ControllerEvents(remote) && owner_.IsAuthorizedController(remote) &&
      owner_.SendControllerData(remote, packet.data(), packet.size(), kRichClipboardStream) == 0;
  if (viewer->peer_events_ != events) return false;
  auto callback = events->EnterCallback();
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  return callback && !viewer->closing_ && viewer->peer_ &&
      MiniRtcSendReliableDataFrame(viewer->peer_, packet.data(), packet.size(), kRichClipboardStream) == 0;
}
bool ClipboardController::SendRich(const std::string& remote) {
  if (!local_rich_ || !rich_encoded_ || !CanSend(remote) || !RichSupported(remote)) return false;
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || !events->DataAllowed()) return false;
  const auto identity = RichIdentity(remote, events);
  if (!identity) return false;
  auto found = rich_sessions_.find(remote);
  if (found == rich_sessions_.end() && rich_sessions_.size() >= 8) return false;
  auto& session = rich_sessions_[remote];
  if (!session || session->events.lock() != events || session->identity.lock() != identity) {
    session = std::make_shared<RichSession>(); session->events = events; session->identity = identity;
  }
  if (session->sent_revision == clipboard_revision_) return true;
  const auto send = [&](const std::string& packet) { return SendRichPacket(remote, events, packet); };
  session->channel.Start(rich_encoded_, RichNow(), send);
  session->sent_revision = clipboard_revision_.load();
  return true;
}
void ClipboardController::ReceiveRich(const char* data, size_t size,
    const std::string& remote, PeerEventHandler* source) {
  if (!events_enabled_.load() || owner_.unattended_host_ || !data || !rich_clipboard::IsFrame(std::string_view(data, size))) return;
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != source || !events->DataAllowed() || (!viewer && !owner_.IsAuthorizedController(remote))) return;
  const auto identity = RichIdentity(remote, events);
  if (!identity) return;
  {
    std::lock_guard lock(rich_mutex_);
    if (!events_enabled_.load() || rich_packets_.size() >= 64) return;
    size_t count = 0;
    for (const auto& packet : rich_packets_) if (packet.remote == remote) ++count;
    if (count >= 12) return;  // One data window plus ACKs, bounded per peer.
    rich_packets_.push_back({remote, std::string(data, size), events, identity});
  }
  WakeProgress(true);
}
void ClipboardController::PumpRich() {
#ifndef __OHOS__
  using namespace rich_clipboard;
  const auto now = RichNow();
  std::deque<RichPacket> packets;
  { std::lock_guard lock(rich_mutex_); packets.swap(rich_packets_); }
  for (const auto& packet : packets) {
    const auto viewer = owner_.FindRemoteSession(packet.remote);
    const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(packet.remote);
    if (!events || events != packet.events.lock() || !events->DataAllowed() ||
        (!viewer && !owner_.IsAuthorizedController(packet.remote))) continue;
    const auto identity = RichIdentity(packet.remote, events);
    if (!identity || identity != packet.identity.lock()) continue;
    const auto found = rich_sessions_.find(packet.remote);
    if (found == rich_sessions_.end() && rich_sessions_.size() >= 8) continue;
    auto& session = rich_sessions_[packet.remote];
    if (!session || session->events.lock() != events || session->identity.lock() != identity) {
      session = std::make_shared<RichSession>(); session->events = events; session->identity = identity;
    }
    const auto send = [&](const std::string& bytes) { return SendRichPacket(packet.remote, events, bytes); };
    const auto kind = Kind(Read32(packet.bytes.data() + 4));
    const auto id = FrameId(packet.bytes);
    if (kind == Kind::Data && !Read32(packet.bytes.data() + 20) && id > session->receive_id) {
      session->receive_id = id;
      session->receive_revision = clipboard_revision_.load();
      session->receive_sequence = Clipboard::ChangeCount();
    }
    const bool allowed = CanReceive(packet.remote) &&
        session->receive_revision == clipboard_revision_ &&
        session->receive_sequence == Clipboard::ChangeCount();
    auto bundle = session->channel.Receive(packet.bytes, now, allowed, send);
    if (!bundle || !allowed) continue;
    // Backends without an OS sequence counter still need a final local sample.
    HandleLocalUpdate();
    if (!CanApplyRemote(packet.remote) || session->receive_revision != clipboard_revision_ ||
        session->receive_sequence != Clipboard::ChangeCount()) continue;
    // The snapshot belongs to this exact authenticated connection, and neither
    // another peer nor the local user replaced the clipboard during assembly.
    if (!Clipboard::SetRich(*bundle)) continue;
    ClearFileOffer();
    ++clipboard_revision_;
    sampled_change_ = Clipboard::ChangeCount();
    last_rich_ = std::move(*bundle); local_rich_ = false; rich_encoded_.reset();
    std::sort(last_rich_.begin(), last_rich_.end(), [](const Item& a, const Item& b) { return a.format < b.format; });
    last_text_.clear();
    for (const auto& item : last_rich_) if (item.format == Format::Text) last_text_ = item.bytes;
    local_text_ = local_files_ = false; last_files_.clear();
    deferred_local_session_.reset(); deferred_file_session_.reset();
    SendLocalFiles(true);
  }
  for (auto it = rich_sessions_.begin(); it != rich_sessions_.end();) {
    const auto viewer = owner_.FindRemoteSession(it->first);
    const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(it->first);
    auto& session = *it->second;
    if (!events || session.events.lock() != events || !events->DataAllowed() ||
        session.identity.expired() || session.identity.lock() != RichIdentity(it->first, events) ||
        (!viewer && !owner_.IsAuthorizedController(it->first))) { it = rich_sessions_.erase(it); continue; }
    const auto send = [&](const std::string& bytes) { return SendRichPacket(it->first, events, bytes); };
    if (!CanReceive(it->first)) session.channel.CancelReceive();
    if (!local_rich_ || session.sent_revision != clipboard_revision_ || !CanSend(it->first)) session.channel.CancelSend(send);
    session.channel.Pump(now, send);
    ++it;
  }
#endif
}
}  // namespace crossdesk
