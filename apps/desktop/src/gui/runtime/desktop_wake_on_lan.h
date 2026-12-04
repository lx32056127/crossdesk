#pragma once
#include "runtime/desktop_tcp_forward.h"
#include <wake_on_lan.h>
#include <chrono>
#include <functional>
#include <memory>

namespace crossdesk {
class DesktopWakeOnLan {
 public:
  using Link = DesktopTcpForward::Link;
  using Send = DesktopTcpForward::Send;
  using Clock = std::chrono::steady_clock;
  using Target = wake_on_lan::Target;
  using Execute = std::function<std::string(const Target&)>;
  struct Status {
    bool known = false, supported = false, allowed = false, waiting = false, sent = false;
    Target target;
    std::string error;
    uint64_t grant = 0;
  };
  DesktopWakeOnLan(bool supported, Execute);
  ~DesktopWakeOnLan();
  static bool IsFrame(const char*, size_t);
  void Receive(const Link&, const char*, size_t, Clock::time_point now = Clock::now());
  void Tick(const std::vector<Link>&, const Send&, Clock::time_point now = Clock::now());
  // Each grant is for one local target; a remote requester cannot supply an
  // arbitrary broadcast/MAC or change the target after the user grants it.
  bool Grant(const Link&, bool allowed, const Target&);
  bool Request(const Link&, const Send&, Clock::time_point now = Clock::now());
  Status Snapshot(const Link&) const;
 private:
  struct State;
  std::unique_ptr<State> state_;
};
bool NativeWakeSupported();
std::string ExecuteNativeWake(const wake_on_lan::Target&);
}  // namespace crossdesk
