#include "runtime/gui_runtime.h"

#include "platform.h"
#include "runtime/device_identity_store.h"
#include <ctime>
#if defined(_WIN32) && !CROSSDESK_PORTABLE
#include "platform/windows/service/shared_identity.h"
#endif
#include "rd_log.h"
#include "runtime/device_access_password.h"

namespace crossdesk {
void GuiRuntime::InitializeTrustedDevices(const std::filesystem::path& directory) {
  DeviceTotp::Update update = [store = directory / "second-factor"](const auto& change) {
    device_identity_store::Update(store, [&](auto& doc, bool) { change(doc); });
  };
#if defined(_WIN32) && !CROSSDESK_PORTABLE
  update = SharedHostIdentity::UpdateSecondFactor;
#endif
  device_totp_ = std::make_unique<DeviceTotp>(std::move(update));
  try { totp_enabled_ = device_totp_->Enabled(); }
  catch (const std::exception& e) { LOG_ERROR("Cannot read local 2FA settings: {}", e.what()); }
  try {
    trusted_devices_ = std::make_unique<TrustedDevices>(
        directory, cache_path_, config_center_ && config_center_->IsTrustedDevicesOnly());
  } catch (const std::exception& error) {
    LOG_ERROR("Cannot load trusted devices: {}", error.what());
    // The independent persisted switch stays enabled on identity/store failure.
  }
}

bool GuiRuntime::TrustedControllerAllowed(const std::string& id) {
#ifdef _WIN32
  if (managed_host_frontend_ && id.rfind("lan/", 0) != 0) {
    std::lock_guard lock(local_host_state_mutex_);
    return mirrored_controllers_.contains(id);
  }
#endif
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  if (it == controller_trust_.end()) return false;
  const auto& state = it->second;
  return (!state.otp_required || (state.otp_ok && state.secure)) &&
      (!config_center_->IsTrustedDevicesOnly() || state.IsTrusted(trusted_devices_.get()));
}

bool GuiRuntime::BeginControllerTrust(const std::string& id, PeerEventHandler* events) {
  if (managed_host_frontend_ && !events->IsDirect()) return TrustedControllerAllowed(id);
  const bool required = config_center_->IsTrustedDevicesOnly();
  std::lock_guard lock(controller_trust_mutex_);
  const auto previous = controller_trust_.find(id);
  // Non-connected statuses clear this state. Duplicate Connected notifications
  // in the same application session must not restart the challenge or timeout.
  if (previous != controller_trust_.end() && previous->second.events == events) {
    auto& state = previous->second;
    const bool allowed = (!required || state.IsTrusted(trusted_devices_.get())) &&
                         (!state.otp_required || (state.secure && state.otp_ok));
    state.pending = !allowed;
    return allowed;
  }
  ControllerTrust state;
  state.events = events;
  try { state.otp_required = device_totp_->Enabled(); }
  catch (...) { state.invalid = true; state.failure_reason = "totp_store_unavailable"; }
  totp_enabled_ = state.otp_required;
  state.pending = required || state.otp_required;
  state.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(state.otp_required ? 120 : 10);
  try {
    if (!trusted_devices_) {
      state.invalid = true;
      state.failure_reason = "identity_unavailable";
    } else {
      state.nonce = TrustedDevices::Nonce();
    }
  } catch (...) {
    state.invalid = true;
    state.failure_reason = "challenge_generation_failed";
  }
  const bool allowed = !state.pending;
  controller_trust_[id] = std::move(state);
  return allowed;
}

void GuiRuntime::ForgetControllerTrust(const std::string& id, PeerEventHandler* events) {
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  if (it != controller_trust_.end() && it->second.events == events)
    controller_trust_.erase(it);
}

int GuiRuntime::SendTrustMessage(const std::string& id, const nlohmann::json& message) {
  const auto text = message.dump();
  return WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
    return PeerSendReliableDataFrameToPeer(peer, text.data(), text.size(),
        control_data_label_.c_str(), wire.data(), wire.size());
  }, false);
}

bool GuiRuntime::HandleDeviceTrustMessage(const std::string& id, PeerEventHandler* events,
                                         const char* data, size_t size) {
  if (!data || size > 4096) return false;
  const auto message = nlohmann::json::parse(data, data + size, nullptr, false);
  if (!message.is_object()) return false;
  const auto type_it = message.find("type");
  if (type_it == message.end()) return false;
  if (*type_it == static_cast<int>(ControlType::host_infomation)) {
    // Advertise through an existing message so disabled restrictions send no
    // unfamiliar protocol messages to legacy clients. Retain only bounded,
    // inert metadata until the connection's proof has been accepted.
    std::lock_guard lock(controller_trust_mutex_);
    const auto it = controller_trust_.find(id);
    if (it != controller_trust_.end() && it->second.events == events) {
      const auto capability = message.find("device_trust_version");
      if (capability != message.end() && *capability == 1) it->second.capable = true;
      if (it->second.pending) {
        it->second.early_host_info.assign(data, size);
        return true;
      }
    }
    return false;
  }
  if (!type_it->is_string()) return false;
  const auto type = type_it->get<std::string>();
  if (type.rfind("device_trust_", 0) != 0) return false;
  if (!trusted_devices_) return true;
  try {
    if (type == "device_trust_challenge") {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ || props->peer_events_.get() != events ||
          message.at("version") != 1) return true;
      const auto wire = events->WireId(id);
      const auto proof = trusted_devices_->Prove(message.at("nonce"),
          props->local_id_, GetHostName()).dump();
      PeerSendReliableDataFrameToPeer(props->peer_, proof.data(), proof.size(),
          control_data_label_.c_str(), wire.data(), wire.size());
    } else if (type == "device_trust_totp_challenge") {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ || props->peer_events_.get() != events ||
          !props->net_traffic_stats_.Load().reliable_data_encrypted) return true;
      const auto nonce = message.at("nonce").get<std::string>();
      if (nonce.size() != 64) return true;
      std::lock_guard lock(props->otp_mutex_);
      if (props->otp_submitted_ != nonce) props->otp_nonce_ = nonce;
    } else if (type == "device_trust_totp_reply") {
      std::lock_guard lock(controller_trust_mutex_);
      auto it = controller_trust_.find(id);
      if (it == controller_trust_.end() || it->second.events != events) return true;
      auto& state = it->second;
      if (state.otp_required && !state.otp_ok && state.secure && state.verified &&
          !state.invalid && !state.closing && std::chrono::steady_clock::now() < state.deadline &&
          message.at("nonce") == state.nonce) {
        const auto code = message.at("code").get<std::string>();
        try {
          state.otp_ok = device_totp_->Approve(state.verified->public_key, code, std::time(nullptr));
          if (!state.otp_ok) { state.invalid = true; state.failure_reason = "totp_denied"; }
        } catch (const std::exception&) {
          state.invalid = true;
          state.failure_reason = "totp_store_unavailable";
        }
      }
    } else if (type == "device_trust_proof") {
      std::lock_guard lock(controller_trust_mutex_);
      const auto it = controller_trust_.find(id);
      if (it == controller_trust_.end() || it->second.events != events) return true;
      auto& state = it->second;
      if (state.invalid || state.verified || std::chrono::steady_clock::now() >= state.deadline)
        return true;
      // Accept once per fresh challenge; malformed/replayed proofs grant nothing.
      TrustedDevices::ProofFailure failure;
      state.verified = TrustedDevices::Verify(message, state.nonce, &failure);
      if (!state.verified) {
        state.invalid = true;
        state.failure_reason = TrustedDevices::ProofFailureReason(failure);
      }
    }
  } catch (const std::exception&) {
    // Untrusted protocol input never escapes the transport callback.
  }
  return true;
}

void GuiRuntime::TickControllerTrust() {
  const auto policy_now = std::chrono::steady_clock::now();
  if (signal_connected_ && peer_ && policy_now >= next_password_policy_check_) {
    next_password_policy_check_ = policy_now + std::chrono::seconds(3);
    nlohmann::json policy;
    try { policy = access_password::Read(); } catch (...) {}
    if (policy != reported_password_policy_ &&
        PeerEventHandler::SendClientInfo(peer_, client_id_, policy))
      reported_password_policy_ = std::move(policy);
  }
  struct Action {
    std::string id;
    PeerEventHandler* events;
    std::string nonce;
    int kind;
    std::string host_info;
    const char* rejection_reason = nullptr;
  };
  std::vector<Action> actions;
  const auto now = std::chrono::steady_clock::now();
  const bool required = config_center_->IsTrustedDevicesOnly();
  {
    std::lock_guard lock(controller_trust_mutex_);
    for (auto& [id, state] : controller_trust_) {
      if (managed_host_frontend_ && state.events == peer_events_.get()) continue;
      if (state.closing) continue;
      const bool trusted = state.IsTrusted(trusted_devices_.get());
      if (state.otp_required && state.secure && state.verified && !state.lease_checked) {
        state.lease_checked = true;
        try { state.otp_ok = device_totp_->Leased(state.verified->public_key, std::time(nullptr)); }
        catch (...) { state.invalid = true; state.failure_reason = "totp_store_unavailable"; }
      }
      const bool otp_ready = !state.otp_required || (state.secure && state.otp_ok);
      if ((state.otp_required && (state.invalid || (!otp_ready && now >= state.deadline))) ||
          (required && (state.invalid || (state.verified && !trusted) ||
                       (!state.verified && now >= state.deadline)))) {
        const char* reason = state.invalid
            ? (state.failure_reason ? state.failure_reason : "invalid_proof")
            : (state.verified ? "public_key_not_trusted" : "proof_timeout");
        state.invalid = true;
        state.closing = true;
        actions.push_back({id, state.events, {}, -1, {}, reason});
      } else if (state.pending && (!required || trusted) && otp_ready) {
        state.pending = false;
        actions.push_back({id, state.events, {}, 1, std::exchange(state.early_host_info, {})});
      }
      if ((required || state.capable || state.otp_required) && !state.invalid && !state.verified &&
          now < state.deadline && now >= state.next_challenge) {
        state.next_challenge = now + std::chrono::seconds(1);
        actions.push_back({id, state.events, state.nonce, 0});
      } else if (state.otp_required && state.secure && state.verified && !state.otp_ok &&
                 !state.invalid && !state.closing && now >= state.next_challenge) {
        state.next_challenge = now + std::chrono::seconds(2);
        actions.push_back({id, state.events, state.nonce, 2});
      }
    }
  }
  for (const auto& action : actions) {
    const auto events = ControllerEvents(action.id);
    if (!events || events.get() != action.events) continue;
    auto callback = events->EnterCallback();
    if (!callback) continue;
    if (action.kind < 0) {
      LOG_WARN("Reject controller: trusted device verification required; reason={}",
               action.rejection_reason);
      transfers_.Cancel(events.get(), action.id);
      remote_input_.Disconnect(action.id);
      CloseServerController(action.id);
    } else if (action.kind == 2) {
      SendTrustMessage(action.id, {{"type","device_trust_totp_challenge"},{"version",1},{"nonce",action.nonce}});
    } else if (action.kind == 1) {
      events->ApplyConnectionStatus(MiniRtcConnectionStatus::MiniRtcConnectionConnected, action.id);
      if (!action.host_info.empty()) {
        const auto wire = events->WireId(action.id);
        PeerEventHandler::OnReceiveDataBuffer(action.host_info.data(), action.host_info.size(),
            wire.data(), wire.size(), control_data_label_.data(), control_data_label_.size(), events.get());
      }
    } else {
      SendTrustMessage(action.id, {{"type", "device_trust_challenge"},
          {"version", 1}, {"nonce", action.nonce}});
    }
  }
}

bool GuiRuntime::SendControllerOtp(const std::string& id, const std::string& nonce, const std::string& code) {
  auto props = FindRemoteSession(id);
  if (!props || props->closing_ || !props->peer_ || !props->net_traffic_stats_.Load().reliable_data_encrypted ||
      code.size() != 6 || code.find_first_not_of("0123456789") != std::string::npos) return false;
  std::lock_guard lock(props->otp_mutex_);
  if (nonce.empty() || props->otp_nonce_ != nonce) return false;
  auto text = nlohmann::json{{"type","device_trust_totp_reply"},{"nonce",nonce},{"code",code}}.dump();
  auto wire = props->peer_events_->WireId(id);
  if (PeerSendReliableDataFrameToPeer(props->peer_, text.data(), text.size(),
      control_data_label_.c_str(), wire.data(), wire.size()) != 0) return false;
  props->otp_submitted_ = nonce;
  props->otp_nonce_.clear();
  return true;
}

std::optional<TrustedDevices::Device> GuiRuntime::VerifiedController(const std::string& id) {
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  return it == controller_trust_.end() || it->second.invalid
      ? std::nullopt : it->second.verified;
}
bool GuiRuntime::TrustController(const std::string& id, const std::string& expected_key) {
  if (!trusted_devices_ || !IsAuthorizedController(id)) return false;
  const auto device = VerifiedController(id);
  if (!device || device->public_key != expected_key) return false;
  return AddTrustedDevice(*device);
}
bool GuiRuntime::AddTrustedDevice(const TrustedDevices::Device& device) {
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand({{"op", "trust_add"},
      {"key", device.public_key}, {"name", device.name}, {"device", device.device_id}});
#endif
  if (!trusted_devices_) return false;
  try { trusted_devices_->Add(device); }
  catch (const std::exception& error) { LOG_ERROR("Cannot trust device: {}", error.what()); return false; }
  // Local persistence completes before publishing. A shared-store failure
  // must not leave the in-memory trust list behind its own on-disk state.
  return PublishSharedIdentity();
}
bool GuiRuntime::RemoveTrustedDevice(const std::string& public_key) {
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand({{"op", "trust_remove"}, {"key", public_key}});
#endif
  if (!trusted_devices_) return false;
  try { trusted_devices_->Remove(public_key); }
  catch (const std::exception& error) { LOG_ERROR("Cannot remove trusted device: {}", error.what()); return false; }
  TickControllerTrust();
  return PublishSharedIdentity();
}
}  // namespace crossdesk
