/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_TRANSITION_POLICY_H_
#define _DESKTOP_TRANSITION_POLICY_H_

#include <cstdint>
#include <string>

namespace crossdesk {

inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible) {
  // Windows can display an elevated UAC dialog on Default when secure-desktop
  // prompting is disabled. Preserve its authorized SYSTEM input path.
  return user_desktop_active && !consent_ui_visible;
}

template <typename ServiceReady>
bool PreferUserDesktopInput(bool user_desktop_active, bool consent_ui_visible,
                            bool process_elevated, ServiceReady service_ready) {
  // An elevated application still lives on Default. SendInput only reports
  // insertion into the input stream, not delivery to that application's UI.
  // Use the authorized service proactively for an unelevated host, including
  // clicks on an elevated window that has not become the foreground window.
  return PreferUserDesktopInput(user_desktop_active, consent_ui_visible) &&
         (process_elevated || !service_ready());
}

inline bool IsDesktopInputSetupPending(const std::string& error) {
  // These failures explicitly precede injection; timeouts remain ambiguous.
  return error == "interactive_state_pending" ||
         error == "secure_input_helper_not_ready" ||
         error == "secure_input_not_active";
}

inline bool ServiceInputNotInjected(const std::string& error) {
  // Both pipe errors occur before the command is written. A failed read or
  // write can follow injection, so neither permits a replay.
  return error == "pipe_unavailable" || error == "pipe_connect_failed" ||
         IsDesktopInputSetupPending(error);
}

inline bool IsCurrentDesktopSample(uint64_t sample_started, uint64_t event_tick,
                                   bool lock_known, bool session_locked,
                                   bool sample_locked) {
  // A reply received after a notification can still contain a pre-event sample.
  return (event_tick == 0 || sample_started > event_tick) &&
         (!lock_known || session_locked == sample_locked);
}

struct DesktopInputResult {
  bool delivered = false;
  // True only when the path explicitly refused the input before injection.
  // A pipe timeout may have happened after a click/key was applied: never
  // replay it.
  bool not_injected = false;
  // The ordinary desktop injector rejected its single input event (for
  // example UIPI). The authorized service can retry even on the same desktop.
  bool retry_with_service = false;
};

template <typename ProbeUserDesktop, typename SendUser, typename SendSecure>
bool DispatchDesktopInput(ProbeUserDesktop probe_user, SendUser send_user,
                          SendSecure send_secure) {
  const bool user = probe_user(true);
  const auto result = user ? send_user() : send_secure();
  if (result.delivered) return true;
  if (!result.not_injected) return false;
  // Retry once, synchronously. After a service refusal recheck the actual
  // desktop without letting a stale availability poll select the service again.
  if (!user) return probe_user(false) && send_user().delivered;
  return (result.retry_with_service || !probe_user(true)) && send_secure().delivered;
}

}  // namespace crossdesk
#endif  // _DESKTOP_TRANSITION_POLICY_H_
