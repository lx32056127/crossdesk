/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_STATE_H_
#define _KEYBOARD_STATE_H_

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <vector>

namespace crossdesk {

struct KeyboardKey {
  int key_code = 0;
  uint32_t scan_code = 0;
  bool extended = false;
};

inline constexpr int kUnicodePacket = 0xE7;  // VK_PACKET

// Num Lock off maps keypad navigation to the same VK and scan as the E0
// navigation cluster. The two Enter keys also share a VK and scan. A legacy
// VK-only navigation event is injected as the dedicated (E0) key.
inline constexpr int KeyboardKeySlot(int code, uint32_t scan, bool extended) {
  if (code == kUnicodePacket) return 0x200 + static_cast<int>(scan & 0xFFFF);
  const bool navigation = (code >= 0x21 && code <= 0x28) || code == 0x2D || code == 0x2E;
  if ((navigation && (extended || !scan)) || (code == 0x0D && extended))
    return 0x100 + code;
  return code;
}

inline constexpr bool IsValidKeyboardKey(uint64_t code, uint32_t scan) {
  return code > 0 && code < 0xFF &&
         (code != kUnicodePacket || (scan > 0 && scan <= 0xFFFF));
}

using PressedKeys = std::map<int, KeyboardKey>;

inline constexpr auto kMaxQueuedKeyRepeatAge = std::chrono::milliseconds(150);

struct KeyboardInput {
  int key_code = 0;
  bool is_down = false;
  uint32_t scan_code = 0;
  bool extended = false;
};

inline bool IsKeyboardModifier(int key_code) {
  return (key_code >= 0x10 && key_code <= 0x12) ||
         (key_code >= 0xA0 && key_code <= 0xA5) ||
         key_code == 0x5B || key_code == 0x5C;
}

// Reconcile state after capture overflow without replaying discarded shortcuts.
// Keep keys that are still held, release stale keys, then restore modifiers
// before ordinary keys. Metadata matters for Enter/numpad Enter, etc.
inline std::vector<KeyboardInput> ReconcileKeyboardState(
    const PressedKeys& current, const PressedKeys& desired) {
  const auto same_key = [](const KeyboardKey& a, const KeyboardKey& b) {
    return a.scan_code == b.scan_code && a.extended == b.extended;
  };
  std::vector<KeyboardInput> result;
  for (const auto& [code, key] : current) {
    const auto it = desired.find(code);
    if (it == desired.end() || !same_key(key, it->second))
      result.push_back({key.key_code, false, key.scan_code, key.extended});
  }
  // Release ordinary keys before modifiers as well.
  std::stable_partition(result.begin(), result.end(), [](const auto& key) {
    return !IsKeyboardModifier(key.key_code);
  });
  const auto releases = result.size();
  for (const auto& [code, key] : desired) {
    const auto it = current.find(code);
    if (it == current.end() || !same_key(key, it->second))
      result.push_back({key.key_code, true, key.scan_code, key.extended});
  }
  std::stable_partition(result.begin() + releases, result.end(),
                        [](const auto& key) {
                          return IsKeyboardModifier(key.key_code);
                        });
  return result;
}

}  // namespace crossdesk

#endif