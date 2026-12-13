/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_FULLSCREEN_SHORTCUT_H_
#define _WINDOW_FULLSCREEN_SHORTCUT_H_

#include <functional>

#include "windows_fullscreen_shortcut.h"

namespace crossdesk {

// Inspect the Slint UI thread's key messages before TranslateMessage/IME.
class WindowFullscreenShortcut {
 public:
  ~WindowFullscreenShortcut();
  bool Start(std::function<bool(HWND)> request);
  void RetryInstallation();
  bool InProgress(HWND window) const {
    // The release might have gone to another application during a focus change.
    return window == target_ && shortcut_.InProgress() && (GetAsyncKeyState('F') & 0x8000);
  }

  // UI thread only. The center is in physical client pixels.
  bool LockMouse(HWND window, POINT center);
  bool TakeMouseDelta(HWND window, POINT center, POINT* delta);
  void UnlockMouse();

 private:
  static LRESULT CALLBACK Filter(int code, WPARAM removal, LPARAM data);
  bool Consume(const MSG& message);
  static LRESULT CALLBACK MouseWindowProc(HWND window, UINT message, WPARAM wparam,
                                          LPARAM lparam, UINT_PTR, DWORD_PTR);
  bool UpdateMouseLock(HWND window, POINT center, bool acquire);
  void ObserveMouse(const MSG& message);

  struct MouseLock {
    HWND window = nullptr;
    RAWINPUTDEVICE device{};
    bool added_registration = false;
    bool previously_unclipped = false;
    POINT origin{};
    RECT previous_clip{};
    RECT clip{};
    DWORD since = 0;
    POINT delta{};
  } mouse_;

  static thread_local WindowFullscreenShortcut* active_;
  HHOOK hook_ = nullptr;
  ULONGLONG retry_at_ = 0;
  HWND target_ = nullptr;
  WindowsFullscreenShortcut shortcut_;
  std::function<bool(HWND)> request_;
};

}  // namespace crossdesk

#endif
