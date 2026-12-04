#pragma once

#include "runtime/desktop_tcp_forward.h"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

namespace crossdesk {
struct GamepadReport {
  uint16_t buttons = 0;
  uint8_t left_trigger = 0, right_trigger = 0;
  int16_t left_x = 0, left_y = 0, right_x = 0, right_y = 0;
  bool operator==(const GamepadReport&) const = default;
};
struct GamepadRumble {
  uint8_t large_motor = 0, small_motor = 0;
  bool operator==(const GamepadRumble&) const = default;
};

class GamepadDevices {
 public:
  struct Device { uint32_t id; std::string name; };
  virtual ~GamepadDevices() = default;
  virtual std::vector<Device> Inputs() = 0;
  virtual bool OpenInput(uint32_t id) = 0;
  virtual std::optional<GamepadReport> Poll() = 0;
  virtual void Rumble(GamepadRumble) = 0;
  virtual void CloseInput() = 0;
  virtual bool Available() = 0;
  virtual bool CreateTarget() = 0;
  virtual bool UpdateTarget(const GamepadReport&) = 0;
  virtual GamepadRumble Feedback() = 0;
  // Must neutralize inputs and join notification callbacks before freeing.
  virtual void DestroyTarget() = 0;
};
std::unique_ptr<GamepadDevices> CreateGamepadDevices();

class DesktopGamepad {
 public:
  using Link = DesktopTcpForward::Link;
  using Send = DesktopTcpForward::Send;
  using Clock = std::chrono::steady_clock;
  struct Status {
    bool known = false, available = false, allowed = false, waiting = false;
    bool sending = false, receiving = false, starting = false;
    std::string error;
  };
  explicit DesktopGamepad(std::unique_ptr<GamepadDevices>);
  ~DesktopGamepad();
  void Shutdown();
  static bool IsFrame(const char*, size_t);
  void Receive(const Link&, const char*, size_t, bool input = false,
               Clock::time_point now = Clock::now());
  void Tick(const std::vector<Link>&, const Send& control, const Send& input,
            Clock::time_point now = Clock::now());
  std::vector<GamepadDevices::Device> Inputs();
  bool Grant(const Link&, bool allowed);
  bool Start(const Link&, uint32_t device, const Send&, Clock::time_point now = Clock::now());
  void Stop(const Link&, const Send&, Clock::time_point now = Clock::now());
  Status Snapshot(const Link&) const;
 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace crossdesk
