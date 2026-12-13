/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SESSION_DEVICE_MANAGER_H_
#define _SESSION_DEVICE_MANAGER_H_
#include "video_color_requests.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <remote_action.h>
#include <minirtc.h>

#include "device_controller.h"
#include "display_info.h"
#include "features/input/captured_keyboard_queue.h"
#include "features/input/remote_mouse_buttons.h"
#include "native_touch_session.h"
#include "screen_sharing_power.h"
#include "speaker_capture_controller.h"
#include "features/devices/capture_stream_schedule.h"
#ifdef __APPLE__
#include "platform/macos/virtual_display/headless_display.h"
#endif

struct SDL_AudioStream;

namespace crossdesk {

class GuiRuntime;
class DeviceControllerFactory;
class ScreenCapturerFactory;
class ScreenCapturer;

// Owns media capture/playback and remote input devices for the active GUI
// session. GuiRuntime supplies application intent; this class handles device
// creation, updates and teardown.
class SessionDeviceManager {
public:
  explicit SessionDeviceManager(GuiRuntime &owner);
  ~SessionDeviceManager();

  void Initialize();
  void UpdateInteractions(bool window_shortcut_in_progress = false);
  // Call after changing the controller map. UpdateInteractions consumes this
  // notification on the UI thread before reading the map under its mutex.
  void OnControllerConnectionsChanged() {
    cursor_capture_dirty_.store(true, std::memory_order_relaxed);
  }
  void DestroyDevices();
  void DestroyFactories();

  int InitializeScreenCapturer();
  int EnsureCaptureReady();
  bool SupportsFullChroma();
  bool SupportsHdr();
  auto ReserveVideoColors(const std::string& id, int full_chroma, int hdr) {
    return video_colors_.Begin(id, full_chroma, hdr);
  }
  bool CompleteVideoColors(const VideoColorRequests::Ticket& ticket, bool success) {
    return video_colors_.Complete(ticket, success);
  }
  void RemoveVideoColors(const std::string& id) { video_colors_.Remove(id); }
  int StartScreenCapturer();
  int StopScreenCapturer();
  bool UsesSecureDesktopVideo() const { return secure_desktop_video_.load(); }
  bool ReleaseRemoteMouseButtons();
  bool ReleaseRemoteMouseButtons(const std::string& remote_id,
                                 unsigned mask = 7);
  template <typename Send>
  InputOutcome ApplyRemoteMouse(const std::string& remote_id, MouseFlag flag,
                                 Send send) {
    return remote_mouse_buttons_.Apply(remote_id, flag, std::move(send));
  }
#ifdef _WIN32
  bool OwnsNativeCursor() const;
  void SetNativeCursorPolicy(bool default_enabled, bool current_enabled);
  std::string SendServiceMouseCommand(int x, int y, int wheel, int flag);
#endif
  // Requests are asynchronous; Stop drains/revokes audio delivery before
  // returning so the connection peer can be destroyed safely.
  void StartSpeakerCapturer();
  void StopSpeakerCapturer();
  bool TakeLocalMuteFailure() { return speaker_capture_.TakeMuteFailure(); }
  int StartMouseController();
  // Returns 1 while background releases are pending. force is only used
  // during final destruction after the input dispatcher has been stopped.
  int StopMouseController(bool force = false);
  int StartKeyboardCapturer();
  int StopKeyboardCapturer();
  void DrainCapturedKeyboardInput();
  void RequestFullscreenToggle() { ++fullscreen_toggles_; }
  bool TakeFullscreenToggle() { return fullscreen_toggles_.exchange(0) % 2 != 0; }

  int DestroyAudioOutput();
  // Serialized by GuiRuntime::audio_delivery_mutex_. Each peer has its own
  // stream so SDL mixes simultaneous playback and muting clears only that peer.
  // Open the output on the first frame and close it after the last stream ends.
  void ClearAudio(const std::string& remote_id);
  void SetAudioVolume(const std::string& remote_id, int percent);
  void PushAudio(const std::string& remote_id, const char *data, size_t size,
                 int volume_percent);

  bool SupportsTextInput() const;
  bool SendTextCommand(const std::string& text);
  bool SendKeyboardCommand(int key_code, bool is_down, uint32_t scan_code,
                           bool extended);
  bool SupportsNativeTouch() const { return native_touch_available_; }
  InputOutcome ApplyTouch(const std::string& id, const RemoteAction& action, int display);
  bool ReleaseTouch(const std::string& id);
  bool SendMouseCommand(const RemoteAction &action, int selected_display);
  int SwitchDisplay(int display_id);
  InputOutcome ResetToInitialDisplay();

  // Snapshot of the capture displays. The UI thread refreshes the list every
  // tick while transport threads build host information and map mouse input
  // from it, so callers get a copy taken under the lock.
  std::vector<DisplayInfo> display_info_list() const;
  // The same snapshot in the wire's host information form.
  std::vector<HostDisplay> host_display_list() const;

private:
  int InitializeAudioOutput();
  unsigned ReleaseMouseButtonMask(unsigned mask);
  void DeliverCapturedFrame(unsigned char* data, int size, int width, int height,
                            const char* stream, const MiniRtcNativeVideoFrame* native, bool supplementary = false);
  void UpdateSupplementaryCaptures(const std::vector<std::string>& controllers);
  bool ShouldCaptureCursor() const;
  bool SyncDisplayInfo();
  void RefreshIdleDisplays();
  void SetDisplayInfoList(std::vector<DisplayInfo> displays);
  void ResetCaptureMetrics();
  uint64_t RecordCaptureCadence(std::chrono::steady_clock::time_point now,
                                int fps, bool from_secure_desktop);

  GuiRuntime &owner_;
  uint32_t output_device_ = 0;
  struct AudioOutput {
    // SDL reports queued input bytes, even when the device resamples the PCM.
    static constexpr int kRate = 48000;
    static constexpr int kBytesPerMs = kRate / 1000 * sizeof(int16_t);
    SDL_AudioStream* stream = nullptr;
    bool Queue(const char* data, int bytes);
#ifndef __OHOS__
    static constexpr int kTargetBytes = 50 * kBytesPerMs;
    std::array<char, kTargetBytes> recent{};
    bool catching_up = false;
    int queued_bytes = 0, peak_bytes = 0, trims = 0, dropped_bytes = 0;
    std::chrono::steady_clock::time_point next_report{};
#endif
  };
  std::unordered_map<std::string, AudioOutput> output_streams_;
  std::chrono::steady_clock::time_point next_audio_output_retry_{};
  ScreenCapturerFactory *screen_capturer_factory_ = nullptr;
  ScreenCapturer *screen_capturer_ = nullptr;
  struct SupplementaryCapture {
    std::unique_ptr<ScreenCapturer> capturer;
    std::string name;
    void* handle = nullptr;
  };
  std::map<int, SupplementaryCapture> supplementary_captures_;
  std::chrono::steady_clock::time_point next_supplementary_retry_{};
  ScreenSharingPower screen_sharing_power_;
#ifdef __APPLE__
  MacHeadlessDisplay headless_display_;
#endif
  std::atomic<bool> cursor_capture_dirty_{true};
  SpeakerCaptureController speaker_capture_;
  DeviceControllerFactory *device_controller_factory_ = nullptr;
  MouseController *mouse_controller_ = nullptr;
  RemoteMouseButtons remote_mouse_buttons_;
  // Input is executed on a worker while the UI starts/stops this controller.
  std::mutex mouse_controller_mutex_;
  std::atomic<bool> native_touch_available_{false};
  std::chrono::steady_clock::time_point next_touch_probe_{};
  NativeTouchSession touch_;
  KeyboardCapturer *keyboard_capturer_ = nullptr;
  // Guards display_info_list_ (UI thread writes, transport threads read).
  mutable std::mutex display_info_mutex_;
  std::vector<DisplayInfo> display_info_list_;
  std::atomic<size_t> registered_display_stream_count_{0};
  CapturedKeyboardQueue captured_keyboard_inputs_;
  std::atomic<unsigned> fullscreen_toggles_{0};
#if defined(_WIN32) || defined(__OHOS__)
  std::chrono::steady_clock::time_point next_keyboard_capture_retry_{};
#endif
#ifdef _WIN32
  std::mutex service_mouse_mutex_;
  unsigned service_mouse_buttons_ = 0;
  int service_mouse_x_ = 0, service_mouse_y_ = 0;
#endif
  std::mutex capture_delivery_mutex_;
  std::atomic<bool> capture_restart_pending_{true};
  std::atomic<bool> secure_desktop_video_{false};
  CaptureStreamSchedule capture_schedule_;
  VideoColorRequests video_colors_;
  bool full_chroma_capture_ = false;
  bool hdr_capture_ = false;
  std::atomic<int> capture_frame_rate_{60};
  std::chrono::steady_clock::time_point next_capture_start_retry_{};
  std::mutex capture_metrics_mutex_;
  uint64_t capture_metrics_generation_ = 0;
  std::chrono::steady_clock::time_point capture_metrics_started_{};
  std::chrono::steady_clock::time_point last_capture_callback_{};
  uint64_t capture_callbacks_ = 0, capture_rate_drops_ = 0;
  uint64_t capture_secure_callbacks_ = 0;
  uint64_t capture_forwarded_ = 0, capture_send_errors_ = 0;
  int64_t capture_max_gap_us_ = 0;
  int64_t capture_send_us_ = 0, capture_max_send_us_ = 0;
  std::string last_video_frame_stream_id_;
  bool invalid_video_stream_id_logged_ = false;
};

} // namespace crossdesk

#endif
