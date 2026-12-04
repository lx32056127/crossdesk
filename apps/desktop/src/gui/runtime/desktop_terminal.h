#pragma once
#include "runtime/desktop_tcp_forward.h"
#include "runtime/terminal_process.h"
#include "runtime/terminal_screen.h"
#include <chrono>

namespace crossdesk {
class DesktopTerminal {
 public:
  using Link = DesktopTcpForward::Link;
  using Send = DesktopTcpForward::Send;
  using Clock = std::chrono::steady_clock;
  struct Status { bool known = false, allowed = false; std::string unavailable; };
  struct Tab { uint64_t id; std::string peer, shell, state, error; int exit_code = 0; };
  explicit DesktopTerminal(std::unique_ptr<TerminalProcesses>);
  ~DesktopTerminal();
  void Shutdown();
  static bool IsFrame(const char*, size_t);
  void Receive(const Link&, const char*, size_t, Clock::time_point now = Clock::now());
  void Tick(const std::vector<Link>&, const Send&, Clock::time_point now = Clock::now());
  bool Grant(const Link&, bool allowed);
  Status Snapshot(const Link&) const;
  uint64_t Open(const Link&, std::string_view shell, int columns, int rows, const Send&,
                Clock::time_point now = Clock::now());
  bool Resume(uint64_t tab, const Send&, Clock::time_point now = Clock::now());
  bool Input(uint64_t tab, std::string_view bytes, const Send&);
  bool Resize(uint64_t tab, int columns, int rows, const Send&);
  void Close(uint64_t tab, const Send&);
  std::vector<Tab> Tabs() const;
  TerminalScreen* Screen(uint64_t tab);
 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace crossdesk
