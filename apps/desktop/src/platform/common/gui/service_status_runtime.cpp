#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

namespace crossdesk {

void GuiRuntime::ResetRemoteServiceStatus(RemoteSession& props) {
  std::lock_guard lock(props.privacy_status_mutex_);
  props.privacy_status_ = {};
  props.privacy_status_received_ = false;
  props.privacy_desktop_available_ = true;
  props.privacy_command_pending_ = false;
  props.privacy_status_tick_ = 0;
  props.remote_service_warning_ = {};
}

void GuiRuntime::ApplyRemoteServiceStatus(RemoteSession& props,
                                          const ServiceStatus& status) {
  std::lock_guard lock(props.privacy_status_mutex_);
  const std::string stage = status.interactive_stage;
  props.privacy_desktop_available_ = stage != "lock-screen" &&
      stage != "credential-ui" && stage != "secure-desktop";
  props.remote_service_warning_.Observe(status.available, SDL_GetTicks());
}

#if !defined(_WIN32)
void GuiRuntime::HandleWindowsServiceIntegration() {}
#endif

}  // namespace crossdesk
