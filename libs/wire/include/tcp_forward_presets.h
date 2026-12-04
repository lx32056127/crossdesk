#pragma once
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace crossdesk {
// Configuration only. Never persists a connection epoch, live socket or grant.
struct TcpForwardPreset {
  std::string peer, target = "127.0.0.1";
  bool host = false;
  uint16_t local = 0, service = 0;
  bool operator==(const TcpForwardPreset& other) const {
    return peer == other.peer && target == other.target && host == other.host &&
           local == other.local && service == other.service;
  }
};
inline bool ValidTcpForwardPreset(const TcpForwardPreset& rule) {
  if (rule.peer.empty() || rule.peer.size() > 512 || rule.target.empty() || rule.target.size() > 253 ||
      !rule.service || (!rule.host && !rule.local)) return false;
  for (const unsigned char c : rule.peer) if (c < 32 || c == 127) return false;
  for (const unsigned char c : rule.target) if (c <= 32 || c >= 127) return false;
  return true;
}
inline nlohmann::json TcpForwardPresetsJson(const std::vector<TcpForwardPreset>& rules) {
  auto result = nlohmann::json::array();
  for (const auto& rule : rules) result.push_back({{"peer", rule.peer}, {"target", rule.target},
      {"host", rule.host}, {"local", rule.local}, {"service", rule.service}});
  return result;
}
inline std::vector<TcpForwardPreset> ReadTcpForwardPresets(const nlohmann::json& value) {
  std::vector<TcpForwardPreset> result;
  if (!value.is_array()) return result;
  for (const auto& entry : value) {
    if (result.size() >= 32) break;
    if (!entry.is_object() || !entry.contains("peer") || !entry["peer"].is_string() ||
        !entry.contains("target") || !entry["target"].is_string() || !entry.contains("host") || !entry["host"].is_boolean()) continue;
    const auto port = [&](const char* key) -> uint16_t {
      if (!entry.contains(key) || !entry[key].is_number_integer() || entry[key] < 0 || entry[key] > 65535) return 0;
      return entry[key].get<uint16_t>();
    };
    TcpForwardPreset rule{entry["peer"].get<std::string>(), entry["target"].get<std::string>(), entry["host"].get<bool>(), port("local"), port("service")};
    if (!ValidTcpForwardPreset(rule)) continue;
    if (!rule.host) rule.target = "127.0.0.1";
    if (std::find(result.begin(), result.end(), rule) == result.end()) result.push_back(std::move(rule));
  }
  return result;
}
}  // namespace crossdesk
