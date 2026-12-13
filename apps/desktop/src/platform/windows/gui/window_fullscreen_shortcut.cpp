#include "window_fullscreen_shortcut.h"

#include <commctrl.h>
#include <hidusage.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "platform/windows/input/windows_input_marker.h"
#include "platform/windows/windows_thread_dpi.h"
#include "remote_action.h"

namespace crossdesk {
namespace {

constexpr UINT_PTR kMouseSubclassId = 1;

// Registrations are per process, not per HWND. An empty device means there is
// no registration; a failed query must never be taken as permission to add one.
bool MouseRegistration(RAWINPUTDEVICE& device) {
  RAWINPUTDEVICE local[8];
  RAWINPUTDEVICE* devices = local;
  std::unique_ptr<RAWINPUTDEVICE[]> extra;
  UINT count = ARRAYSIZE(local);
  UINT read = GetRegisteredRawInputDevices(devices, &count, sizeof(*devices));
  if (read == UINT(-1) && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
    extra.reset(new (std::nothrow) RAWINPUTDEVICE[count]);
    if (!extra) return false;
    devices = extra.get();
    read = GetRegisteredRawInputDevices(devices, &count, sizeof(*devices));
  }
  if (read == UINT(-1)) return false;
  device = {};
  for (UINT i = 0; i < read; ++i) {
    if (devices[i].usUsagePage != HID_USAGE_PAGE_GENERIC) continue;
    if (!devices[i].usUsage) return false;  // Do not override a whole-page rule.
    if (devices[i].usUsage == HID_USAGE_GENERIC_MOUSE) device = devices[i];
  }
  return true;
}

bool SameMouseRegistration(const RAWINPUTDEVICE& a, const RAWINPUTDEVICE& b) {
  return a.usUsagePage == b.usUsagePage && a.usUsage == b.usUsage &&
         a.hwndTarget == b.hwndTarget && a.dwFlags == b.dwFlags;
}

bool CanShareMouse(HWND window, const RAWINPUTDEVICE& device) {
  // Only foreground registrations that leave legacy buttons and wheel intact.
  if (device.dwFlags & ~RIDEV_DEVNOTIFY) return false;
  if (!device.hwndTarget || device.hwndTarget == window) return true;
  // Winit already receives foreground WM_INPUT on the same queue. Observe it
  // there rather than redirecting it and losing the backend's hotplug flags.
  wchar_t name[64];
  return GetWindowThreadProcessId(device.hwndTarget, nullptr) == GetCurrentThreadId() &&
         GetClassNameW(device.hwndTarget, name, ARRAYSIZE(name)) &&
         lstrcmpW(name, L"Winit Thread Event Target") == 0;
}

bool MouseWindowActive(HWND window) {
  GUITHREADINFO ui{};
  ui.cbSize = sizeof(ui);
  const DWORD thread = GetCurrentThreadId();
  return window && window == GetForegroundWindow() && IsWindow(window) &&
         GetWindowThreadProcessId(window, nullptr) == thread && IsWindowVisible(window) &&
         IsWindowEnabled(window) && !IsIconic(window) && GetGUIThreadInfo(thread, &ui) &&
         ui.hwndFocus == window && (!ui.hwndCapture || ui.hwndCapture == window) &&
         !(ui.flags & (GUI_INMOVESIZE | GUI_INMENUMODE));
}

bool IsDesktopClip(const RECT& clip) {
  const LONG x = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const LONG y = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const RECT desktop{x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                     y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
  return EqualRect(&clip, &desktop);
}

LONG AddDelta(LONG value, LONG step) {
  constexpr auto limit = static_cast<std::int64_t>(kMaxRelativeMouseDelta);
  const auto sum = static_cast<std::int64_t>(value) + step;
  return static_cast<LONG>(std::clamp(sum, -limit, limit));
}

}  // namespace

thread_local WindowFullscreenShortcut* WindowFullscreenShortcut::active_ = nullptr;

WindowFullscreenShortcut::~WindowFullscreenShortcut() {
  UnlockMouse();
  if (hook_) {
    UnhookWindowsHookEx(hook_);
    active_ = nullptr;
  }
}

bool WindowFullscreenShortcut::Start(std::function<bool(HWND)> request) {
  if (active_) return active_ == this;
  request_ = std::move(request);
  RetryInstallation();
  return hook_ != nullptr;
}

void WindowFullscreenShortcut::RetryInstallation() {
  if (active_ || !request_ || GetTickCount64() < retry_at_) return;
  hook_ = SetWindowsHookExW(WH_GETMESSAGE, Filter, nullptr, GetCurrentThreadId());
  if (hook_)
    active_ = this;
  else
    retry_at_ = GetTickCount64() + 1000;
}

bool WindowFullscreenShortcut::LockMouse(HWND window, POINT center) {
  if (active_ != this) return false;
  if (mouse_.window && mouse_.window != window) UnlockMouse();
  if (UpdateMouseLock(window, center, true)) return true;
  UnlockMouse();
  return false;
}

bool WindowFullscreenShortcut::TakeMouseDelta(HWND window, POINT center, POINT* delta) {
  if (active_ != this) return false;
  if (!delta || !UpdateMouseLock(window, center, false)) {
    UnlockMouse();
    return false;
  }
  *delta = std::exchange(mouse_.delta, POINT{});
  return true;
}

bool WindowFullscreenShortcut::UpdateMouseLock(HWND window, POINT center, bool acquire) {
  if ((!acquire && mouse_.window != window) || !MouseWindowActive(window)) return false;
  ScopedWindowsPhysicalCoordinates physical;
  RECT client{}, current{};
  POINT origin{};
  if (!GetClientRect(window, &client) || !PtInRect(&client, center) ||
      !ClientToScreen(window, &origin) || !ClientToScreen(window, &center) ||
      GetAncestor(WindowFromPoint(center), GA_ROOT) != window) return false;

  RAWINPUTDEVICE device{};
  if (!MouseRegistration(device) || !CanShareMouse(window, device)) return false;
  if (!mouse_.window) {
    if (!acquire || !GetClipCursor(&current) || !PtInRect(&current, center) ||
        !SetWindowSubclass(window, MouseWindowProc, kMouseSubclassId, 0)) return false;
    mouse_.window = window;
    mouse_.since = GetTickCount();
    mouse_.origin = origin;
    mouse_.previous_clip = mouse_.clip = current;
    mouse_.previously_unclipped = IsDesktopClip(current);
    mouse_.device = device;
    if (!device.usUsage) {
      mouse_.device = {HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_MOUSE, 0, window};
      if (!RegisterRawInputDevices(&mouse_.device, 1, sizeof(mouse_.device))) return false;
      mouse_.added_registration = true;
      if (!MouseRegistration(device)) return false;
    }
  }
  if (mouse_.window != window || mouse_.origin.x != origin.x || mouse_.origin.y != origin.y ||
      !SameMouseRegistration(device, mouse_.device) || !PtInRect(&mouse_.previous_clip, center) ||
      !GetClipCursor(&current)) return false;
  // Winit can clear the clip when changing cursor visibility. Only reapply
  // after a reset to the unrestricted desktop, never over another owner's clip.
  if (!EqualRect(&current, &mouse_.clip) &&
      !(mouse_.previously_unclipped && EqualRect(&current, &mouse_.previous_clip))) return false;

  // ClipCursor moves the pointer into the rectangle. Avoid generating a new
  // WM_MOUSEMOVE on every tick, and never widen the pre-existing clip.
  const RECT clip{center.x, center.y, center.x + 1, center.y + 1};
  if (!EqualRect(&clip, &current)) {
    if (!MouseWindowActive(window) || !ClipCursor(&clip)) return false;
    mouse_.clip = clip;
    if (!GetClipCursor(&current) || !EqualRect(&current, &clip)) return false;
  }
  POINT position{};
  return GetCursorPos(&position) && PtInRect(&clip, position) && GetForegroundWindow() == window;
}

void WindowFullscreenShortcut::UnlockMouse() {
  if (!mouse_.window) return;
  const MouseLock lock = std::exchange(mouse_, MouseLock{});
  RemoveWindowSubclass(lock.window, MouseWindowProc, kMouseSubclassId);
  ScopedWindowsPhysicalCoordinates physical;
  RECT current{};
  if (!EqualRect(&lock.clip, &lock.previous_clip) && GetClipCursor(&current) &&
      EqualRect(&current, &lock.clip)) {
    ClipCursor(lock.previously_unclipped ? nullptr : &lock.previous_clip);
  }
  RAWINPUTDEVICE device{};
  if (lock.added_registration && MouseRegistration(device) &&
      SameMouseRegistration(device, lock.device)) {
    const RAWINPUTDEVICE remove{HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_MOUSE,
                                RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&remove, 1, sizeof(remove));
  }
}

// Activation, movement and destruction are sent synchronously and need not
// appear in WH_GETMESSAGE (in particular during a modal move/size loop).
LRESULT CALLBACK WindowFullscreenShortcut::MouseWindowProc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
  const bool release = message == WM_KILLFOCUS || message == WM_CANCELMODE ||
      message == WM_ENTERMENULOOP || message == WM_ENTERSIZEMOVE || message == WM_MOVE ||
      message == WM_DISPLAYCHANGE || message == WM_DPICHANGED || message == WM_CLOSE ||
      message == WM_DESTROY || message == WM_NCDESTROY || (message == WM_ENDSESSION && wparam) ||
      (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE) ||
      (message == WM_SIZE && wparam == SIZE_MINIMIZED) || (message == WM_CAPTURECHANGED && lparam) ||
      ((message == WM_ACTIVATEAPP || message == WM_SHOWWINDOW || message == WM_ENABLE) && !wparam);
  if (release && active_ && active_->mouse_.window == window) active_->UnlockMouse();
  return DefSubclassProc(window, message, wparam, lparam);
}

void WindowFullscreenShortcut::ObserveMouse(const MSG& message) {
  if (message.message == WM_QUIT || GetForegroundWindow() != mouse_.window) {
    UnlockMouse();
    return;
  }
  const HWND source = mouse_.device.hwndTarget ? mouse_.device.hwndTarget : mouse_.window;
  if (message.message != WM_INPUT || message.hwnd != source ||
      GET_RAWINPUT_CODE_WPARAM(message.wParam) != RIM_INPUT ||
      static_cast<LONG>(message.time - mouse_.since) < 0) return;
  RAWINPUT input{};
  UINT size = sizeof(input);
  if (GetRawInputData(reinterpret_cast<HRAWINPUT>(message.lParam), RID_INPUT, &input,
                      &size, sizeof(RAWINPUTHEADER)) != sizeof(input) ||
      input.header.dwType != RIM_TYPEMOUSE || GET_RAWINPUT_CODE_WPARAM(input.header.wParam) != RIM_INPUT ||
      (input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) ||
      input.data.mouse.ulExtraInformation == kInjectedMouseInputMarker ||
      static_cast<ULONG_PTR>(GetMessageExtraInfo()) == kInjectedMouseInputMarker) return;
  mouse_.delta.x = AddDelta(mouse_.delta.x, input.data.mouse.lLastX);
  mouse_.delta.y = AddDelta(mouse_.delta.y, input.data.mouse.lLastY);
}

LRESULT CALLBACK WindowFullscreenShortcut::Filter(int code, WPARAM removal, LPARAM data) {
  if (code == HC_ACTION && removal == PM_REMOVE && active_) {
    auto& message = *reinterpret_cast<MSG*>(data);
    // Leave WM_INPUT intact for the backend and DefWindowProc cleanup.
    if (active_->mouse_.window) active_->ObserveMouse(message);
    if (active_->Consume(message)) {
      message.message = WM_NULL;
      message.wParam = 0;
      message.lParam = 0;
    }
  }
  return CallNextHookEx(nullptr, code, removal, data);
}

bool WindowFullscreenShortcut::Consume(const MSG& message) {
  const bool down = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
  if (!down && message.message != WM_KEYUP && message.message != WM_SYSKEYUP) return false;
  if (static_cast<ULONG_PTR>(GetMessageExtraInfo()) == kInjectedKeyboardInputMarker) return false;
  const auto held = [](int key) { return (GetKeyState(key) & 0x8000) != 0; };
  int key = static_cast<int>(message.wParam);
  const WORD flags = HIWORD(message.lParam);
  if (key == VK_CONTROL) key = (flags & KF_EXTENDED) ? VK_RCONTROL : VK_LCONTROL;
  if (key == VK_MENU) key = (flags & KF_EXTENDED) ? VK_RMENU : VK_LMENU;
  const bool repeat = down && (flags & KF_REPEAT);
  if (target_ != message.hwnd || (key == 'F' && down && !repeat && shortcut_.InProgress())) {
    // Focus may have moved to another process, taking the previous key-up.
    target_ = message.hwnd;
    shortcut_.Reset(held(VK_LCONTROL) && held(VK_RMENU));
  }
  return shortcut_.Handle(key, down, repeat, message.time, held,
                          [&] { return request_(message.hwnd); });
}

}  // namespace crossdesk
