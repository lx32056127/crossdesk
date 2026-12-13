#ifndef CROSSDESK_GUI_KEYBOARD_CONTROLLER_H_
#define CROSSDESK_GUI_KEYBOARD_CONTROLLER_H_

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include <remote_action.h>

#include "keyboard_state.h"
#include "input_outcome.h"
#include "pending_key_releases.h"
#include "window_shift_state.h"

namespace crossdesk {

class GuiRuntime;

// Synchronizes local and remote keyboard state, including heartbeat recovery
// for keys whose key-up event was lost during a connection interruption.
class KeyboardController {
public:
  explicit KeyboardController(GuiRuntime &owner);

  int SendKeyCommand(int key_code, bool is_down, uint32_t scan_code = 0,
                     bool extended = false);
  void SendWindowKey(int key_code, bool is_down, bool shift);
  void SyncPointerShift(bool shift);
  void SetMouseLocked(bool locked) { mouse_locked_ = locked; mouse_unlock_requested_ = false; }
  bool MouseUnlockRequested() const { return mouse_unlock_requested_; }
  void ReleaseInferredWindowShift();
#ifdef _WIN32
  PressedKeys WindowKeysForCapture();
  void CheckWindowKeyReleases();
#endif
  void ForceReleasePressedKeys();
  void RecoverCapturedState(const PressedKeys& pressed);
  void SendHeartbeat(bool force);
  InputOutcome ApplyRemoteEvent(const std::string &remote_id,
                        const RemoteAction &remote_action);
  InputOutcome ApplyRemoteText(const std::string& remote_id, const std::string& text);
  InputOutcome ApplyRemoteState(const std::string &remote_id,
                        const RemoteAction &remote_action);
  bool ReleaseRemotePressedKeys(const std::string &remote_id,
                                const char *reason);
  bool RetryRemoteKeyReleases(const std::string& remote_id);
  void ReleaseAllRemotePressedKeys(const char* reason);
  void CheckRemoteTimeouts();

private:
  struct RemoteState {
    PressedKeys pressed_keys;
    uint32_t last_seq = 0;
    uint32_t last_seen_tick = 0;
    bool keyboard_state_seen = false;
  };

  WindowShiftState::Held HeldShift();
  void TrackPressedKey(int key_code, bool is_down, uint32_t scan_code,
                       bool extended);
  KeyInjection InjectRemoteKey(int key_code, bool is_down, uint32_t scan_code,
                               bool extended);
  InputOutcome ApplyKeyLocked(const std::string& remote_id, RemoteState& state,
                              KeyboardInput input);
  bool HeldByOtherController(const std::string& remote_id, int slot) const;
  bool RetryRemoteKeyReleasesLocked(const std::string& remote_id);
  // Caller holds remote_input_mutex_. Copy the id because this erases state.
  bool ReleaseRemotePressedKeysLocked(std::string remote_id, const char* reason);

  GuiRuntime &owner_;
  PressedKeys pressed_keys_;
  WindowShiftState window_shift_;
  // Both native and window key events are drained on the GUI thread.
  bool mouse_locked_ = false, mouse_unlock_requested_ = false, unlock_key_down_ = false;
  std::mutex pressed_keys_mutex_;
#ifdef _WIN32
  uint64_t last_window_key_tick_ = 0;
#endif
  uint32_t state_sequence_ = 0;
  uint32_t last_heartbeat_tick_ = 0;
  std::unordered_map<std::string, RemoteState> remote_states_;
  // Guards all remote key state and serializes injection, cleanup and retries.
  std::mutex remote_input_mutex_;
  // Successful new input supersedes cleanup of an older press of that key.
  PendingKeyReleases pending_key_releases_;
  uint32_t last_release_retry_tick_ = 0;
};

} // namespace crossdesk

#endif // CROSSDESK_GUI_KEYBOARD_CONTROLLER_H_
