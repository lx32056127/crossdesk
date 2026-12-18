/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_CONTROLLER_H_
#define _CLIPBOARD_CONTROLLER_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include "clipboard.h"
#include "clipboard_file_transfer.h"
#include <clipboard_policy.h>

namespace crossdesk::gui_detail {
struct RemoteSession;
}

namespace crossdesk {

class GuiRuntime;
class PeerEventHandler;

// Owns clipboard synchronization state and keeps feedback-loop prevention out
// of the main UI coordinator.
class ClipboardController {
public:
  explicit ClipboardController(GuiRuntime &owner);
  ~ClipboardController();

  void SetEventType(uint32_t event_type);
  uint32_t event_type() const;

  void Initialize();
  void Shutdown();
  void QueueRemoteText(const char* data, size_t size,
                       const std::string& remote_id = {},
                       std::function<void(bool)> complete = {},
                       std::function<bool()> allowed = {});
  void ApplyPendingRemoteText();
  // UI thread only. Write to the OS clipboard without broadcasting to peers.
  bool SetLocalTextWithoutSync(std::string text);
  bool QueueRead(std::function<void(std::optional<std::string>)> complete);
  enum class LocalUpdate { Poll, Check, ExternalChange };
  void HandleLocalUpdate(LocalUpdate update = LocalUpdate::Check);
  void ReceiveWeb(const char* data, size_t size, const std::string& remote_id,
                   PeerEventHandler* source);
  void ForgetWeb(const std::string& remote_id);
  ClipboardPolicy LocalPolicy(const std::string& remote);
  bool SetLocalPolicy(const std::string& remote, ClipboardPolicy policy);
  bool CanSend(const std::string& remote, bool selected = true);
  bool CanReceive(const std::string& remote, bool selected = true);
  void SetPolicySupport(const std::string& remote, PeerEventHandler* source, bool supported);
  void ReceivePolicy(const char* data, size_t size, const std::string& remote,
                     PeerEventHandler* source);
  void ReceiveRich(const char* data, size_t size, const std::string& remote,
                   PeerEventHandler* source);
  bool RichSupported(const std::string& remote);
  void SetFileSupport(const std::string& remote_id, PeerEventHandler* source, bool supported);
  void ReceiveFiles(const char* data, size_t size, const std::string& remote_id,
                    PeerEventHandler* source);
  struct FileReceiveProgress {
    uint64_t id = 0;
    ClipboardFileTransfer::ReceiveProgress transfer;
    std::chrono::steady_clock::time_point started, updated;
    Clipboard::FileOfferError offer_error = Clipboard::FileOfferError::NoError;
  };
  std::optional<FileReceiveProgress> FileReceiveSnapshot();
  void CancelFileReceive(uint64_t id);
  void DismissFileReceive(uint64_t id);
  bool CancelFileSend(uint32_t id);

private:
  struct WebSession;
  struct FileSession;
  struct RichSession;
  std::shared_ptr<int> RichIdentity(const std::string& remote,
                                  const std::shared_ptr<PeerEventHandler>& events);
  bool SendRich(const std::string& remote);
  bool SendRichPacket(const std::string& remote, const std::shared_ptr<PeerEventHandler>& events,
                      const std::string& packet);
  void PumpRich();
  void StopRich();
  void ResetLocalRich();
  bool FileSessionActive(const std::string& remote_id, const std::shared_ptr<FileSession>& session);
  void SendLocalFiles(bool changed);
  void EnforceFilePolicy();
  bool SendPolicy(const std::string& remote);
  std::string PolicyKey(const std::string& remote);
  ClipboardPolicy EffectivePolicy(const std::string& remote);
  bool SelectedPeer(const std::string& remote);
  void WakeProgress(bool finished = false);
  void ApplyPendingFiles();
  void StopFiles();
  void ClearFileOffer();
  void ApplyPendingWrite();
  bool WebSessionActive(const std::string& remote_id,
                         const std::shared_ptr<WebSession>& session);
  int SendToController(const std::string& remote_id, const std::string& text);
  int SendToPeers(const std::string &text);
  void SendDeferredLocalText();
  bool HasLocalRecipient();
  void DiscardLocalCopy();
  bool DeferLocalImage();
  bool CanApplyRemote(const std::string& remote);

  GuiRuntime &owner_;
  uint32_t event_type_ = 0;
  std::atomic<bool> events_enabled_{false};
  std::mutex pending_mutex_;
  std::deque<std::function<void(std::optional<std::string>)>> pending_reads_;
  std::optional<std::string> pending_remote_text_;
  std::string pending_remote_id_;
  std::weak_ptr<gui_detail::RemoteSession> pending_session_;
  std::function<void(bool)> pending_complete_;
  std::function<bool()> pending_allowed_;
  std::string last_text_;
  bool local_text_ = false;
  std::unordered_map<std::string, uint64_t> text_sent_revisions_;
  // UI thread only. Retain the destination of a local copy while its stream
  // window is unfocused; last_text_ holds the latest value to send on return.
  std::weak_ptr<gui_detail::RemoteSession> deferred_local_session_;
  std::mutex web_sessions_mutex_;
  std::unordered_map<std::string, std::shared_ptr<WebSession>> web_sessions_;
  std::mutex file_sessions_mutex_;
  std::unordered_map<std::string, std::shared_ptr<FileSession>> file_sessions_;
  struct PeerPolicy {
    std::weak_ptr<PeerEventHandler> events;
    ClipboardPolicy policy;
    bool supported = false;
    bool rich = false;
    bool file_tree = false;
    bool file_manifest = false;
    std::shared_ptr<int> identity = std::make_shared<int>(0);
  };
  std::mutex policy_mutex_;
  std::unordered_map<std::string, PeerPolicy> peer_policies_;
  // Channels belong to the UI thread. Network callbacks only queue bounded frames.
  std::unordered_map<std::string, std::shared_ptr<RichSession>> rich_sessions_;
  std::mutex rich_mutex_;
  struct RichPacket {
    std::string remote, bytes;
    std::weak_ptr<PeerEventHandler> events;
    std::weak_ptr<int> identity;
  };
  std::deque<RichPacket> rich_packets_;
  rich_clipboard::Bundle last_rich_;
  std::shared_ptr<const std::string> rich_encoded_;
  bool local_rich_ = false;
  std::atomic<int64_t> progress_wake_ms_{0};
  std::atomic<uint64_t> clipboard_revision_{0};
  std::vector<std::string> last_files_;
  // No sample until the first eligible peer establishes a local baseline.
  std::optional<uint64_t> sampled_change_;
  std::chrono::steady_clock::time_point next_poll_{};
  bool local_files_ = false;
  std::weak_ptr<gui_detail::RemoteSession> deferred_file_session_;
  struct PendingFiles {
    std::string remote;
    std::weak_ptr<FileSession> session;
    std::shared_ptr<ClipboardFilePromise> offer;
    uint64_t revision;
    uint32_t token;
  };
  std::optional<PendingFiles> pending_files_;
  std::optional<PendingFiles> file_offer_;
  std::mutex file_progress_mutex_;
  uint64_t dismissed_file_progress_id_ = 0;
  std::optional<FileReceiveProgress> file_progress_;
  std::weak_ptr<FileSession> file_progress_session_;
  std::unordered_map<uint32_t, std::weak_ptr<FileSession>> file_senders_;
  std::unordered_map<uint32_t, std::pair<std::weak_ptr<FileSession>, uint32_t>> file_receivers_;
};

} // namespace crossdesk

#endif // _CLIPBOARD_CONTROLLER_H_
