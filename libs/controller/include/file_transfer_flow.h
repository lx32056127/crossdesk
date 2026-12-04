#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace crossdesk::file_transfer {
// Negotiated by the file browser. Independent of legacy chunk/ACK framing.
struct FlowState {
  uint32_t id = 0;
  uint64_t total = 0, sequence = 0, bytes_per_second = 0;
  bool paused = false;
};
inline constexpr uint64_t kMaximumFileRate = 1024ull * 1024 * 1024;
inline std::array<char, 35> EncodeFlow(const FlowState& state) {
  std::array<char, 35> result{};
  std::memcpy(result.data(), "CDFC1", 5);
  const auto put = [&](size_t offset, uint64_t value, size_t count) {
    for (size_t i = 0; i < count; ++i) result[offset + i] = char(value >> (i * 8));
  };
  put(5, state.id, 4); put(9, state.total, 8); put(17, state.sequence, 8);
  put(25, state.bytes_per_second, 8); result[33] = state.paused;
  return result;
}
inline bool IsFlow(const char* data, size_t size) {
  return data && size >= 5 && std::string_view(data, 5) == "CDFC1";
}
inline bool DecodeFlow(const char* data, size_t size, FlowState* state) {
  if (!state || !IsFlow(data, size) || size != 35 || data[33] < 0 || data[33] > 1 || data[34]) return false;
  const auto get = [&](size_t offset, size_t count) {
    uint64_t result = 0;
    for (size_t i = 0; i < count; ++i) result |= uint64_t(uint8_t(data[offset + i])) << (i * 8);
    return result;
  };
  *state = {uint32_t(get(5, 4)), get(9, 8), get(17, 8), get(25, 8), data[33] != 0};
  return state->id && state->sequence && state->total <= INT64_MAX && state->bytes_per_second <= kMaximumFileRate;
}
}  // namespace crossdesk::file_transfer
