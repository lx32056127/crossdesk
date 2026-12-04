#pragma once

#include "runtime/desktop_tcp_forward.h"
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace crossdesk {
inline constexpr char kMicrophoneAudioStream[] = "microphone_audio";

// Injectable audio endpoints keep protocol tests independent of real devices.
class MicrophoneDevices {
 public:
  struct Device { uint32_t id; std::string name; };
  virtual ~MicrophoneDevices() = default;
  virtual std::vector<Device> Inputs() = 0;
  virtual std::vector<Device> CableOutputs() = 0;
  virtual bool Capture(uint32_t device) = 0;
  virtual void StopCapture() = 0;
  virtual size_t Read(char* pcm, size_t size) = 0;
  virtual bool Play(uint32_t device) = 0;
  virtual bool Push(const char* pcm, size_t size) = 0;
  virtual void StopPlayback() = 0;
};
std::unique_ptr<MicrophoneDevices> CreateMicrophoneDevices();

class DesktopMicrophone {
 public:
  using Link = DesktopTcpForward::Link;
  using Send = DesktopTcpForward::Send;
  using Clock = std::chrono::steady_clock;
  struct Status {
    bool known = false, available = false, allowed = false;
    bool sending = false, receiving = false, waiting = false, starting = false;
    std::string error;
  };
  explicit DesktopMicrophone(std::unique_ptr<MicrophoneDevices> devices);
  ~DesktopMicrophone();
  void Shutdown();
  static bool IsFrame(const char*, size_t);
  void Receive(const Link&, const char*, size_t, Clock::time_point now = Clock::now());
  void ReceivePcm(const Link&, const char*, size_t, Clock::time_point now = Clock::now());
  void Tick(const std::vector<Link>& active, const Send& control, const Send& audio,
            Clock::time_point now = Clock::now());
  std::vector<MicrophoneDevices::Device> Inputs();
  std::vector<MicrophoneDevices::Device> Outputs();
  bool Grant(const Link&, bool allowed, uint32_t output);
  bool Start(const Link&, uint32_t input, const Send&, Clock::time_point now = Clock::now());
  void Stop(const Link&, const Send&, Clock::time_point now = Clock::now());
  Status Snapshot(const Link&) const;
 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace crossdesk
