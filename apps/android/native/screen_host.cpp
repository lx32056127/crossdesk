#include "screen_host.h"
#include "runtime/device_identity_store.h"
#include "runtime/trusted_devices.h"
#include <display_stream_id.h>
#include <libyuv.h>
#include <remote_action.h>
#include <stream_names.h>
#include <ctime>

namespace crossdesk::android_host {
DeviceTotp Factor(const std::filesystem::path& directory) {
  return DeviceTotp([path = directory / "second-factor"](const auto& change) {
    device_identity_store::Update(path, [&](auto& document, bool) { change(document); });
  });
}

void ScreenHost::Start(const std::filesystem::path& directory) {
  auto factor = std::make_unique<DeviceTotp>(Factor(directory));
  const bool required = factor->Enabled();
  std::lock_guard guard(mutex_);
  require_code_ = required;
  factor_ = std::move(factor);
}
std::vector<std::string> ScreenHost::Stop() {
  std::lock_guard guard(mutex_);
  std::vector<std::string> ids;
  for (const auto& viewer : viewers_) ids.push_back(viewer.first);
  viewers_.clear();
  factor_.reset();
  width_ = height_ = 0;
  nv12_.clear();
  return ids;
}
void ScreenHost::Connection(const std::string& id, MiniRtcConnectionStatus status) {
  std::lock_guard guard(mutex_);
  if (status != MiniRtcConnectionConnected) { viewers_.erase(id); return; }
  if (!factor_ || id.empty() || id.size() > 128 || viewers_.size() >= 8 || viewers_.count(id)) return;
  Viewer v;
  v.nonce = TrustedDevices::Nonce();
  v.approved = !require_code_;
  v.deadline = Clock::now() + std::chrono::minutes(2);
  viewers_.emplace(id, std::move(v));
}
void ScreenHost::Network(const std::string& id, bool encrypted) {
  std::lock_guard guard(mutex_);
  auto it = viewers_.find(id);
  if (it != viewers_.end()) it->second.encrypted = encrypted;
}
void ScreenHost::Message(const std::string& id, const nlohmann::json& message) {
  std::lock_guard guard(mutex_);
  auto it = viewers_.find(id);
  if (it == viewers_.end() || !it->second.encrypted || !factor_) return;
  auto& v = it->second;
  if (v.rejected || v.approved || Clock::now() >= v.deadline || message.at("nonce") != v.nonce) return;
  if (message.at("type") == "device_trust_proof" && v.key.empty()) {
    auto device = TrustedDevices::Verify(message, v.nonce);
    if (!device) { v.rejected = true; return; }
    v.key = device->public_key;
    v.approved = factor_->Leased(v.key, std::time(nullptr));
    v.challenge_at = {};
  } else if (message.at("type") == "device_trust_totp_reply" && !v.key.empty()) {
    v.approved = factor_->Approve(v.key, message.at("code").get<std::string>(), std::time(nullptr));
    v.rejected = !v.approved;
  }
}
bool ScreenHost::MayInput(const std::string& id, std::string* session) const {
  std::lock_guard guard(mutex_);
  auto it = viewers_.find(id);
  if (it == viewers_.end() || !it->second.encrypted || !it->second.approved) return false;
  *session = it->second.nonce;
  return true;
}
void ScreenHost::Frame(const uint8_t* rgba, int stride, int width, int height) {
  if (!rgba || width <= 0 || height <= 0 || width > 1920 || height > 1920 ||
      width % 2 || height % 2 || stride < width * 4) return;
  nv12_.resize(static_cast<size_t>(width) * height * 3 / 2);
  if (libyuv::ABGRToNV12(rgba, stride, nv12_.data(), width, nv12_.data() + width * height,
                          width, width, height) == 0) {
    width_ = width; height_ = height;
  }
}
void ScreenHost::Tick(MiniRtcPeerPtr* peer, const std::string& identity) {
  if (!peer) return;
  const auto now = Clock::now();
  std::vector<std::string> disconnect;
  {
    std::lock_guard guard(mutex_);
    for (auto& [id, v] : viewers_) {
      if (v.rejected || (!v.approved && now >= v.deadline)) { disconnect.push_back(id); continue; }
      if (!v.encrypted) continue;
      auto send = [&](const std::string& message) {
        return MiniRtcSendReliableDataFrameToPeer(peer, message.data(), message.size(),
            kControlStream, id.data(), id.size());
      };
      if (!v.approved) {
        if (now >= v.challenge_at) {
          send(nlohmann::json{{"type",v.key.empty() ? "device_trust_challenge" : "device_trust_totp_challenge"},
              {"version",1},{"nonce",v.nonce}}.dump());
          v.challenge_at = now + std::chrono::seconds(1);
        }
        continue;
      }
      if (!width_ || !height_) continue;
      if (v.sent_width != width_ || v.sent_height != height_) {
        auto info = MakeHostInformation("Android", {{"Display1",0,0,width_,height_}}, false, {}, HostPlatform::Android);
        const auto message = info.to_json();
        FreeRemoteAction(info);
        if (send(message) != 0) continue;
        v.sent_width = width_; v.sent_height = height_;
      }
      MiniRtcVideoFrame frame{};
      frame.data = reinterpret_cast<const char*>(nv12_.data());
      frame.size = nv12_.size();
      frame.width = width_; frame.height = height_;
      MiniRtcSendVideoFrameToPeer(peer, &frame, "Display1", id.data(), id.size());
    }
    for (const auto& id : disconnect) viewers_.erase(id);
  }
  for (const auto& id : disconnect) MiniRtcDisconnectPeerConnection(peer, identity.c_str(), id.c_str());
}
}
