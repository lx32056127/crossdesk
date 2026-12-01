#pragma once

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <minirtc.h>
#include <nlohmann/json.hpp>
#include "runtime/device_totp.h"

namespace crossdesk::android_host {

DeviceTotp Factor(const std::filesystem::path& app_directory);

// MediaProjection starts and stops this host from Android's local UI. Network
// callbacks track peers but never broadcast a captured frame to the room.
class ScreenHost {
 public:
  void Start(const std::filesystem::path& directory);
  std::vector<std::string> Stop();
  void Connection(const std::string& id, MiniRtcConnectionStatus status);
  void Network(const std::string& id, bool encrypted);
  void Message(const std::string& id, const nlohmann::json& message);
  bool MayInput(const std::string& id, std::string* session) const;
  void Frame(const uint8_t* rgba, int stride, int width, int height);
  void Tick(MiniRtcPeerPtr* peer, const std::string& identity);

 private:
  using Clock = std::chrono::steady_clock;
  struct Viewer {
    std::string nonce, key;
    bool encrypted = false, approved = false, rejected = false;
    int sent_width = 0, sent_height = 0;
    Clock::time_point deadline, challenge_at{};
  };
  mutable std::mutex mutex_;
  std::map<std::string, Viewer> viewers_;
  std::unique_ptr<DeviceTotp> factor_;
  bool require_code_ = false;
  int width_ = 0, height_ = 0;
  std::vector<uint8_t> nv12_;  // Image delivery and Tick run on the Java RTC executor.
};
}
