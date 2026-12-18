// Run the real capture thread and callback against a scripted Windows API.
// These tests never install a system hook or inject desktop input.
#include <Windows.h>

#include <array>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <string>
#include <vector>

#include "keyboard_state.h"

namespace mock {

const HWND stream = reinterpret_cast<HWND>(1);
const HWND local = reinterpret_cast<HWND>(2);
HWND foreground = stream;
HOOKPROC callback = nullptr;
std::array<bool, 256> windows_down{};
bool raw_registered = false;
bool old_hook_expired = false;
bool leave_during_install = false;
bool ok = true;
std::string scenario;
std::vector<crossdesk::KeyboardInput> forwarded;
std::vector<INPUT> injected;
int fullscreen_requests = 0;
std::vector<std::function<void(MSG&)>> steps;
size_t next_step = 0;
std::promise<void> finished;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL " << scenario << ": " << message << '\n';
    ok = false;
  }
}

HWND Foreground() { return foreground; }
DWORD WindowProcess(HWND, LPDWORD process) {
  *process = GetCurrentProcessId();
  return GetCurrentThreadId();
}
SHORT AsyncKey(int code) { return windows_down[code] ? SHORT(0x8000) : 0; }
HHOOK Install(int, HOOKPROC proc, HINSTANCE, DWORD) {
  callback = proc;
  if (leave_during_install) {
    foreground = local;
    leave_during_install = false;
  }
  return reinterpret_cast<HHOOK>(3);
}
BOOL Remove(HHOOK) {
  if (old_hook_expired) {
    old_hook_expired = false;
    SetLastError(ERROR_INVALID_HOOK_HANDLE);
    return FALSE;
  }
  return TRUE;
}
LRESULT NextHook(HHOOK, int, WPARAM, LPARAM) { return 0; }
UINT Registrations(PRAWINPUTDEVICE devices, PUINT count, UINT) {
  if (!devices) {
    *count = raw_registered ? 1 : 0;
    return 0;
  }
  if (!raw_registered) return 0;
  devices[0] = {1, 6, 0, nullptr};
  return 1;
}
BOOL Register(PCRAWINPUTDEVICE devices, UINT, UINT) {
  raw_registered = (devices[0].dwFlags & RIDEV_REMOVE) == 0;
  return TRUE;
}
BOOL Peek(LPMSG, HWND, UINT, UINT, UINT) { return FALSE; }
UINT_PTR Timer(HWND, UINT_PTR, UINT, TIMERPROC) { return 1; }
BOOL KillTimer(HWND, UINT_PTR) { return TRUE; }
BOOL Post(DWORD, UINT, WPARAM, LPARAM) { return TRUE; }
BOOL GetMessage(LPMSG message, HWND, UINT, UINT) {
  if (next_step == steps.size()) {
    finished.set_value();
    return 0;
  }
  *message = {};
  steps[next_step++](*message);
  return TRUE;
}
void Forward(int key, bool down, uint32_t scan, bool extended, void*) {
  forwarded.push_back({key, down, scan, extended});
}

void Event(int key, bool down, HWND window, bool should_swallow,
           bool generic_modifier = false, UINT override_scan = 0, DWORD time = 0,
           bool system = false) {
  foreground = window;
  const UINT scan = override_scan ? override_scan : MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
  DWORD vk = key;
  if (generic_modifier) {
    if (key == VK_LCONTROL || key == VK_RCONTROL) vk = VK_CONTROL;
    if (key == VK_LSHIFT || key == VK_RSHIFT) vk = VK_SHIFT;
    if (key == VK_LMENU || key == VK_RMENU) vk = VK_MENU;
  }
  const KBDLLHOOKSTRUCT event{vk, key == VK_PACKET ? scan : scan & 0xFF,
                            key != VK_PACKET && (scan & 0xFF00) ? LLKHF_EXTENDED : 0u, time, 0};
  const auto message = system ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP)
                              : (down ? WM_KEYDOWN : WM_KEYUP);
  const bool swallowed = callback(HC_ACTION, message,
                                  reinterpret_cast<LPARAM>(&event)) != 0;
  // The hook decides whether Windows receives this edge.
  if (!swallowed) windows_down[key] = down;
  Expect(swallowed == should_swallow,
         down ? "unexpected key-down routing" : "unexpected key-up routing");
}

void Reset(int key, const std::string& name) {
  foreground = stream;
  callback = nullptr;
  windows_down.fill(false);
  raw_registered = old_hook_expired = leave_during_install = false;
  scenario = name + " key=" + std::to_string(key);
  forwarded.clear();
  fullscreen_requests = 0;
  steps.clear();
  next_step = 0;
  finished = std::promise<void>();
}

}  // namespace mock

// Windows declarations are already loaded. Redirect only the capture code's
// OS boundary, including the inline raw-input guard, to the scripted desktop.
#define GetForegroundWindow mock::Foreground
#define GetWindowThreadProcessId mock::WindowProcess
#define GetAsyncKeyState mock::AsyncKey
#define SetWindowsHookExW mock::Install
#define UnhookWindowsHookEx mock::Remove
#define CallNextHookEx mock::NextHook
#define GetRegisteredRawInputDevices mock::Registrations
#define RegisterRawInputDevices mock::Register
#define PeekMessageW mock::Peek
#define SetTimer mock::Timer
#define KillTimer mock::KillTimer
#define PostThreadMessageW mock::Post
#define GetMessageW mock::GetMessage

// Logging is not part of the routing contract and needs no global logger here.
#define _RD_LOG_H_
#define LOG_INFO(...) ((void)0)
#define LOG_WARN(...) ((void)0)
#include "../src/platform/windows/input/keyboard/keyboard_capturer.cpp"

namespace crossdesk {
UINT SendInputOnUserDesktop(const INPUT& input) {
  mock::injected.push_back(input);
  return 1;
}
UINT SendInputOnUserDesktop(INPUT*, UINT) { std::abort(); }
}  // namespace crossdesk

namespace {

void Run(int key, const crossdesk::PressedKeys& inherited = {}) {
  crossdesk::PlatformKeyboardCapturer capturer;
  capturer.InheritWindowKeys(inherited);
  capturer.SetLocalFullscreenCallback([](void*) { ++mock::fullscreen_requests; });
  auto finished = mock::finished.get_future();
  const int result = capturer.Hook(&mock::Forward, nullptr);
  mock::Expect(result == 0, "capture must start");
  if (result != 0) return;
  finished.wait();
  capturer.Unhook();
  mock::Expect(!mock::windows_down[key], "Windows modifier must be released");
  mock::Expect(!mock::forwarded.empty() && !mock::forwarded.back().is_down,
               "remote modifier must be released");
}

}  // namespace

int main() {
  int scenarios = 0;
  for (const int key : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT,
                        VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN}) {
    mock::Reset(key, "captured press and release");
    mock::steps.push_back([=](MSG&) {
      mock::Event(key, true, mock::stream, true);
      mock::Event(key, false, mock::stream, true);
    });
    Run(key);
    ++scenarios;

    for (bool generic_release : {false, true}) {
      mock::Reset(key, "local press bypassed the hook during a focus change");
      mock::steps.push_back([=](MSG&) {
        mock::Event(key, true, mock::stream, true);
        // Focus can leave and return before the capture thread observes it.
        // The input that bypassed the hook still belongs to Windows.
        mock::foreground = mock::local;
        mock::windows_down[key] = true;
        mock::Event(key, false, mock::stream, false, generic_release);
      });
      Run(key);
      ++scenarios;
    }

    for (bool leave : {false, true}) {
      mock::Reset(key, leave ? "focus changes during startup" : "inherited press");
      mock::windows_down[key] = true;
      mock::leave_during_install = leave;
      mock::steps.push_back([=](MSG&) {
        if (leave) mock::Expect(mock::forwarded.empty(),
                               "startup must not forward background modifiers");
        mock::Event(key, false, mock::stream, false, true);
      });
      Run(key);
      ++scenarios;
    }

    for (bool background : {false, true}) {
      // 0: normal renewal, 1: raw input resumed, 2: hook silently expired.
      for (int recovery = 0; recovery < 3; ++recovery) {
        mock::Reset(key, std::string(background ? "background" : "foreground") +
                            " renewal=" + std::to_string(recovery));
        if (!background) mock::windows_down[key] = true;
        mock::steps.push_back([=](MSG& message) {
          if (background) mock::Event(key, true, mock::local, false);
          mock::raw_registered = recovery == 1;
          mock::old_hook_expired = recovery == 2;
          message.message = WM_TIMER;
          message.wParam = 1;
        });
        mock::steps.push_back([=](MSG&) {
          if (background) mock::Expect(mock::forwarded.empty(),
                                       "recovery must not forward background modifiers");
          mock::Event(key, false, mock::stream, false, true);
        });
        Run(key);
        ++scenarios;
      }
    }

    mock::Reset(key, "press missed while hook was unavailable");
    mock::steps.push_back([=](MSG& message) {
      mock::foreground = mock::local;
      mock::windows_down[key] = true;
      mock::old_hook_expired = true;
      message.message = WM_TIMER;
      message.wParam = 1;
    });
    mock::steps.push_back([=](MSG&) {
      mock::Expect(mock::forwarded.empty(),
                   "recovered background press must not be forwarded yet");
      mock::Event(key, false, mock::stream, false);
    });
    Run(key);
    ++scenarios;
  }
  mock::Reset('A', "rapid taps and normal typematic across renewal");
  mock::steps.push_back([](MSG& message) {
    for (int i = 0; i < 300; ++i) {
      mock::Event('A', true, mock::stream, true);
      mock::Event('A', false, mock::stream, true);
    }
    for (int i = 0; i < 8; ++i) mock::Event(VK_BACK, true, mock::stream, true);
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  mock::steps.push_back([](MSG&) { mock::Event(VK_BACK, false, mock::stream, true); });
  Run('A');
  mock::Expect(mock::forwarded.size() == 609, "typematic or taps lost on hook renewal");
  ++scenarios;

  mock::Reset('A', "focus lost without typing into another window");
  mock::steps.push_back([](MSG& message) {
    mock::Event(VK_LCONTROL, true, mock::stream, true);
    mock::Event('A', true, mock::stream, true);
    mock::foreground = mock::local;
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  Run('A');
  mock::Expect(mock::forwarded.size() == 4 && !mock::forwarded[2].is_down &&
               mock::forwarded[2].key_code == 'A' && mock::forwarded[3].key_code == VK_LCONTROL,
               "unobserved release left the old chord held");
  ++scenarios;

  for (const int ctrl : {VK_LCONTROL, VK_RCONTROL}) {
    mock::Reset(ctrl, "local Ctrl+V before the stream hook stops, then remote paste");
    mock::steps.push_back([=](MSG&) {
      mock::Event(ctrl, true, mock::local, false);
      mock::Event('V', true, mock::local, false);
      mock::Event('V', false, mock::local, false);
      mock::Event(ctrl, false, mock::local, false);
      mock::Expect(mock::forwarded.empty(), "local paste leaked to the stream");
      mock::Event(ctrl, true, mock::stream, true);
      mock::Event('V', true, mock::stream, true);
      mock::Event('V', false, mock::stream, true);
      mock::Event(ctrl, false, mock::stream, true);
    });
    Run(ctrl);
    mock::Expect(mock::forwarded.size() == 4 && mock::forwarded[1].key_code == 'V' &&
                 mock::forwarded[1].is_down && !mock::forwarded[2].is_down,
                 "paste after refocusing the stream was lost or duplicated");
    ++scenarios;
  }

  mock::Reset(VK_LCONTROL, "inherited release outside the hook desktop");
  mock::windows_down[VK_LCONTROL] = true;
  mock::steps.push_back([](MSG& message) {
    mock::windows_down[VK_LCONTROL] = false;
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  Run(VK_LCONTROL);
  mock::Expect(mock::forwarded.size() == 2, "missed inherited release survived renewal");
  ++scenarios;

  mock::Reset(VK_NUMPAD1, "Num Lock changed during press");
  mock::steps.push_back([](MSG&) {
    mock::Event(VK_NUMPAD1, true, mock::stream, true, false, 0x4F);
    mock::Event(VK_END, false, mock::stream, true, false, 0x4F);
  });
  Run(VK_NUMPAD1);
  mock::Expect(mock::forwarded.size() == 2 && mock::forwarded[1].key_code == VK_NUMPAD1,
               "changed virtual key stranded the physical key");
  ++scenarios;

  mock::Reset(VK_NUMPAD1, "Num Lock changed before a repeat");
  mock::steps.push_back([](MSG& message) {
    mock::Event(VK_NUMPAD1, true, mock::stream, true, false, 0x4F);
    mock::Event(VK_END, true, mock::stream, true, false, 0x4F);
    mock::Event(VK_END, false, mock::stream, true, false, 0x4F);
    mock::foreground = mock::local;
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  Run(VK_NUMPAD1);
  mock::Expect(mock::forwarded.size() == 3 && mock::forwarded[1].key_code == VK_NUMPAD1 &&
               mock::forwarded[2].key_code == VK_NUMPAD1, "repeat split a single physical press");
  ++scenarios;

  mock::Reset(VK_RETURN, "window Enter inherited before a keypad repeat");
  mock::windows_down[VK_RETURN] = true;
  mock::steps.push_back([](MSG& message) {
    mock::Event(VK_RETURN, true, mock::stream, true, false, 0xE01C);
    mock::Event(VK_RETURN, false, mock::stream, false, false, 0xE01C);
    mock::foreground = mock::local;
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  Run(VK_RETURN, {{VK_RETURN, {VK_RETURN, 0x1C, false}}});
  mock::Expect(mock::forwarded.size() == 2 && !mock::forwarded[0].extended &&
               !mock::forwarded[1].extended, "inherited Enter became two keys after a repeat");
  ++scenarios;

  mock::Reset('W', "inherited W released outside the hook desktop");
  mock::windows_down['W'] = true;
  mock::steps.push_back([](MSG& message) {
    mock::windows_down['W'] = false;
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  Run('W', {{'W', {'W', 0x11, false}}});
  mock::Expect(mock::forwarded.size() == 1, "missed window release survived renewal");
  ++scenarios;

  mock::Reset(VK_RETURN, "overlapping Enter keys");
  mock::steps.push_back([](MSG& message) {
    mock::Event(VK_RETURN, true, mock::stream, true, false, 0x1C);
    mock::Event(VK_RETURN, true, mock::stream, true, false, 0xE01C);
    mock::Event(VK_RETURN, false, mock::stream, true, false, 0x1C);
    mock::foreground = mock::local;
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  Run(VK_RETURN);
  mock::Expect(mock::forwarded.size() == 4 && mock::forwarded[3].extended,
               "focus loss did not release keypad Enter");
  ++scenarios;

  for (bool first_extended : {false, true}) {
    mock::Reset(VK_LEFT, "dedicated Left and numpad 4 with Num Lock off");
    mock::steps.push_back([=](MSG& message) {
      mock::Event(VK_LEFT, true, mock::stream, true, false, 0xE04B);
      mock::Event(VK_LEFT, true, mock::stream, true, false, 0x4B);
      mock::Event(VK_LEFT, false, mock::stream, true, false, first_extended ? 0xE04B : 0x4B);
      mock::foreground = mock::local;
      message.message = WM_TIMER;
      message.wParam = 1;
    });
    Run(VK_LEFT);
    mock::Expect(mock::forwarded.size() == 4 && mock::forwarded[2].extended == first_extended &&
                 mock::forwarded[3].extended != first_extended, "lost the other navigation key");
    ++scenarios;
  }

  mock::Reset('W', "long window press during hook startup");
  mock::windows_down['W'] = true;
  mock::steps.push_back([](MSG& message) {
    mock::Expect(mock::forwarded.empty(), "inherited W replayed on startup");
    mock::Event(VK_LMENU, true, mock::stream, true);
    mock::Event(VK_TAB, true, mock::stream, true, false, 0x0F, 10, true);
    mock::Event(VK_TAB, false, mock::stream, true, false, 0x0F, 11, true);
    mock::Event(VK_LMENU, false, mock::stream, true);
    mock::Event('W', true, mock::stream, true, false, 0x11);
    message.message = WM_TIMER;
    message.wParam = 1;
  });
  mock::steps.push_back([](MSG&) { mock::Event('W', false, mock::stream, false, false, 0x11); });
  Run('W', {{'W', {'W', 0x11, false}}});
  mock::Expect(mock::forwarded.size() == 6 && mock::forwarded[4].is_down &&
               mock::forwarded[5].key_code == 'W', "handoff lost Alt+Tab, a repeat or release");
  ++scenarios;

  for (bool released : {false, true}) {
    mock::Reset(VK_LCONTROL, "window Ctrl handed to hook");
    mock::windows_down[VK_LCONTROL] = !released;
    mock::steps.push_back([=](MSG&) {
      if (!released) mock::Event(VK_LCONTROL, false, mock::stream, false);
    });
    Run(VK_LCONTROL, {{VK_LCONTROL, {VK_LCONTROL, 0x1D, false}}});
    mock::Expect(mock::forwarded.size() == 1, "Ctrl duplicated or stranded at handoff");
    ++scenarios;
  }

  mock::Reset(VK_PACKET, "overlapping Unicode packet units");
  mock::steps.push_back([](MSG&) {
    for (bool down : {true, false}) {
      mock::Event(VK_PACKET, down, mock::stream, true, false, 0x4E2D);
      mock::Event(VK_PACKET, down, mock::stream, true, false, 0x6587);
    }
  });
  Run(VK_PACKET);
  mock::Expect(mock::forwarded.size() == 4 && mock::forwarded[2].scan_code == 0x4E2D &&
               mock::forwarded[3].scan_code == 0x6587, "Unicode packet releases were mixed");
  ++scenarios;

  for (bool altgr : {false, true}) {
    mock::Reset('F', altgr ? "AltGr+F" : "Ctrl+Alt+F");
    mock::steps.push_back([=](MSG&) {
      mock::Event(VK_LCONTROL, true, mock::stream, true, false, 0x1D, 10);
      mock::Event(VK_RMENU, true, mock::stream, true, false, 0xE038, altgr ? 10 : 20, true);
      for (bool down : {true, true, false})
        mock::Event('F', down, mock::stream, true, false, 0x21, 30, true);
      mock::Event(VK_RMENU, false, mock::stream, true, false, 0xE038, 40, true);
      mock::Event(VK_LCONTROL, false, mock::stream, true);
    });
    Run('F');
    mock::Expect(mock::fullscreen_requests == (altgr ? 0 : 1) &&
                 mock::forwarded.size() == (altgr ? 7u : 4u), "shortcut consumed AltGr or leaked F");
    ++scenarios;
  }

  mock::Reset(VK_PACKET, "Unicode and extended key injection");
  crossdesk::PlatformKeyboardCapturer injector;
  mock::Expect(injector.SendKeyboardCommand(VK_PACKET, false, 0, false) == -1 &&
               injector.SendKeyboardCommand(VK_PACKET, true, 0x10000, false) == -1 &&
               mock::injected.empty(), "malformed Unicode unit reached SendInput");
  for (bool down : {true, false}) {
    injector.SendKeyboardCommand(VK_PACKET, down, 0x4E2D, false);
    injector.SendKeyboardCommand(VK_RETURN, down, 0x1C, true);
  }
  mock::Expect(mock::injected.size() == 4 && mock::injected[0].ki.wScan == 0x4E2D &&
               mock::injected[0].ki.dwFlags == KEYEVENTF_UNICODE &&
               mock::injected[2].ki.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP) &&
               mock::injected[3].ki.dwFlags == (KEYEVENTF_EXTENDEDKEY | KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP),
               "Unicode or extended release used incorrect SendInput flags");
  ++scenarios;
  std::cout << scenarios << " keyboard capture scenarios: "
            << (mock::ok ? "PASS" : "FAIL") << '\n';
  return mock::ok ? 0 : 1;
}
