#pragma once

#include <optional>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <nlohmann/json.hpp>

namespace crossdesk {

// Version 2 Windows receivers eagerly fetched offers. Never offer file bytes
// to them automatically: version 3 guarantees demand-driven native providers.
inline constexpr int kFileClipboardVersion = 3;

struct ClipboardPolicy {
  bool send = true;
  bool receive = true;
};

inline nlohmann::json ClipboardPolicyJson(ClipboardPolicy policy) {
  return {{"send", policy.send}, {"receive", policy.receive}};
}

inline std::optional<ClipboardPolicy> ReadClipboardPolicy(const nlohmann::json& value) {
  if (!value.is_object() || !value.contains("send") || !value["send"].is_boolean() ||
      !value.contains("receive") || !value["receive"].is_boolean()) return {};
  return ClipboardPolicy{value["send"].get<bool>(), value["receive"].get<bool>()};
}

inline ClipboardPolicy EffectiveClipboardPolicy(ClipboardPolicy local,
                                                ClipboardPolicy remote) {
  return {local.send && remote.receive, local.receive && remote.send};
}

// Native callback threads and mobile UI/executor threads share directions as
// one atomic snapshot. Device preferences are owned by the platform adapter.
class ClipboardPolicyState {
 public:
  void SetLocal(ClipboardPolicy value) { local_ = Bits(value); }
  ClipboardPolicy Local() const { return Policy(local_.load()); }
  ClipboardPolicy Effective() const { return EffectiveClipboardPolicy(Local(), Policy(remote_.load())); }
  void SetSupported(bool value) { supported_ = value; }
  bool supported() const { return supported_.load(); }
  void ResetRemote() { remote_ = 3; supported_ = false; }
  std::string Message() const {
    auto value = ClipboardPolicyJson(Local());
    value["version"] = 1;
    return value.dump();
  }
  bool Receive(const char* data, size_t size) {
    if (!data || !size || size > 256) return false;
    const auto value = nlohmann::json::parse(data, data + size, nullptr, false);
    const auto policy = ReadClipboardPolicy(value);
    if (!policy || !value.contains("version") || value["version"] != 1) return false;
    remote_ = Bits(*policy);
    return true;
  }
 private:
  static uint8_t Bits(ClipboardPolicy value) { return (value.send ? 1 : 0) | (value.receive ? 2 : 0); }
  static ClipboardPolicy Policy(uint8_t bits) { return {bool(bits & 1), bool(bits & 2)}; }
  std::atomic<uint8_t> local_{3}, remote_{3};
  std::atomic<bool> supported_{false};
};

}  // namespace crossdesk
