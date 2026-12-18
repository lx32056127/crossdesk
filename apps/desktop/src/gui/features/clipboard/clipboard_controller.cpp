#include "features/clipboard/clipboard_controller.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>

#include <cstring>
#include <shared_mutex>
#include <utility>

#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "web_clipboard_protocol.h"
#include "clipboard.h"
#ifdef _WIN32
#include "platform/windows/clipboard_rich_formats.h"
#endif

namespace crossdesk {
namespace {

// Keep a reliable clipboard message within MiniRTC/KCP's single-message
// fragmentation window (MTU is configured to 1200 bytes).
constexpr size_t kMaxClipboardTextBytes = 128 * 1024;

bool ConnectedViewer(const gui_detail::RemoteSession& session) {
  return !session.closing_ && session.peer_ &&
         session.connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
}

} // namespace

struct ClipboardController::WebSession {
  std::weak_ptr<PeerEventHandler> events;
  web_clipboard::Assembler assembler;
  std::atomic<bool> ready{false};
};

ClipboardController::ClipboardController(GuiRuntime &owner) : owner_(owner) {}
ClipboardController::~ClipboardController() { Shutdown(); }

void ClipboardController::SetEventType(uint32_t event_type) {
  event_type_ = event_type;
}

uint32_t ClipboardController::event_type() const { return event_type_; }

void ClipboardController::Initialize() {
  sampled_change_.reset();
  next_poll_ = {};
  last_text_.clear(); local_text_ = false; text_sent_revisions_.clear();
  ResetLocalRich();
  deferred_local_session_.reset();
  last_files_.clear();
  local_files_ = false;
  deferred_file_session_.reset();

  events_enabled_.store(true, std::memory_order_release);
}

void ClipboardController::Shutdown() {
  events_enabled_.store(false, std::memory_order_release);
  StopFiles();
  StopRich();
  { std::lock_guard lock(policy_mutex_); peer_policies_.clear(); }
  deferred_local_session_.reset();
  {
    std::lock_guard lock(web_sessions_mutex_);
    web_sessions_.clear();
  }
  std::lock_guard<std::mutex> lock(pending_mutex_);
  pending_remote_text_.reset();
  pending_complete_ = {};
  pending_allowed_ = {};
  pending_reads_.clear();
}

bool ClipboardController::WebSessionActive(
    const std::string& remote_id, const std::shared_ptr<WebSession>& session) {
  if (!session || !events_enabled_.load(std::memory_order_acquire) ||
      !owner_.IsAuthorizedController(remote_id)) return false;
  const auto events = session->events.lock();
  if (!events || events != owner_.ControllerEvents(remote_id) ||
      !events->DataAllowed()) return false;
  std::lock_guard lock(web_sessions_mutex_);
  const auto found = web_sessions_.find(remote_id);
  return found != web_sessions_.end() && found->second == session;
}

void ClipboardController::ForgetWeb(const std::string& remote_id) {
  { std::lock_guard lock(web_sessions_mutex_); web_sessions_.erase(remote_id); }
  { std::lock_guard lock(policy_mutex_); peer_policies_.erase(remote_id); }
}

void ClipboardController::ReceiveWeb(const char* data, size_t size,
                                      const std::string& remote_id,
                                      PeerEventHandler* source) {
  namespace clip = web_clipboard;
  if (!events_enabled_.load(std::memory_order_acquire) || owner_.unattended_host_ ||
      !owner_.IsAuthorizedController(remote_id) || !data ||
      size < clip::kHeaderBytes || size > clip::kHeaderBytes + clip::kChunkBytes)
    return;
  const auto events = owner_.ControllerEvents(remote_id);
  if (!events || events.get() != source || !events->DataAllowed()) return;
  const auto kind = clip::Read32(data), request = clip::Read32(data + 4);
  const bool hello = kind == clip::kHello && !request && size == clip::kHeaderBytes &&
                     clip::Read32(data + 8) == clip::kVersion && !clip::Read32(data + 12);
  std::shared_ptr<WebSession> session;
  std::string message;
  {
    std::lock_guard lock(web_sessions_mutex_);
    if (!events_enabled_.load(std::memory_order_relaxed)) return;
    auto found = web_sessions_.find(remote_id);
    if (hello) {
      // A new application handshake also invalidates unfinished writes from
      // an earlier channel on the same controller connection.
      session = std::make_shared<WebSession>();
      session->events = events;
      web_sessions_[remote_id] = session;
    } else {
      if (found == web_sessions_.end() || found->second->events.lock() != events) return;
      session = found->second;
    }
    if (!hello && kind != clip::kRead && kind != clip::kClear) {
      if (!session->ready.load(std::memory_order_acquire) ||
          kind != clip::kText || !request) return;
      message = session->assembler.Receive(std::string_view(data, size));
    }
  }
  if (hello) {
    if (!WebSessionActive(remote_id, session)) return;
    const auto ready = clip::Frame(clip::kReady, 0, clip::kVersion);
    if (owner_.SendControllerData(remote_id, ready.data(), ready.size(),
                                  clip::kStream) == 0)
      session->ready.store(true, std::memory_order_release);
    return;
  }
  if ((kind == clip::kRead || kind == clip::kClear) &&
      (!session->ready.load(std::memory_order_acquire) || !request ||
       size != clip::kHeaderBytes)) return;
  if ((kind == clip::kRead && !CanSend(remote_id)) ||
      (kind != clip::kRead && !CanReceive(remote_id))) {
    const auto rejected = clip::Frame(clip::kRejected, request);
    owner_.SendControllerData(remote_id, rejected.data(), rejected.size(), clip::kStream);
    return;
  }
  if (kind == clip::kRead) {
    const auto send = [this, remote_id, session](const std::string& frame) {
      return WebSessionActive(remote_id, session) && CanSend(remote_id) &&
          owner_.SendControllerData(remote_id, frame.data(), frame.size(), clip::kStream) == 0;
    };
    if (!QueueRead([send, request](std::optional<std::string> text) {
      if (!text) send(clip::Frame(clip::kRejected, request));
      else if (text->empty()) send(clip::Frame(clip::kEmpty, request));
      else if (!clip::SendText(*text, request, 16 * 1024, send))
        send(clip::Frame(clip::kRejected, request));
    })) send(clip::Frame(clip::kRejected, request));
    return;
  }
  if (kind == clip::kClear) message = clip::Frame(clip::kText, request);
  if (message.empty()) return;
  const std::weak_ptr<WebSession> weak = session;
  auto allowed = [this, remote_id, weak] {
    return WebSessionActive(remote_id, weak.lock()) && CanReceive(remote_id);
  };
  auto complete = [this, remote_id, request, allowed](bool applied) {
    if (!allowed()) return;
    const auto ack = clip::Frame(applied ? clip::kApplied : clip::kRejected, request);
    owner_.SendControllerData(remote_id, ack.data(), ack.size(), clip::kStream);
  };
  QueueRemoteText(message.data() + clip::kHeaderBytes,
                 message.size() - clip::kHeaderBytes, {},
                 std::move(complete), std::move(allowed));
}

int ClipboardController::SendToController(const std::string& remote_id,
                                          const std::string& text) {
  if (!CanSend(remote_id)) return 0;
  std::shared_ptr<WebSession> session;
  {
    std::lock_guard lock(web_sessions_mutex_);
    const auto found = web_sessions_.find(remote_id);
    if (found != web_sessions_.end()) session = found->second;
  }
  if (!session) return owner_.SendControllerData(
      remote_id, text.data(), text.size(), owner_.clipboard_label_.c_str());
  if (!session->ready.load(std::memory_order_acquire)) return 0;
  // Framing belongs to CrossDesk. Keep each complete packet within 16 KiB.
  return web_clipboard::SendText(text, 0, 16 * 1024,
      [this, &remote_id, &session](const std::string& frame) {
        return WebSessionActive(remote_id, session) &&
               owner_.SendControllerData(remote_id, frame.data(), frame.size(),
                                        web_clipboard::kStream) == 0;
      }) ? 0 : -1;
}

void ClipboardController::QueueRemoteText(const char* data, size_t size,
                                          const std::string& remote_id,
                                          std::function<void(bool)> complete,
                                          std::function<bool()> allowed) {
  if (!events_enabled_.load(std::memory_order_acquire)) {
    return;
  }
  if (!data || (size == 0 && !complete)) {
    return;
  }
  if (size > kMaxClipboardTextBytes) {
    LOG_WARN("Ignore oversized remote clipboard text: {} bytes", size);
    return;
  }
  if (std::memchr(data, '\0', size) != nullptr) {
    LOG_WARN("Ignore remote clipboard text containing an embedded NUL byte");
    return;
  }

  const auto session =
      remote_id.empty() ? nullptr : owner_.FindRemoteSession(remote_id);
  if (!remote_id.empty() && (!session || !CanReceive(remote_id)))
    return;
  std::function<void(bool)> superseded;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    if (!events_enabled_.load(std::memory_order_relaxed)) {
      return;
    }
    // Only the newest clipboard value matters. Replacing it also bounds the
    // amount of memory a busy or malicious peer can queue.
    pending_remote_text_ = std::string(data, size);
    pending_remote_id_ = remote_id;
    pending_session_ = session;
    superseded = std::move(pending_complete_);
    pending_complete_ = std::move(complete);
    pending_allowed_ = std::move(allowed);
  }
  if (superseded) superseded(false);

  SDL_Event event{};
  event.type = event_type_;
  if (event_type_ != 0 && !SDL_PushEvent(&event)) {
    // MainLoop also drains the pending value after its wait timeout.
    LOG_WARN("Failed to wake SDL loop for remote clipboard text: {}",
             SDL_GetError());
  }
}

bool ClipboardController::QueueRead(std::function<void(std::optional<std::string>)> complete) {
  {
    std::lock_guard lock(pending_mutex_);
    if (!events_enabled_.load() || pending_reads_.size() >= 32) return false;
    pending_reads_.push_back(std::move(complete));
  }
  SDL_Event event{};
  event.type = event_type_;
  if (event_type_) SDL_PushEvent(&event);
  return true;
}

void ClipboardController::ApplyPendingRemoteText() {
  if (!events_enabled_.load(std::memory_order_acquire)) {
    return;
  }
  EnforceFilePolicy();
  ApplyPendingWrite();
  ApplyPendingFiles();
  PumpRich();
  std::deque<std::function<void(std::optional<std::string>)>> reads;
  {
    std::lock_guard lock(pending_mutex_);
    reads.swap(pending_reads_);
  }
  if (!reads.empty()) {
    char* value = SDL_GetClipboardText();
    const std::optional<std::string> text = value ? std::optional<std::string>{value} : std::nullopt;
    SDL_free(value);
    for (auto& complete : reads) complete(text);
  }
}

void ClipboardController::ApplyPendingWrite() {
  std::optional<std::string> pending_text;
  std::string source_id;
  std::weak_ptr<gui_detail::RemoteSession> source_session;
  std::function<void(bool)> complete;
  std::function<bool()> allowed;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    pending_text.swap(pending_remote_text_);
    source_id.swap(pending_remote_id_);
    source_session.swap(pending_session_);
    complete.swap(pending_complete_);
    allowed.swap(pending_allowed_);
  }
  if (!source_id.empty()) {
    auto props = owner_.FindRemoteSession(source_id);
    if (!props || props != source_session.lock() ||
        !CanApplyRemote(source_id)) {
      if (complete) complete(false);
      return;
    }
  }
  if (!pending_text || (allowed && !allowed())) {
    if (complete) complete(false);
    return;
  }

  // Always apply remote writes: the local OS clipboard may have changed since
  // the last poll, even when the received text still matches last_text_.
  const bool written = SetLocalTextWithoutSync(std::move(*pending_text));
  if (complete) complete(written);
}

bool ClipboardController::SetLocalTextWithoutSync(std::string text) {
  ClearFileOffer();
  if (!SDL_SetClipboardText(text.c_str())) {
    LOG_ERROR("Failed to write clipboard text: {}", SDL_GetError());
    return false;
  }

  // Record the write before SDL delivers its clipboard update event.
  last_text_ = std::move(text);
  ResetLocalRich();
  if (rich_clipboard::ValidItem({rich_clipboard::Format::Text, last_text_}))
    last_rich_.push_back({rich_clipboard::Format::Text, last_text_});
  local_text_ = false;
#ifndef __OHOS__
  // Remember our own OS write so a subsequent local copy of identical text
  // is still a new revision, while our delayed SDL event cannot echo it back.
  sampled_change_ = Clipboard::ChangeCount();
#endif
  ++clipboard_revision_;
  last_files_.clear(); local_files_ = false;
  deferred_file_session_.reset();
  SendLocalFiles(true);
  deferred_local_session_.reset();
  return true;
}

bool ClipboardController::HasLocalRecipient() {
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, session] : owner_.remote_sessions_) {
      if (!session || !ConnectedViewer(*session)) continue;
      // A file offer can still be pasted after focus or control moves away.
      if (local_files_ || file_offer_ ||
          (session->stream_window_open_ && session->last_focused_stream_)) return true;
    }
  }
  for (const auto& id : owner_.ConnectedControllers())
    if (owner_.IsAuthorizedController(id)) return true;
  return false;
}

bool ClipboardController::DeferLocalImage() {
#ifdef _WIN32
  if (!sampled_change_ || !windows_clipboard::ShouldDeferImageRead(
          *sampled_change_, owner_.focus_on_stream_window_)) return false;
  // A host must still serve its authorized controllers while another app is active.
  for (const auto& id : owner_.ConnectedControllers())
    if (owner_.IsAuthorizedController(id)) return false;
  return true;
#else
  return false;
#endif
}

// UI thread only. A queued write must not replace a local screenshot that we
// deliberately left unread, even if its first packet arrived after the copy.
bool ClipboardController::CanApplyRemote(const std::string& remote) {
  if (!CanReceive(remote)) return false;
#ifdef _WIN32
  if (sampled_change_ && windows_clipboard::PendingImage(*sampled_change_)) return false;
#endif
  return true;
}

void ClipboardController::DiscardLocalCopy() {
  last_files_.clear();
  last_text_.clear();
  ResetLocalRich();
  local_text_ = false;
  local_files_ = false;
  deferred_file_session_.reset();
  deferred_local_session_.reset();
  SendLocalFiles(true);
}

void ClipboardController::HandleLocalUpdate(LocalUpdate update) {
  if (!events_enabled_.load(std::memory_order_acquire)) return;
  if (!HasLocalRecipient()) {
    if (sampled_change_) {
      sampled_change_.reset();
      DiscardLocalCopy();
    }
    next_poll_ = {};
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (update == LocalUpdate::Poll && now < next_poll_) return;
  uint64_t change = 0;
#ifndef __OHOS__
  change = Clipboard::ChangeCount();
#endif
  // SDL notifications and focus changes bypass the fallback delay. Backends
  // without a sequence number only resample occasionally for missed events.
  const auto poll_interval = change ? std::chrono::milliseconds(250) : std::chrono::seconds(2);
  next_poll_ = now + poll_interval;
  if (change && sampled_change_ == change) {
    if (local_files_) SendLocalFiles(false);
    else SendDeferredLocalText();
    return;
  }
  const bool baseline = !sampled_change_;
#ifndef __OHOS__
  if (file_offer_) {
    if (Clipboard::OwnsFileOffer(file_offer_->offer)) {
      sampled_change_ = change;
      return;
    }
    ClearFileOffer();
    ++clipboard_revision_;
  }
#ifdef _WIN32
  // The baseline is never sent. A nonzero Windows sequence is sufficient.
  if (baseline && change) { sampled_change_ = change; return; }
#endif
  if (DeferLocalImage()) {
    // Cancel the previous offer, but leave sampled_change_ untouched. Stream
    // focus triggers an immediate check and reads only the latest copy.
    if (local_files_ || local_text_ || local_rich_) {
      ++clipboard_revision_;
      DiscardLocalCopy();
    }
    return;
  }
  auto snapshot = Clipboard::GetFiles();
  if (!snapshot) return;
  auto files = std::move(*snapshot);
  if (!files.empty()) {
    const bool changed = files != last_files_ || change != sampled_change_ ||
        (change == 0 && update == LocalUpdate::ExternalChange);
    sampled_change_ = change;
    if (changed) {
      if (!baseline) ++clipboard_revision_;
      last_files_ = std::move(files); last_text_.clear(); local_files_ = !baseline;
      ResetLocalRich(); local_text_ = false;
      deferred_local_session_.reset(); deferred_file_session_.reset();
    }
    if (!baseline) SendLocalFiles(changed);
    return;
  }
#endif
  if (!last_files_.empty()) {
    ++clipboard_revision_;
    last_files_.clear(); local_files_ = false; deferred_file_session_.reset();
    SendLocalFiles(true);
  }
#ifndef __OHOS__
  auto rich = Clipboard::GetRich();
  if (!rich || (change && Clipboard::ChangeCount() != change)) return;
  const bool new_copy = change && sampled_change_ != change;
  sampled_change_ = change;
  if (*rich == last_rich_ && !new_copy) { SendDeferredLocalText(); return; }
  last_rich_ = std::move(*rich);
  local_rich_ = !baseline && !last_rich_.empty();
  rich_encoded_ = local_rich_ ? std::make_shared<const std::string>(rich_clipboard::Encode(last_rich_)) : nullptr;
  if (rich_encoded_ && rich_encoded_->empty()) { rich_encoded_.reset(); local_rich_ = false; }
  last_text_.clear();
  for (const auto& item : last_rich_) if (item.format == rich_clipboard::Format::Text) last_text_ = item.bytes;
  local_text_ = !baseline && !last_text_.empty();
  deferred_local_session_.reset();
  if (baseline) return;
  ++clipboard_revision_;
  SendToPeers(last_text_);
#else
  if (!SDL_HasClipboardText()) {
    sampled_change_ = change;
    if (!last_text_.empty()) ++clipboard_revision_;
    last_text_.clear();
    local_text_ = false;
    deferred_local_session_.reset();
    return;
  }

  char *clipboard_text = SDL_GetClipboardText();
  if (!clipboard_text) {
    LOG_WARN("Failed to read local clipboard text: {}", SDL_GetError());
    return;
  }

  std::string text(clipboard_text);
  SDL_free(clipboard_text);
  const bool new_copy = change && sampled_change_ != change;
  sampled_change_ = change;
  if (text == last_text_ && !new_copy) {
    SendDeferredLocalText();
    return;
  }

  // Record the value before sending. Duplicate SDL notifications and a
  // remote write of the same value must not create a clipboard feedback loop.
  last_text_ = std::move(text);
  local_text_ = !baseline;
  deferred_local_session_.reset();
  if (baseline) return;
  ++clipboard_revision_;
  if (last_text_.empty()) return;
  if (last_text_.size() > kMaxClipboardTextBytes) {
    LOG_WARN("Ignore oversized local clipboard text: {} bytes", last_text_.size());
    return;
  }

  SendToPeers(last_text_);
#endif
}

void ClipboardController::SendDeferredLocalText() {
  if (local_rich_ || (local_text_ && !last_text_.empty())) SendToPeers(last_text_);
}

int ClipboardController::SendToPeers(const std::string &text) {
  std::vector<std::shared_ptr<gui_detail::RemoteSession>> sessions;
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, session] : owner_.remote_sessions_) if (session) sessions.push_back(session);
  }
  int result = 0;
  for (const auto& session : sessions) {
    if (!ConnectedViewer(*session) || !CanSend(session->remote_id_)) continue;
    if (local_rich_ && RichSupported(session->remote_id_)) {
      SendRich(session->remote_id_); continue;
    }
    if (text.empty() ||
        text_sent_revisions_[session->remote_id_] == clipboard_revision_) continue;
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    if (session->closing_ || !session->peer_) continue;
    const int ret = MiniRtcSendReliableDataFrame(session->peer_, text.data(), text.size(),
                                                session->clipboard_label_.c_str());
    if (ret != 0) { LOG_WARN("Failed to send clipboard data, ret={}", ret); result = ret; }
    else text_sent_revisions_[session->remote_id_] = clipboard_revision_.load();
  }
  for (const auto& id : owner_.ConnectedControllers()) {
    if (!CanSend(id)) continue;
    if (local_rich_ && RichSupported(id)) { SendRich(id); continue; }
    if (text.empty() || text_sent_revisions_[id] == clipboard_revision_) continue;
    const int ret = SendToController(id, text);
    if (ret != 0) result = ret;
    else text_sent_revisions_[id] = clipboard_revision_.load();
  }
  return result;
}

} // namespace crossdesk
