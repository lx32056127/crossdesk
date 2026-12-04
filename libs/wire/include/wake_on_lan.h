#pragma once
#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace crossdesk::wake_on_lan {
struct Target {
  std::string mac, broadcast = "255.255.255.255";
  bool operator==(const Target& other) const { return mac == other.mac && broadcast == other.broadcast; }
};
inline std::optional<std::array<uint8_t, 6>> Mac(std::string_view text) {
  if (text.size() != 12 && text.size() != 17) return {};
  const auto digit = [](char c) -> int {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
  };
  std::array<uint8_t, 6> result{};
  bool nonzero = false;
  for (size_t i = 0; i < result.size(); ++i) {
    const size_t at = i * (text.size() == 17 ? 3 : 2);
    const auto hi = digit(text[at]), lo = digit(text[at + 1]);
    if (hi < 0 || lo < 0 || (i && text.size() == 17 && (text[at - 1] != text[2] || (text[2] != ':' && text[2] != '-')))) return {};
    result[i] = uint8_t(hi * 16 + lo); nonzero = nonzero || result[i] != 0;
  }
  if (!nonzero || (result[0] & 1)) return {};  // A single physical/logical NIC, never multicast.
  return result;
}
inline std::optional<uint32_t> Ipv4(std::string_view text) {
  uint32_t result = 0;
  for (int i = 0; i < 4; ++i) {
    const auto at = text.find('.');
    const auto part = text.substr(0, at);
    if (part.empty() || part.size() > 3 || (part.size() > 1 && part.front() == '0')) return {};
    unsigned n = 0;
    const auto parsed = std::from_chars(part.data(), part.data() + part.size(), n);
    if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size() || n > 255 || (i == 3) != (at == std::string_view::npos)) return {};
    result = (result << 8) | n;
    if (i < 3) text.remove_prefix(at + 1);
  }
  return result;
}
inline std::string IpString(uint32_t value) {
  return std::to_string(value >> 24) + "." + std::to_string((value >> 16) & 255) + "." +
      std::to_string((value >> 8) & 255) + "." + std::to_string(value & 255);
}
inline std::optional<Target> Normalize(const Target& target) {
  const auto mac = Mac(target.mac); const auto address = Ipv4(target.broadcast);
  if (!mac || !address || !*address || (*address >> 24) == 127 ||
      ((*address >> 24) >= 224 && *address != UINT32_MAX)) return {};
  Target result; result.broadcast = IpString(*address);
  constexpr char hex[] = "0123456789ABCDEF";
  for (auto byte : *mac) {
    if (!result.mac.empty()) result.mac += ':';
    result.mac += hex[byte >> 4]; result.mac += hex[byte & 15];
  }
  return result;
}
inline std::optional<std::array<uint8_t, 102>> MagicPacket(std::string_view text) {
  const auto mac = Mac(text); if (!mac) return {};
  std::array<uint8_t, 102> packet{};
  for (size_t i = 0; i < 6; ++i) packet[i] = 255;
  for (size_t i = 6; i < packet.size(); ++i) packet[i] = (*mac)[(i - 6) % 6];
  return packet;
}
inline bool BroadcastMatches(uint32_t address, unsigned prefix, uint32_t target) {
  if (prefix < 1 || prefix > 30 || !address || (address >> 24) == 127 || (address >> 24) >= 224) return false;
  const auto broadcast = address | (UINT32_MAX >> prefix);
  return target == UINT32_MAX || target == broadcast;
}
}  // namespace crossdesk::wake_on_lan
