/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-19
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_INPUT_INJECTOR_H_
#define _WINDOWS_INPUT_INJECTOR_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace crossdesk {

// Invert NormalizeCursorPosition's full, half-open display extent. Rounding
// keeps a pixel stable when its float feedback is reused for clicks or wheels.
inline int AbsoluteMousePixel(float normalized, int origin, int size) {
  if (size <= 1) return origin;
  const double offset = std::clamp<double>(normalized, 0, 1) * size;
  return origin + (std::min)(static_cast<int>(std::lround(offset)), size - 1);
}

// SendInput uses 65536 bins across the entire virtual desktop. Aim for the
// pixel centre, rounding ties down so even a 65536-pixel span stays exact.
inline int NormalizeAbsoluteMouseCoordinate(int value, int origin, int size) {
  if (size <= 1) return 0;
  const auto pixel = std::clamp<int64_t>(int64_t(value) - origin, 0, size - 1);
  const auto centre = pixel * 65536 + 32768;
  return (std::min)(65535, static_cast<int>((centre + (size - 1) / 2) / size));
}

#ifdef _WIN32
// Opt in only on the remote input worker. UI/hook callers keep using the
// fallback worker. Desktop attachment is still checked for each injection.
class ScopedUserDesktopInputThread {
 public:
  ScopedUserDesktopInputThread() { ++depth_; }
  ~ScopedUserDesktopInputThread() { --depth_; }
  ScopedUserDesktopInputThread(const ScopedUserDesktopInputThread&) = delete;
  ScopedUserDesktopInputThread& operator=(const ScopedUserDesktopInputThread&) =
      delete;
  static bool IsCurrent() { return depth_ != 0; }
 private:
  inline static thread_local unsigned depth_ = 0;
};

// Executes directly on an opted-in worker, or on the fallback input worker,
// attached to this process's current user input desktop. Returns a SendInput
// count and preserves the failure code in the calling thread's last-error value.
UINT SendInputOnUserDesktop(const INPUT& input);

// Synchronously injects one ordered batch. The caller owns the buffer until
// this function returns, including while the worker is using it.
UINT SendInputOnUserDesktop(INPUT* inputs, UINT count);
#endif

}  // namespace crossdesk

#endif
