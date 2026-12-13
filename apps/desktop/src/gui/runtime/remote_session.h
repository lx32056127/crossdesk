/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_SESSION_H_
#define _REMOTE_SESSION_H_

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <vector>

#include <remote_action.h>
#include <display_stream_id.h>
#include <preview_subscription.h>
#include <stream_names.h>
#include "display_info.h"
#include "features/gallery/preview_resolution.h"
#include "features/input/macos_modifier_swap.h"
#include "features/input/scroll_accumulator.h"
#include "runtime/display_resolution_state.h"
#include "cursor_presentation.h"
#include "minirtc.h"
#include "rendering/video_latency.h"
#include "runtime/net_traffic_stats_cache.h"
#include "runtime/received_video_stats.h"
#include "runtime/connection_auth_state.h"
#include "runtime/confirmed_video_frame_rate.h"

namespace crossdesk {
class PeerEventHandler;
class Thumbnail;
class VideoRenderer;
namespace lan {
struct Session;
}
}  // namespace crossdesk

namespace crossdesk::gui_detail {

struct FileTransferState {
  std::atomic<bool> file_sending_ = false;
  std::atomic<uint64_t> file_sent_bytes_ = 0;
  std::atomic<uint64_t> file_total_bytes_ = 0;
  std::atomic<uint32_t> file_send_rate_bps_ = 0;
  std::mutex file_transfer_mutex_;
  std::chrono::steady_clock::time_point file_send_start_time_;
  std::chrono::steady_clock::time_point file_send_last_update_time_;
  uint64_t file_send_last_bytes_ = 0;
  std::atomic<bool> file_transfer_window_visible_ = false;
  std::atomic<uint32_t> current_file_id_{0};

  struct QueuedFile {
    std::filesystem::path file_path;
    std::string file_label;
    std::string remote_id;
    uint32_t file_id = 0;
  };
  std::queue<QueuedFile> file_send_queue_;
  std::mutex file_queue_mutex_;

  enum class FileTransferStatus { Queued, Sending, Completed, Failed, Receiving, Cancelling, Cancelled };

  struct FileTransferInfo {
    std::string file_name;
    std::string remote_id;
    std::filesystem::path file_path;
    uint64_t file_size = 0;
    FileTransferStatus status = FileTransferStatus::Queued;
    uint64_t sent_bytes = 0;
    uint32_t file_id = 0;
    uint32_t rate_bps = 0;
    bool receiving = false;
    bool clipboard = false;
    uint32_t wire_file_id = 0;
    bool paused = false, flow_supported = false;
    uint64_t bytes_per_second = 0;
  };
  std::vector<FileTransferInfo> file_transfer_list_;
  std::mutex file_transfer_list_mutex_;
};

// A busy Windows service can miss a poll. Require repeated reports, then
// show one non-modal notice per connection, even across display windows.
class RemoteServiceWarning {
 public:
  void Observe(bool available, uint64_t now_ms) {
    if (available) {
      first_failure_.reset();
      return;
    }
    if (!first_failure_ || now_ms - last_failure_ > kMaxReportGapMs)
      first_failure_ = now_ms;
    last_failure_ = now_ms;
  }

  bool Visible(uint64_t now_ms) {
    if (!first_failure_ || last_failure_ - *first_failure_ < kConfirmMs ||
        now_ms - last_failure_ > kMaxReportGapMs) return false;
    if (!shown_at_) shown_at_ = now_ms;
    return now_ms - *shown_at_ < kDisplayMs;
  }

 private:
  static constexpr uint64_t kMaxReportGapMs = 1500;
  static constexpr uint64_t kConfirmMs = 3000;
  static constexpr uint64_t kDisplayMs = 3000;
  std::optional<uint64_t> first_failure_, shown_at_;
  uint64_t last_failure_ = 0;
};

// Runtime state for one connected or connecting remote endpoint. It groups the
// connection, media, input, window and transfer data that share one lifetime.
struct RemoteSession {
  std::mutex otp_mutex_;
  std::string otp_nonce_, otp_submitted_;
  std::shared_ptr<Thumbnail> history_store_;
  inline static std::atomic<uint64_t> next_instance_{0};
  const uint64_t instance_id_ = ++next_instance_;
  uint64_t history_generation_ = 0;
  // Wall membership, stream-window visibility and input ownership are separate.
  std::atomic<bool> wall_managed_{false};
  std::atomic<bool> preview_subscription_supported_{false};
  std::atomic<bool> preview_resolution_supported_{false};
  std::atomic<bool> high_frame_rate_supported_{false};
  std::atomic<bool> preview_fps15_supported_{false};
  std::atomic<bool> preview_bandwidth_supported_{false};
  std::atomic<bool> multiple_displays_supported_{false};
  // UI-owned subscription; callbacks only read the mutex-protected frame map.
  std::atomic<bool> display_subscription_resync_{true};
  bool display_subscription_dirty_ = true;
  std::atomic<bool> display_subscription_failed_{false};
  std::atomic<uint32_t> display_subscription_ack_{0};
  std::vector<int> display_subscription_sent_;
  std::atomic<uint32_t> display_subscription_request_{0};
  std::chrono::steady_clock::time_point display_subscription_at_{};
  std::mutex display_frames_mutex_;
  std::mutex video_delivery_mutex_;
  std::map<int, std::shared_ptr<RemoteSession>> display_frames_;
  std::atomic<int> input_display_{0};
  // Caller holds connection->display_frames_mutex_ until acquiring the
  // returned frame's delivery mutex, so a primary switch cannot race routing.
  static std::shared_ptr<RemoteSession> FrameForStream(
      const std::shared_ptr<RemoteSession>& connection, std::string_view stream) {
    if (!connection->multiple_displays_supported_) return connection;
    const int display = DisplayStreamIndex(stream);
    if (display < 0) return {};
    if (display == connection->selected_display_) return connection;
    const auto found = connection->display_frames_.find(display);
    return found != connection->display_frames_.end() && found->second->stream_window_open_
        ? found->second : nullptr;
  }
  std::atomic<bool> preview_needs_sync_{true};
  uint32_t preview_request_ = 0;
  PreviewSubscription preview_requested_;
  gallery::PreviewResolutionDebouncer preview_resolution_;
  std::chrono::steady_clock::time_point preview_request_at_{};
  std::atomic<bool> clipboard_allowed_{false};
  std::atomic<uint64_t> input_generation_{0};
  std::atomic<bool> audio_allowed_{false};
  std::atomic<int> gallery_preview_width_{0};
  std::mutex gallery_frame_mutex_;
  std::shared_ptr<std::vector<unsigned char>> gallery_rgba_;
  int gallery_width_ = 0, gallery_height_ = 0;
  uint64_t gallery_sequence_ = 0;
  std::chrono::steady_clock::time_point gallery_frame_at_{};
  VideoLatencyFrame gallery_frame_timing_;
  // Keep preview submission estimates separate from stream presentation times.
  std::shared_ptr<VideoLatencyStats> gallery_video_latency_ =
      std::make_shared<VideoLatencyStats>();
  // Decoder-thread scratch memory, never shared with the UI.
  std::mutex gallery_conversion_mutex_;
  std::vector<unsigned char> gallery_nv12_, gallery_scaled_, gallery_scratch_;
  std::shared_ptr<lan::Session> lan_session_;
  MiniRtcParams params_;
  MiniRtcPeerPtr* peer_ = nullptr;
  std::shared_ptr<PeerEventHandler> peer_events_;
  std::atomic<bool> closing_{false};
  // Transport callbacks request window closure; only the UI thread destroys it.
  std::atomic<bool> remote_close_pending_{false};
  std::atomic<bool> media_reconnect_pending_{false};
  // The UI thread owns the retry schedule and the previously used join mode.
  unsigned media_reconnect_attempts_ = 0;
  std::chrono::steady_clock::time_point media_reconnect_after_{};
  bool join_with_account_ = false;
  std::string audio_label_ = kAudioStream;
  std::string data_label_ = kDataStream;
  std::string mouse_label_ = kMouseStream;
  std::string keyboard_label_ = kKeyboardStream;
  std::string file_label_ = kFileStream;
  std::string control_data_label_ = kControlStream;
  std::string file_feedback_label_ = kFileFeedbackStream;
  std::string clipboard_label_ = kClipboardStream;
  std::string local_id_;
  std::string remote_id_;
  // LAN uses a separate transport key for each connection to the same endpoint.
  std::string lan_record_id_;
  const std::string& DeviceRecordId() const {
    return lan_record_id_.empty() ? remote_id_ : lan_record_id_;
  }
  // Stable device/server identity; LAN's remote_id_ is a temporary session key.
  std::string device_preference_key_;
  ScrollAccumulator scroll_;  // UI thread, one fractional remainder per axis and session.
  bool exit_ = false;
  std::atomic<bool> signal_connected_{false};
  MiniRtcSignalStatus signal_status_ = MiniRtcSignalStatus::MiniRtcSignalClosed;
  bool connection_established_ = false;
  std::atomic<bool> was_connected_{false};
  // Transport callbacks publish changes; the UI thread persists history.
  std::atomic<bool> recent_connection_dirty_{false};
  bool rejoin_ = false;
  bool net_traffic_stats_button_pressed_ = false;
  bool enable_mouse_control_ = true;
  bool mouse_controller_is_started_ = false;
  bool audio_capture_button_pressed_ = true;
  // Keep the last audible level across mute, subscription and stream restarts.
  // UI writes and audio callbacks share audio_delivery_mutex_.
  int audio_volume_percent_ = 100;
  enum class MicrophoneUi { off, waiting, sending, busy, remote_error, local_error, connection_error };
  MicrophoneUi microphone_ui_ = MicrophoneUi::off;  // UI thread.
  std::atomic<bool> microphone_supported_{false};
  std::mutex microphone_reply_mutex_;
  uint32_t microphone_request_id_ = 0;
  std::optional<MicrophoneState> microphone_reply_;
  bool control_mouse_ = true;
  bool streaming_ = false;
  bool p2p_mode_ = true;
  bool remember_password_ = false;
  char remote_password_[129] = "";
  ConnectionAuthState connection_auth_;
  // Reused across frames by the decode callback thread when a CPU NV12
  // native frame has to be materialized for a renderer that rejects it.
  std::vector<unsigned char> native_cpu_fallback_;

  // Written by the decode callback thread and consumed by the UI thread.
  std::mutex video_frame_mutex_;
  std::shared_ptr<std::vector<unsigned char>> front_frame_;
  std::shared_ptr<std::vector<unsigned char>> front_bgra_frame_;
  std::shared_ptr<std::vector<unsigned char>> back_frame_;
  // Retains the most recent background CPU frame across disconnect cleanup
  // so closing a background window can still update its recent-item thumbnail.
  std::shared_ptr<std::vector<unsigned char>> thumbnail_frame_;
  int thumbnail_width_ = 0;
  int thumbnail_height_ = 0;
  std::chrono::steady_clock::time_point background_snapshot_time_;
  bool render_rect_dirty_ = false;
  bool stream_cleanup_pending_ = false;
  int video_width_ = 0;
  int video_height_ = 0;
  std::atomic<int> selected_display_{0};
  size_t video_size_ = 0;
  uint64_t video_frame_sequence_ = 0;
  VideoLatencyFrame video_frame_timing_;
  std::shared_ptr<VideoLatencyStats> video_latency_ =
      std::make_shared<VideoLatencyStats>();
  std::atomic<bool> frame_dirty_{true};
  std::atomic<bool> last_focused_stream_{false};
  std::atomic<bool> stream_window_open_{true};
  std::string remote_host_name_;
  // Host metadata and dismissal state belong to this connection and are
  // protected by remote_version_mutex_.
  std::mutex remote_version_mutex_;
  MacosModifierSwap modifier_swap_;  // Protected by remote_version_mutex_.
  bool remote_host_info_received_ = false;
  std::string remote_app_version_;
  HostPlatform remote_platform_ = HostPlatform::Unknown;
  // Retain history metadata after disconnect resets the live capabilities.
  HostPlatform recent_platform_ = HostPlatform::Unknown;
  bool remote_update_dismissed_ = false;
  std::mutex video_settings_mutex_;
  ConfirmedVideoFrameRate confirmed_frame_rate_;
  // Requested and confirmed settings for this remote session only.
  VideoSettings video_settings_{2, 60, 1};
  bool full_chroma_supported_ = false;
  bool hdr_video_supported_ = false;
  bool video_settings_supported_ = false;
  bool extended_video_settings_supported_ = false;
  VideoSettings applied_video_settings_{2, 60, 1, 0, false};
  std::optional<VideoSettings> video_profile_to_save_;  // Drained on the UI thread.
  bool video_settings_pending_ = false;
  bool video_settings_failed_ = false;
  uint64_t video_settings_request_tick_ = 0;
  std::mutex privacy_status_mutex_;
  PrivacyStatus privacy_status_{};
  bool privacy_status_received_ = false;
  bool privacy_unlock_notice_ = false;
  bool privacy_desktop_available_ = true;
  bool privacy_command_pending_ = false;
  uint64_t privacy_command_tick_ = 0;
  uint32_t privacy_request_revision_ = 0;
  uint64_t privacy_status_tick_ = 0;
  RemoteServiceWarning remote_service_warning_;  // Protected by privacy_status_mutex_.
  std::vector<DisplayInfo> display_info_list_;
  std::mutex display_resolution_mutex_;
  DisplayResolutionState display_resolution_;
  // Cursor snapshots arrive on the transport callback thread and are applied
  // by the Slint UI thread. Keep the snapshot atomic as a unit so visibility
  // and shape cannot briefly come from different protocol messages.
  std::mutex remote_cursor_state_mutex_;
  CursorState remote_cursor_state_{};
  bool remote_cursor_state_received_ = false;
  std::atomic<bool> relative_mouse_supported_{false};
  CursorPresentation cursor_presentation_;
  // Shared by minirtc callbacks, Slint rendering and SDL audio callbacks.
  std::atomic<MiniRtcConnectionStatus> connection_status_ = MiniRtcConnectionStatus::MiniRtcConnectionClosed;
  std::atomic<MiniRtcTraversalMode> traversal_mode_{MiniRtcTraversalMode::MiniRtcTraversalUnknown};
  int fps_ = 0;
  int frame_count_ = 0;
  std::chrono::steady_clock::time_point fps_sample_start_{};
  // UI-thread snapshot refreshed while the network stats panel is open.
  std::chrono::steady_clock::time_point last_latency_refresh_{};
  std::optional<VideoLatencyStats::Snapshot> video_latency_snapshot_;
  NetTrafficStatsCache net_traffic_stats_;
  ReceivedVideoStats received_video_stats_;

  using QueuedFile = FileTransferState::QueuedFile;
  using FileTransferStatus = FileTransferState::FileTransferStatus;
  using FileTransferInfo = FileTransferState::FileTransferInfo;
  FileTransferState file_transfer_;

  void UpdatePresentationFps(bool connected,
                             std::chrono::steady_clock::time_point now) {
    if (!connected) {
      fps_ = 0;
      frame_count_ = 0;
      fps_sample_start_ = {};
      return;
    }
    if (fps_sample_start_ == std::chrono::steady_clock::time_point{}) {
      fps_sample_start_ = now;
      frame_count_ = 0;
      return;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - fps_sample_start_).count();
    if (elapsed >= 1000) {
      fps_ = static_cast<int>(std::lround(frame_count_ * 1000.0 / elapsed));
      frame_count_ = 0;
      fps_sample_start_ = now;
    }
  }

  std::shared_ptr<VideoRenderer> GetVideoRenderer() const {
    std::lock_guard lock(video_renderer_mutex_);
    return video_renderer_;
  }

  void SetVideoRenderer(std::shared_ptr<VideoRenderer> renderer) {
    std::lock_guard lock(video_renderer_mutex_);
    video_renderer_.swap(renderer);
  }

 private:
  mutable std::mutex video_renderer_mutex_;
  std::shared_ptr<VideoRenderer> video_renderer_;
};

using RemoteSessionPtr = std::shared_ptr<RemoteSession>;

}  // namespace crossdesk::gui_detail

#endif
