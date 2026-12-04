/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_STREAM_ID_H_
#define _DISPLAY_STREAM_ID_H_

#include <cstddef>
#include <string>
#include <string_view>

namespace crossdesk {

// Strict inverse: malformed or out-of-range IDs must never select screen 0.
inline int DisplayStreamIndex(std::string_view id) {
  if (id.substr(0, 7) != "Display") return -1;
  id.remove_prefix(7);
  if (id.empty() || id.size() > 2 || id.front() == '0') return -1;
  int number = 0;
  for (char c : id) {
    if (c < '0' || c > '9') return -1;
    number = number * 10 + c - '0';
  }
  return number >= 1 && number <= 32 ? number - 1 : -1;
}

// MiniRTC stream identifiers are wire-facing logical identifiers. Keep
// them independent from platform display handles and user-visible names, both
// of which may change or contain duplicate/Unicode text.
inline std::string MakeDisplayStreamId(size_t display_index) {
  return "Display" + std::to_string(display_index + 1);
}

inline bool IsRegisteredDisplayStreamId(const std::string& stream_id,
                                        size_t display_count) {
  if (stream_id.empty()) {
    return false;
  }

  for (size_t index = 0; index < display_count; ++index) {
    if (stream_id == MakeDisplayStreamId(index)) {
      return true;
    }
  }
  return false;
}

// Resolves a backend-reported identifier to a stream registered with MiniRTC.
// Backends should report MakeDisplayStreamId(index); the fallbacks keep older
// capture plugins and hotplug transitions safe.
inline std::string ResolveDisplayStreamId(
    const char* reported_id, size_t display_count, int preferred_index = -1,
    const std::string& previous_id = {}) {
  const std::string candidate = reported_id ? reported_id : "";
  if (IsRegisteredDisplayStreamId(candidate, display_count)) {
    return candidate;
  }

  if (preferred_index >= 0 &&
      preferred_index < static_cast<int>(display_count)) {
    return MakeDisplayStreamId(static_cast<size_t>(preferred_index));
  }

  if (IsRegisteredDisplayStreamId(previous_id, display_count)) {
    return previous_id;
  }

  if (display_count == 1) {
    return MakeDisplayStreamId(0);
  }

  return {};
}

}  // namespace crossdesk

#endif
