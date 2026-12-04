#pragma once

#include "runtime/desktop_tcp_forward.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk {

// Grants and scheduled operations belong to one authenticated connection.
// Receive is callback-thread safe; all other methods run on the UI thread.
class DesktopPowerControl {
 public:
  using Link = DesktopTcpForward::Link;
  using Send = DesktopTcpForward::Send;
  using Clock = std::chrono::steady_clock;
  using Execute = std::function<std::string(std::string_view)>;
  struct Status {
    bool known = false, supported = false, allowed = false, waiting = false;
    std::string state = "idle", action, error;
    int remaining_seconds = 0;
  };
  DesktopPowerControl(bool supported, Execute execute);
  ~DesktopPowerControl();
  static bool IsFrame(const char*, size_t);
  void Receive(const Link&, const char*, size_t, Clock::time_point now = Clock::now());
  void Tick(const std::vector<Link>& active, const Send&,
            Clock::time_point now = Clock::now());
  bool Grant(const Link&, bool allowed);
  bool Request(const Link&, std::string_view action, unsigned delay_seconds,
               const Send&, Clock::time_point now = Clock::now());
  Status Snapshot(const Link&, Clock::time_point now = Clock::now()) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

// Only the interactive Windows process may execute these actions. This is
// separate from the transport so tests never call the operating system.
bool NativePowerSupported();
std::string ExecuteNativePower(std::string_view action);

}  // namespace crossdesk
