#include <display_stream_id.h>
#include "runtime/device_access_password.h"
#include <ctime>
#include "adb_path.h"
#include "runtime/account_endpoints.h"
#include "runtime/enrollment_qr.h"
#include "application/gui_application.h"
#include "version_checker/release_channel.h"
#include "application/login_launch_policy.h"

#include <SDL3/SDL.h>
#include <openssl/rand.h>
#include <remote_action.h>
#include <slint.h>
#include <tinyfiledialogs.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "crossdesk_ui.h"
#include "fa_solid_900.h"
#include "features/about/about_catalog.h"
#include "features/feedback/diagnostic_export.h"
#include "features/file_transfer/transfer_notification_layout.h"
#include "features/file_transfer/transfer_notification_state.h"
#include "features/file_transfer/file_browser_window.h"
#include "features/gallery/gallery_fullscreen_transition.h"
#include "features/gallery/gallery_window_state.h"
#include "features/gallery/gallery_workspace.h"
#include "features/gallery/preview_bandwidth.h"
#include "features/gallery/preview_resolution.h"
#include "features/input/pointer_motion.h"
#include "features/input/stream_keyboard_focus.h"
#include "filesystem_utf8.h"
#include "localization.h"
#include "platform.h"
#ifndef __OHOS__
#include "platform/instance_activation.h"
#endif
#include "platform/video_renderer.h"
#include "rendering/slint_video_presenter.h"
#include "rendering/video_geometry.h"
#include "rendering/video_frame_diagnostics.h"
#include "runtime/privacy_control_state.h"
#if _WIN32
#include <windows.h>

#include "platform/windows/gui/folder_dialog.h"
#include "platform/windows/gui/slint_backend.h"
#include "platform/windows/gui/session_end_observer.h"
#include "platform/windows/gui/tray/win_tray.h"
#include "platform/windows/gui/window_fullscreen_shortcut.h"
#include "platform/windows/gui/window_icons.h"
#include "platform/windows/gui/window_taskbar.h"
#include "platform/windows/runtime_daemon.h"
#include "platform/windows/service/autostart_control.h"
#include "platform/windows/service/interactive_desktop.h"
#include "platform/windows/service/unattended_config.h"
#elif defined(__APPLE__)
#include "platform/macos/gui/tray/mac_tray.h"
#include "platform/macos/gui/video_frame_scheduler.h"
#include "platform/window_drag.h"
#elif defined(__OHOS__)
#include "platform/harmony/harmony_autostart.h"
#include "platform/harmony/gui/tray/harmony_tray.h"
#include "platform/harmony/gui/window_state.h"
#include "tools/file_transfer.h"
#elif (defined(__linux__) && !defined(__OHOS__))
#include <GL/gl.h>
#include <X11/Xatom.h>
#include <X11/Xcursor/Xcursor.h>
#include <X11/Xlib.h>
#include <unistd.h>

#include "platform/linux/gui/cuda_graphics.h"
#include "platform/linux/gui/tray/linux_tray.h"
#include "platform/linux/gui/wayland_activation.h"
#include "platform/linux/headless/headless_console.h"
// Xlib defines Status as a macro, which collides with UpdateChecker::Status.
#undef Status
#endif
#include "rd_log.h"
#include "server_window_state.h"
#include "signal_server_settings.h"
#include <minirtc.h>
#include "ui/announcement_text.h"
#include "ui/model_update.h"
#include "ui/release_notes_text.h"
#include "ui/ui_localization.h"
#include "update_checker.h"
#if CROSSDESK_HAS_UPDATER
#include "updater/update_controller.h"
#endif
#include "window_geometry.h"
#include "window_presentation.h"

namespace crossdesk {
namespace {

using namespace std::chrono_literals;

bool SupportsControlHandCursor([[maybe_unused]] const slint::Window& window) {
#if defined(_WIN32)
  return LoadCursorW(nullptr, IDC_HAND) != nullptr;
#elif defined(__linux__) && !defined(__OHOS__)
  // Match winit's pointer aliases, without using any move/grab fallback.
  constexpr const char* names[] = {"pointer", "hand2", "hand1", "hand",
                                  "pointing_hand"};
  if (window.wayland_surface()) {
    const char* theme = std::getenv("XCURSOR_THEME");
    for (const char* name : names) {
      if (auto* images = XcursorLibraryLoadImages(name, theme, 24)) {
        const bool available = images->nimage > 0;
        XcursorImagesDestroy(images);
        if (available) return true;
      }
    }
    return false;
  }
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display{
      XOpenDisplay(nullptr), XCloseDisplay};
  if (!display) return false;
  for (const char* name : names) {
    const Cursor cursor = XcursorLibraryLoadCursor(display.get(), name);
    if (cursor != None) {
      XFreeCursor(display.get(), cursor);
      return true;
    }
  }
  return false;
#else
  // AppKit supplies pointingHandCursor; other adapters resolve pointer.
  return true;
#endif
}

std::optional<std::string> GenerateRandomPassword(std::string_view current) {
  constexpr std::string_view alphabet =
      "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  constexpr auto unbiased_limit = 256 - 256 % alphabet.size();
  std::string password;
  do {
    password.clear();
    while (password.size() < 6) {
      unsigned char value;
      if (RAND_bytes(&value, sizeof(value)) != 1) {
        return std::nullopt;
      }
      // Reject the incomplete bucket so every character is equally likely.
      if (value < unbiased_limit) {
        password.push_back(alphabet[value % alphabet.size()]);
      }
    }
  } while (password == current ||
           password.find_first_not_of("0123456789") == std::string::npos);
  return password;
}

std::string CreatePasswordChangeRequestId(uint64_t sequence) {
  const auto timestamp = std::chrono::system_clock::now()
                             .time_since_epoch()
                             .count();
  std::random_device random;
  return std::to_string(timestamp) + "-" + std::to_string(random()) + "-" +
         std::to_string(sequence);
}

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
bool HasNonEmptyEnvironmentVariable(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0';
}

class ScopedUnsetEnvironmentVariable {
 public:
  explicit ScopedUnsetEnvironmentVariable(const char* name) : name_(name) {
    if (const char* value = std::getenv(name_)) {
      original_value_ = value;
    }
    unsetenv(name_);
  }

  ~ScopedUnsetEnvironmentVariable() {
    if (original_value_) {
      setenv(name_, original_value_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

  ScopedUnsetEnvironmentVariable(const ScopedUnsetEnvironmentVariable&) =
      delete;
  ScopedUnsetEnvironmentVariable& operator=(
      const ScopedUnsetEnvironmentVariable&) = delete;

 private:
  const char* name_;
  std::optional<std::string> original_value_;
};

::Window X11GetActiveWindow(Display* display) {
  if (!display) {
    return 0;
  }

  const ::Window root = DefaultRootWindow(display);
  const Atom active_window_atom =
      XInternAtom(display, "_NET_ACTIVE_WINDOW", True);
  if (active_window_atom != None) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long item_count = 0;
    unsigned long bytes_after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(display, root, active_window_atom, 0, 1, False,
                           XA_WINDOW, &actual_type, &actual_format, &item_count,
                           &bytes_after, &data) == Success &&
        actual_type == XA_WINDOW && actual_format == 32 && item_count == 1 &&
        data) {
      const ::Window active_window = *reinterpret_cast<const ::Window*>(data);
      XFree(data);
      return active_window;
    }
    if (data) {
      XFree(data);
    }
  }

  ::Window focused_window = 0;
  int revert_to = RevertToNone;
  XGetInputFocus(display, &focused_window, &revert_to);
  return focused_window == None || focused_window == PointerRoot
             ? 0
             : focused_window;
}

std::optional<unsigned long> X11GetWindowProcessId(Display* display,
                                                   ::Window x11_window) {
  if (!display || !x11_window) {
    return std::nullopt;
  }

  const Atom process_id_atom = XInternAtom(display, "_NET_WM_PID", True);
  if (process_id_atom == None) {
    return std::nullopt;
  }

  Atom actual_type = None;
  int actual_format = 0;
  unsigned long item_count = 0;
  unsigned long bytes_after = 0;
  unsigned char* data = nullptr;
  const int status = XGetWindowProperty(
      display, x11_window, process_id_atom, 0, 1, False, XA_CARDINAL,
      &actual_type, &actual_format, &item_count, &bytes_after, &data);
  if (status != Success || actual_type != XA_CARDINAL || actual_format != 32 ||
      item_count != 1 || !data) {
    if (data) {
      XFree(data);
    }
    return std::nullopt;
  }

  const auto process_id = *reinterpret_cast<const unsigned long*>(data);
  XFree(data);
  return process_id;
}

bool X11WindowMatches(Display* display, ::Window x11_window,
                      const slint::Window& slint_window) {
  if (!display || !x11_window) {
    return false;
  }

  XWindowAttributes attributes;
  if (!XGetWindowAttributes(display, x11_window, &attributes)) {
    return false;
  }

  int root_x = 0;
  int root_y = 0;
  ::Window child = 0;
  if (!XTranslateCoordinates(display, x11_window, DefaultRootWindow(display), 0,
                             0, &root_x, &root_y, &child)) {
    return false;
  }

  const auto position = slint_window.position();
  const auto size = slint_window.size();
  constexpr int kGeometryTolerance = 4;
  return std::abs(root_x - position.x) <= kGeometryTolerance &&
         std::abs(root_y - position.y) <= kGeometryTolerance &&
         std::abs(attributes.width - static_cast<int>(size.width)) <=
             kGeometryTolerance &&
         std::abs(attributes.height - static_cast<int>(size.height)) <=
             kGeometryTolerance;
}

std::string X11WindowTitle(Display* display, ::Window window) {
  if (!display || !window) return {};
  unsigned char* name = nullptr;
  unsigned long length = 0, remaining = 0;
  Atom type = None;
  int format = 0;
  XGetWindowProperty(display, window, XInternAtom(display, "_NET_WM_NAME", False),
                     0, 1024, False, XInternAtom(display, "UTF8_STRING", False),
                     &type, &format, &length, &remaining, &name);
  const std::string title = name && format == 8
      ? std::string(reinterpret_cast<char*>(name), length) : std::string{};
  if (name) XFree(name);
  return title;
}

bool X11ActivateWindow(Display* display, std::string_view title) {
  if (!display) return false;
  Atom type = None;
  int format = 0;
  unsigned long count = 0, remaining = 0;
  unsigned char* data = nullptr;
  const auto root = DefaultRootWindow(display);
  if (XGetWindowProperty(display, root, XInternAtom(display, "_NET_CLIENT_LIST", False),
                         0, 4096, False, XA_WINDOW, &type, &format, &count,
                         &remaining, &data) != Success || !data) {
    if (data) XFree(data);
    return false;
  }
  bool activated = false;
  if (type == XA_WINDOW && format == 32) {
    const auto* windows = reinterpret_cast<const ::Window*>(data);
    for (unsigned long i = 0; i < count; ++i) {
      if (X11GetWindowProcessId(display, windows[i]) !=
          static_cast<unsigned long>(getpid())) continue;
      if (X11WindowTitle(display, windows[i]) != title) continue;
      XEvent event{};
      event.xclient.type = ClientMessage;
      event.xclient.window = windows[i];
      event.xclient.message_type = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
      event.xclient.format = 32;
      event.xclient.data.l[0] = 1;
      event.xclient.data.l[1] = CurrentTime;
      activated = XSendEvent(display, root, False,
                             SubstructureRedirectMask | SubstructureNotifyMask,
                             &event) != 0;
      XFlush(display);
      break;
    }
  }
  XFree(data);
  return activated;
}

#endif

#if _WIN32
HICON LoadSlintTrayIcon() {
  HMODULE module = GetModuleHandleW(nullptr);
  HICON icon = reinterpret_cast<HICON>(
      LoadImageW(module, L"IDI_ICON1", IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
  return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}
#endif

slint::SharedString UiText(std::string_view value) {
  return slint::SharedString(value);
}

slint::SharedString LocalDateTime(int64_t seconds) {
  const auto timestamp = static_cast<std::time_t>(seconds);
  std::tm local{};
#ifdef _WIN32
  if (localtime_s(&local, &timestamp) != 0) return {};
#else
  if (!localtime_r(&timestamp, &local)) return {};
#endif
  char date[32]{};
  std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &local);
  return UiText(date);
}

std::vector<std::string> ReservedGroupNames(int language) {
  return {localization::Literal("全部设备", language),
          localization::Literal("未分组", language)};
}

const char* GroupNameErrorMessage(gallery::Workspace::GroupNameError error) {
  using Error = gallery::Workspace::GroupNameError;
  switch (error) {
    case Error::kOk: return nullptr;
    case Error::kEmpty: return "请输入分组名称";
    case Error::kTooLong: return "分组名称过长";
    case Error::kReserved: return "不能使用系统保留分组名称";
    case Error::kDuplicate: return "分组名称已存在";
    case Error::kNotFound: return "此分组已更名或删除，请重新选择。";
  }
  return "保存失败，请重试";
}

slint::SharedString TrustFingerprint(std::string fingerprint) {
  for (size_t i = 8; i < fingerprint.size(); i += 9) fingerprint.insert(i, " ");
  return UiText(fingerprint);
}

ui::TrustedDeviceEntry TrustRow(const TrustedDevices::Device& device,
                               const std::string& remote = {}) {
  auto id = device.device_id;
  if (id.rfind("C-", 0) == 0) id.erase(0, 2);
  return {UiText(remote), UiText(device.public_key),
      UiText(device.name.empty() ? id : device.name), UiText(id), {}};
}

void RegisterFontAwesome(slint::Window& window) {
  if (const auto error = window.window_handle().register_font_from_data(
          fa_solid_900_ttf, fa_solid_900_ttf_len)) {
    LOG_ERROR("Failed to register Font Awesome for Slint window: {}",
              error->data());
  }
}

std::string FormatPeerId(const char* id) {
  if (!id) {
    return {};
  }
  std::string compact(id);
  if (compact.size() != 9) {
    return compact;
  }
  compact.insert(3, " ");
  compact.insert(7, " ");
  return compact;
}

std::string FormatRemotePeerIdInput(std::string_view input) {
  std::string digits = gallery::Workspace::NormalizeId(std::string(input));
  digits.erase(std::remove_if(digits.begin(), digits.end(),
                              [](unsigned char c) {
                                return c < '0' || c > '9';
                              }),
               digits.end());
  if (digits.size() > 9) {
    digits.resize(9);
  }
  if (digits.size() > 3) {
    digits.insert(3, " ");
  }
  if (digits.size() > 7) {
    digits.insert(7, " ");
  }
  return digits;
}

std::string CompactPeerId(std::string id) {
  return gallery::Workspace::NormalizeId(id);
}

std::string Trim(std::string value) {
  const auto first =
      std::find_if_not(value.begin(), value.end(),
                       [](unsigned char ch) { return std::isspace(ch) != 0; });
  const auto last =
      std::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
      }).base();
  if (first >= last) {
    return {};
  }
  return std::string(first, last);
}

std::string DecodeDroppedPath(std::string text) {
  const size_t line_end = text.find_first_of("\r\n");
  if (line_end != std::string::npos) {
    text.resize(line_end);
  }
  text = Trim(std::move(text));
  if (text.rfind("file://localhost/", 0) == 0) {
    text.erase(0, 16);
    text.insert(text.begin(), '/');
  } else if (text.rfind("file://", 0) == 0) {
    text.erase(0, 7);
  }

  std::string decoded;
  decoded.reserve(text.size());
  auto hex_value = [](char value) -> int {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size()) {
      const int high = hex_value(text[i + 1]);
      const int low = hex_value(text[i + 2]);
      if (high >= 0 && low >= 0) {
        decoded.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    decoded.push_back(text[i]);
  }
#if defined(_WIN32)
  if (decoded.size() >= 3 && decoded[0] == '/' &&
      std::isalpha(static_cast<unsigned char>(decoded[1])) &&
      decoded[2] == ':') {
    decoded.erase(decoded.begin());
  }
#endif
  return decoded;
}

std::optional<int> ParsePort(const slint::SharedString& text) {
  const std::string value(text);
  int port = 0;
  const auto [end, error] =
      std::from_chars(value.data(), value.data() + value.size(), port);
  if (error != std::errc{} || end != value.data() + value.size() || port <= 0 ||
      port > 65535) {
    return std::nullopt;
  }
  return port;
}

std::string ConnectionStatusText(MiniRtcConnectionStatus status, int language) {
  switch (status) {
    case MiniRtcConnectionStatus::MiniRtcConnectionConnected:
      return localization::p2p_connected[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionConnecting:
      return localization::p2p_connecting[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionGathering:
      return localization::p2p_gathering[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionDisconnected:
      return localization::p2p_disconnected[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionNoSuchTransmissionId:
      return localization::no_such_id[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionIncorrectPassword:
      return localization::reinput_password[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionClosed:
      return localization::p2p_closed[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionRemoteUnavailable:
      return localization::device_offline[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionFailed:
    default:
      return localization::p2p_failed[language];
  }
}

std::string FormatResolution(int width, int height) {
  return std::to_string(width) + " × " + std::to_string(height);
}

std::string FormatBitrate(uint32_t bits_per_second) {
  char text[48];
  if (bits_per_second < 1000) {
    std::snprintf(text, sizeof(text), "%u bps", bits_per_second);
  } else if (bits_per_second < 1000000) {
    std::snprintf(text, sizeof(text), "%u kbps", bits_per_second / 1000);
  } else {
    std::snprintf(text, sizeof(text), "%.1f Mbps", bits_per_second / 1000000.0);
  }
  return text;
}

std::string FormatTransferRate(uint32_t bits_per_second) {
  return bits_per_second == 0 ? std::string{} : FormatBitrate(bits_per_second);
}

std::string FormatLossRate(float loss_rate) {
  if (loss_rate < 0.01f) {
    return "0%";
  }
  char text[24];
  std::snprintf(text, sizeof(text), "%.0f%%", loss_rate * 100.0f);
  return text;
}

std::string FormatFileSize(uint64_t bytes) {
  char text[48];
  if (bytes < 1024) {
    std::snprintf(text, sizeof(text), "%llu B",
                  static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024 * 1024) {
    std::snprintf(text, sizeof(text), "%.2f KB", bytes / 1024.0);
  } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
    std::snprintf(text, sizeof(text), "%.2f MB", bytes / (1024.0 * 1024.0));
  } else {
    std::snprintf(text, sizeof(text), "%.2f GB",
                  bytes / (1024.0 * 1024.0 * 1024.0));
  }
  return text;
}

uint32_t DecodeFirstUtf8CodePoint(const std::string& text) {
  if (text.empty()) {
    return 0;
  }
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  if (bytes[0] < 0x80) {
    return bytes[0];
  }
  if ((bytes[0] & 0xE0) == 0xC0 && text.size() >= 2) {
    return ((bytes[0] & 0x1F) << 6) | (bytes[1] & 0x3F);
  }
  if ((bytes[0] & 0xF0) == 0xE0 && text.size() >= 3) {
    return ((bytes[0] & 0x0F) << 12) | ((bytes[1] & 0x3F) << 6) |
           (bytes[2] & 0x3F);
  }
  if ((bytes[0] & 0xF8) == 0xF0 && text.size() >= 4) {
    return ((bytes[0] & 0x07) << 18) | ((bytes[1] & 0x3F) << 12) |
           ((bytes[2] & 0x3F) << 6) | (bytes[3] & 0x3F);
  }
  return 0;
}

int SlintKeyToWindowsVk(const std::string& text) {
  const uint32_t key = DecodeFirstUtf8CodePoint(text);
  if (key >= 'a' && key <= 'z') {
    return static_cast<int>(key - 'a' + 'A');
  }
  if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
    return static_cast<int>(key);
  }
  if (key >= 0xF704 && key <= 0xF71B) {
    return 0x70 + static_cast<int>(key - 0xF704);
  }

  switch (key) {
    case 0x08:
      return 0x08;
    case 0x09:
    case 0x19:
      return 0x09;
    case 0x0A:
      return 0x0D;
    case 0x1B:
      return 0x1B;
    case 0x7F:
      return 0x2E;
    case 0x10:
      return 0xA0;
    case 0x15:
      return 0xA1;
#ifdef __APPLE__
    // Slint reports Command as Control and Control as Meta on macOS.
    // Match native capture before the per-session Ctrl/Command swap.
    case 0x11:
      return 0x5B;
    case 0x16:
      return 0x5C;
    case 0x17:
      return 0xA2;
    case 0x18:
      return 0xA3;
#else
    case 0x11:
      return 0xA2;
    case 0x16:
      return 0xA3;
    case 0x17:
      return 0x5B;
    case 0x18:
      return 0x5C;
#endif
    case 0x12:
      return 0xA4;
    case 0x13:
      return 0xA5;
    case 0x14:
      return 0x14;
    case 0x20:
      return 0x20;
    case 0xF700:
      return 0x26;
    case 0xF701:
      return 0x28;
    case 0xF702:
      return 0x25;
    case 0xF703:
      return 0x27;
    case 0xF727:
      return 0x2D;
    case 0xF729:
      return 0x24;
    case 0xF72B:
      return 0x23;
    case 0xF72C:
      return 0x21;
    case 0xF72D:
      return 0x22;
    case 0xF72F:
      return 0x91;
    case 0xF730:
      return 0x13;
    case 0xF731:
      return 0x2C;
    case 0xF734:
      return 0xB2;
    case 0xF735:
      return 0x5D;
    case 0xF748:
      return 0xA6;
    case ';':
    case ':':
      return 0xBA;
    case '\'':
    case '"':
      return 0xDE;
    case '`':
    case '~':
      return 0xC0;
    case ',':
    case '<':
      return 0xBC;
    case '.':
    case '>':
      return 0xBE;
    case '/':
    case '?':
      return 0xBF;
    case '\\':
    case '|':
      return 0xDC;
    case '[':
    case '{':
      return 0xDB;
    case ']':
    case '}':
      return 0xDD;
    case '-':
    case '_':
      return 0xBD;
    case '=':
    case '+':
      return 0xBB;
    case '!':
      return '1';
    case '@':
      return '2';
    case '#':
      return '3';
    case '$':
      return '4';
    case '%':
      return '5';
    case '^':
      return '6';
    case '&':
      return '7';
    case '*':
      return '8';
    case '(':
      return '9';
    case ')':
      return '0';
    default:
      return -1;
  }
}

struct WindowDragState {
  bool active = false;
  bool use_global_pointer = false;
  float pointer_start_x = 0;
  float pointer_start_y = 0;
  float last_local_x = 0;
  float last_local_y = 0;
  float global_to_physical_scale = 1;
  slint::PhysicalPosition window_start;
  slint::PhysicalPosition last_target;
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  std::unique_ptr<Display, decltype(&XCloseDisplay)> x11_display{nullptr,
                                                              XCloseDisplay};
  slint::Timer pointer_timer;
#endif

  bool ReadGlobalPointer(float* x, float* y) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver && std::strcmp(driver, "x11") == 0) {
      // Slint can dispatch motion before SDL pumps its XInput2 events, and
      // pointer warps do not emit raw motion at all. Query X11 directly so
      // dragging never depends on SDL's cached global pointer position.
      if (!x11_display) {
        x11_display.reset(XOpenDisplay(nullptr));
      }
      if (!x11_display) {
        return false;
      }
      ::Window root, child;
      int root_x, root_y, local_x, local_y;
      unsigned int buttons;
      if (!XQueryPointer(x11_display.get(), DefaultRootWindow(x11_display.get()),
                         &root, &child, &root_x, &root_y, &local_x, &local_y,
                         &buttons)) {
        return false;
      }
      *x = static_cast<float>(root_x);
      *y = static_cast<float>(root_y);
      return true;
    }
#endif
    SDL_GetGlobalMouseState(x, y);
    return true;
  }
};

bool CanUseGlobalPointerPosition() {
  const char* driver = SDL_GetCurrentVideoDriver();
  if (driver == nullptr) {
    return false;
  }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Wayland deliberately does not expose global pointer coordinates or allow
  // clients to position top-level windows.
  return std::strcmp(driver, "wayland") != 0;
#else
  return true;
#endif
}

// Place the native cursor in the stream's client area so Slint hit-tests its
// ordinary controls at the same position as the scaled video cursor.
bool PlaceStreamControlPointer(const slint::Window& window, float x, float y) {
#if defined(_WIN32)
  const HWND hwnd = window.win32_hwnd();
  if (!hwnd || GetForegroundWindow() != hwnd) return false;
  RECT client{};
  POINT current{};
  if (!GetClientRect(hwnd, &client) || IsRectEmpty(&client) || !GetCursorPos(&current) ||
      GetAncestor(WindowFromPoint(current), GA_ROOT) != hwnd ||
      !ScreenToClient(hwnd, &current) || !PtInRect(&client, current)) return false;
  const float scale = window.scale_factor();
  POINT target{std::clamp(std::lround(x * scale), client.left, client.right - 1),
               std::clamp(std::lround(y * scale), client.top, client.bottom - 1)};
  return ClientToScreen(hwnd, &target) && GetAncestor(WindowFromPoint(target), GA_ROOT) == hwnd &&
         SetCursorPos(target.x, target.y) && GetCursorPos(&current) &&
         current.x == target.x && current.y == target.y;
#elif defined(__APPLE__)
  const float scale = window.scale_factor();
  return PlaceMacStreamControlPointer(window.appkit_view(), x * scale, y * scale);
#elif defined(__linux__) && !defined(__OHOS__)
  if (window.wayland_surface()) return false;
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(XOpenDisplay(nullptr), XCloseDisplay);
  if (!display) return false;
  const auto active = X11GetActiveWindow(display.get());
  if (!X11WindowMatches(display.get(), active, window) ||
      X11GetWindowProcessId(display.get(), active) != static_cast<unsigned long>(getpid()))
    return false;
  const auto size = window.size();
  if (!size.width || !size.height) return false;
  const float scale = window.scale_factor();
  const int px = std::clamp<long>(std::lround(x * scale), 0, size.width - 1);
  const int py = std::clamp<long>(std::lround(y * scale), 0, size.height - 1);
  // Specifying the source window also limits the warp to its visible area.
  XWarpPointer(display.get(), active, active, 0, 0, 0, 0, px, py);
  ::Window root, child;
  int root_x, root_y, client_x, client_y;
  unsigned int buttons;
  return XQueryPointer(display.get(), active, &root, &child, &root_x, &root_y,
                       &client_x, &client_y, &buttons) && client_x == px && client_y == py;
#else
  return false;
#endif
}

constexpr int kWaylandTitlebarLogicalHeight = 32;

SDL_DisplayID DisplayForSlintWindow(const slint::Window& window) {
  const auto position = window.position();
  const auto size = window.size();
#if defined(__APPLE__)
  const float scale = std::max(window.scale_factor(), 0.01f);
  const SDL_Point center{
      static_cast<int>(
          std::lround(position.x / scale + size.width / (2.0f * scale))),
      static_cast<int>(
          std::lround(position.y / scale + size.height / (2.0f * scale)))};
#else
  const SDL_Point center{
      position.x + static_cast<int>(size.width / 2),
      position.y + static_cast<int>(size.height / 2)};
#endif
  const SDL_DisplayID display = SDL_GetDisplayForPoint(&center);
  return display != 0 ? display : SDL_GetPrimaryDisplay();
}

#if !defined(__APPLE__)
window_geometry::PhysicalSize PhysicalWindowSize(const slint::Window& window,
                                                 float logical_width,
                                                 float logical_height) {
  const auto size = window.size();
  if (size.width > 0 && size.height > 0) {
    return {static_cast<int>(size.width), static_cast<int>(size.height)};
  }

  const float scale = std::max(window.scale_factor(), 0.01f);
  return {std::max(1, static_cast<int>(std::lround(logical_width * scale))),
          std::max(1, static_cast<int>(std::lround(logical_height * scale)))};
}

window_geometry::PhysicalRect PhysicalDisplayBounds(const SDL_Rect& bounds) {
  return {bounds.x, bounds.y, bounds.w, bounds.h};
}
#endif

bool PositionWindowAtCenter(slint::Window& window, const slint::Window& anchor,
                            float logical_width, float logical_height) {
  if (!CanUseGlobalPointerPosition()) {
    return false;
  }

  const SDL_DisplayID display = DisplayForSlintWindow(anchor);
  SDL_Rect usable_bounds{};
  if (display == 0 || !SDL_GetDisplayUsableBounds(display, &usable_bounds)) {
    LOG_WARN("Unable to obtain usable display bounds for stream window: {}",
             SDL_GetError());
    return false;
  }

#if defined(__APPLE__)
  const float target_x =
      static_cast<float>(usable_bounds.x) +
      std::max(0.0f, (usable_bounds.w - logical_width) / 2.0f);
  const float target_y =
      static_cast<float>(usable_bounds.y) +
      std::max(0.0f, (usable_bounds.h - logical_height) / 2.0f);
  window.set_position(
      slint::LogicalPosition(slint::Point<float>{target_x, target_y}));
#else
  const auto target = window_geometry::CenteredPosition(
      PhysicalDisplayBounds(usable_bounds),
      PhysicalWindowSize(window, logical_width, logical_height));
  window.set_position(slint::PhysicalPosition(
      slint::Point<int32_t>{target.x, target.y}));
#endif
  return true;
}

template <typename WindowHandle>
void DragWindow(WindowHandle& component, int phase, float mouse_x,
                float mouse_y, WindowDragState& state) {
  if (phase == 1) {
#if defined(__APPLE__)
    // Let AppKit run the native move loop. This preserves macOS window
    // snapping, Spaces, multi-display, and high-DPI behavior without manually
    // updating the window position for every pointer event.
    if (!StartNativeWindowDrag()) {
      LOG_WARN("Unable to start native macOS window drag");
    }
    state.active = false;
    return;
#endif
    auto& window = component->window();
    state.active = true;
    state.last_local_x = mouse_x;
    state.last_local_y = mouse_y;
    state.window_start = window.position();
    state.last_target = state.window_start;
    state.use_global_pointer =
        CanUseGlobalPointerPosition() &&
        state.ReadGlobalPointer(&state.pointer_start_x, &state.pointer_start_y);
    if (state.use_global_pointer) {
#if defined(__APPLE__)
      // Cocoa reports global pointer positions in logical screen points,
      // while Slint/winit accepts physical window positions.
      state.global_to_physical_scale = window.scale_factor();
#else
      state.global_to_physical_scale = 1.0f;
#endif
    }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    if (state.use_global_pointer && state.x11_display) {
      // Moving the window can leave consecutive pointer events at identical
      // local coordinates, so Slint need not emit another TouchArea::moved.
      // Follow the global pointer throughout the drag, including those moves.
      state.pointer_timer.start(
          slint::TimerMode::Repeated, std::chrono::milliseconds(16),
          [weak = slint::ComponentWeakHandle(component), &state] {
            if (auto window = weak.lock()) {
              DragWindow(*window, 2, 0, 0, state);
            } else {
              state.active = false;
              state.pointer_timer.stop();
            }
          });
    }
#endif
    return;
  }
  if (phase == 0) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    state.pointer_timer.stop();
    if (state.use_global_pointer && state.x11_display) {
      DragWindow(component, 2, mouse_x, mouse_y, state);
    }
#endif
    state.active = false;
    return;
  }
  if (!state.active || phase != 2) {
    return;
  }

  auto& window = component->window();
  if (state.use_global_pointer) {
    float pointer_x = 0;
    float pointer_y = 0;
    if (!state.ReadGlobalPointer(&pointer_x, &pointer_y)) {
      return;
    }
    const int delta_x = static_cast<int>(std::lround(
        (pointer_x - state.pointer_start_x) * state.global_to_physical_scale));
    const int delta_y = static_cast<int>(std::lround(
        (pointer_y - state.pointer_start_y) * state.global_to_physical_scale));
    const slint::PhysicalPosition target(slint::Point<int32_t>{
        state.window_start.x + delta_x, state.window_start.y + delta_y});
    if (target.x != state.last_target.x || target.y != state.last_target.y) {
      window.set_position(target);
      state.last_target = target;
    }
    return;
  }

  // Retain the previous behavior for backends without global pointer access.
  const float scale = window.scale_factor();
  const auto position = window.position();
  const int delta_x =
      static_cast<int>(std::lround((mouse_x - state.last_local_x) * scale));
  const int delta_y =
      static_cast<int>(std::lround((mouse_y - state.last_local_y) * scale));
  if (delta_x != 0 || delta_y != 0) {
    window.set_position(slint::PhysicalPosition(
        slint::Point<int32_t>{position.x + delta_x, position.y + delta_y}));
  }
  state.last_local_x = mouse_x;
  state.last_local_y = mouse_y;
}

// One cache per displayed surface. Only the immutable wire image crosses
// threads. Slint image creation and destruction stay on the UI thread.
struct CursorOverlay {
  std::shared_ptr<const CursorBitmap> bitmap;
  RemoteCursorShape shape = RemoteCursorShape::default_cursor;
  bool available = false;
  bool position_ready = false;

  void Sync(const ui::RemoteCursor& cursor, gui_detail::RemoteSession& session,
            gui_detail::RemoteSession& frame, int display, HostPlatform platform,
            CursorMode mode, bool dragging, bool connected) {
    int width, height;
    {
      std::lock_guard lock(frame.video_frame_mutex_);
      width = frame.video_width_;
      height = frame.video_height_;
    }
    CursorState state{};
    std::shared_ptr<const CursorBitmap> image;
    bool follow = false;
    bool hold = mode == CursorMode::smart && cursor.get_follow();
    const float host_x = cursor.get_host_x(), host_y = cursor.get_host_y();
    {
      std::lock_guard lock(session.remote_cursor_state_mutex_);
      const auto now = SDL_GetTicks();
      auto& policy = session.cursor_presentation_;
      state = session.remote_cursor_state_;
      available = connected && session.remote_cursor_state_received_ && policy.Fresh(now);
      position_ready = available && policy.HasPosition(now) && state.position_valid &&
                       (state.display_id < 0 || state.display_id == display);
      const bool other_display = available && state.position_valid && state.display_id >= 0 &&
                                 state.display_id != display;
      if (other_display) available = false;
      shape = available ? policy.Resolve(now, platform) : RemoteCursorShape::default_cursor;
      // A game may intentionally hide its cursor. Do not use the desktop
      // locator for suppressed input or a missing position while locked.
      if (mode == CursorMode::game && (!position_ready || !state.visible ||
          state.render_mode == CursorRenderMode::hidden || state.render_mode == CursorRenderMode::embedded))
        shape = RemoteCursorShape::none;
      follow = position_ready && policy.Follow(mode, now, dragging, width, height);
      hold = hold && policy.CanHold(host_x, host_y, display);
      if (available && shape != RemoteCursorShape::none) image = policy.Bitmap(now);
    }
    if (width <= 0 || height <= 0) {
      image.reset();
      follow = position_ready = false;
    } else {
      cursor.set_aspect(float(width) / height);
    }
    cursor.set_follow(follow || (position_ready && hold));
    if (follow) {
      cursor.set_host_x(state.x);
      cursor.set_host_y(state.y);
    }
    cursor.set_offset_x(available ? state.visual_offset_x : 0);
    cursor.set_offset_y(available ? state.visual_offset_y : 0);
    if (image != bitmap) {
      bitmap.reset();
      if (image) {
        const auto rgba = image->DecodeRgba();
        if (!rgba.empty()) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(image->width, image->height);
          std::memcpy(pixels.begin(), rgba.data(), rgba.size());
          cursor.set_bitmap(slint::Image(std::move(pixels)));
          bitmap = image;
        }
      }
      if (!bitmap) cursor.set_bitmap(slint::Image{});
    }
    cursor.set_has_bitmap(bool(bitmap));
    if (bitmap) {
      const float sw = bitmap->source_width ? bitmap->source_width : width;
      const float sh = bitmap->source_height ? bitmap->source_height : height;
      cursor.set_image_width(bitmap->width / sw);
      cursor.set_image_height(bitmap->height / sh);
      cursor.set_hotspot_x(bitmap->hotspot_x / sw);
      cursor.set_hotspot_y(bitmap->hotspot_y / sh);
    }
  }
};

}  // namespace

struct GuiApplication::StreamView {
  explicit StreamView(std::shared_ptr<RemoteSession> props,
                      std::shared_ptr<RemoteSession> frame = {}, int display = -1)
      : session(std::move(props)), video(frame ? std::move(frame) : session),
        fixed_display(display), renderer(CreateVideoRenderer()),
        presenter(renderer, session->remote_id_) {}

  std::shared_ptr<RemoteSession> session;
  std::shared_ptr<RemoteSession> video;
  int fixed_display = -1;
  CursorOverlay overlay;
  CursorMode cursor_mode = CursorMode::smart;
  uint64_t fallback_until = 0;
  int Display() const { return fixed_display < 0 ? session->selected_display_.load() : fixed_display; }
  std::shared_ptr<VideoRenderer> renderer;
  SlintVideoPresenter presenter;
  std::shared_ptr<slint::VectorModel<slint::SharedString>> display_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  std::shared_ptr<slint::VectorModel<slint::SharedString>> resolution_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  DisplayResolutionInfo resolution_choices;
  std::optional<int> confirmed_frame_rate;
  std::shared_ptr<slint::VectorModel<ui::NetworkStatsRow>> stats_model =
      std::make_shared<slint::VectorModel<ui::NetworkStatsRow>>();
  WindowDragState drag;
  std::string endpoint;
  unsigned endpoint_window_number = 1;
  ConfigCenter::StreamWindowSize normal_size{1280, 720};
  int position_attempts = 2;
#if defined(__APPLE__)
  int chrome_attempts = 30;
#endif
  bool was_visible = false;
  slint::ComponentHandle<ui::StreamWindow> window = ui::StreamWindow::create();

  bool Visible() const {
    return window->window().is_visible() && !window->window().is_minimized();
  }

  bool Fullscreen() const {
#if defined(__APPLE__)
    return IsStreamWindowFullscreen(window->window().appkit_view());
#else
    return window->window().is_fullscreen();
#endif
  }

  void ObserveWindowState() {
    const auto& native = window->window();
    const bool fullscreen = Fullscreen();
    const bool maximized = native.is_maximized();
    window->set_fullscreen_enabled(fullscreen);
    window->set_window_maximized(maximized);
    if (position_attempts > 0 || !Visible() || fullscreen || maximized) return;
    const auto size = native.size();
    const float scale = native.scale_factor();
    if (!(scale > 0)) return;
    // Save logical client dimensions so moving between displays with different
    // backing scales does not change the apparent size on the next connection.
    const int width = std::lround(size.width / scale);
    const int height = std::lround(size.height / scale);
    if (width >= 640 && height >= 360) normal_size = {width, height};
  }

  std::string SizePreferenceKey() const {
    return session->device_preference_key_ + (fixed_display < 0 ? std::string{} :
        "/display-window/" + std::to_string(fixed_display));
  }

  void SaveSize(ConfigCenter& config) {
    if (position_attempts > 0) return;  // The window closed before its first show.
    ObserveWindowState();
    if (config.SetStreamWindowSize(SizePreferenceKey(), normal_size) != 0)
      LOG_WARN("Could not save control window size");
  }

  ~StreamView() {
    video->SetVideoRenderer(nullptr);
    presenter.Detach();
    window->hide();
  }
};

struct GuiApplication::SlintUi {
#if _WIN32
  SessionEndObserver session_end;
#endif
  gallery::Workspace gallery;
  std::filesystem::path gallery_path;
  std::vector<std::string> gallery_ids;
  std::set<std::string> gallery_hidden_active_ids;
  struct GroupEditor {
    std::string id;
    std::shared_ptr<slint::VectorModel<ui::DeviceGroupOption>> options =
        std::make_shared<slint::VectorModel<ui::DeviceGroupOption>>();
  };
  GroupEditor group_editors[2];
  // Snapshot while the import picker is open; never includes credentials.
  std::shared_ptr<slint::VectorModel<ui::GalleryRecentDevice>> gallery_recent_model =
      std::make_shared<slint::VectorModel<ui::GalleryRecentDevice>>();
  StreamView* focused_stream = nullptr;  // UI-thread only, cleared before window destruction.
  std::string gallery_focus, gallery_auth_id, gallery_requested_auth,
      gallery_control_id;
  std::chrono::steady_clock::time_point gallery_synced{};
  std::chrono::steady_clock::time_point account_refreshed{};
  std::string saved_account_binding;
  std::vector<DesktopTcpForward::Link> tcp_peers;
  std::optional<slint::ComponentHandle<ui::TerminalWindow>> terminal;
  std::vector<DesktopTcpForward::Link> terminal_peers;
  std::vector<uint64_t> terminal_tabs;
  std::vector<std::string> terminal_labels;
  uint64_t terminal_screen_id = 0, terminal_revision = 0, terminal_resize_id = 0;
  int terminal_columns = 0, terminal_rows = 0;
  bool terminal_history = false;
  std::vector<std::string> tcp_rows;
  std::vector<int> tcp_rule_ids;
  std::vector<TcpForwardPreset> tcp_presets;
  std::vector<MicrophoneDevices::Device> mic_inputs, mic_outputs;
  std::vector<GamepadDevices::Device> gamepad_inputs;
  std::chrono::steady_clock::time_point gallery_network_synced{};
  std::shared_ptr<slint::VectorModel<ui::GalleryNetworkDevice>> gallery_network_model =
      std::make_shared<slint::VectorModel<ui::GalleryNetworkDevice>>();
  gallery::WindowState connection_window, gallery_window;
  gallery::FullscreenTransition gallery_transition;
  int restore_ticks[2] = {};
  float loaded_window_scale[2] = {};
  bool gallery_shown = false;
  std::optional<slint::PhysicalSize> observed_gallery_size;
  struct Preview {
    std::weak_ptr<RemoteSession> session;
    uint64_t sequence = 0;
    slint::Image image;
  };
  std::unordered_map<std::string, Preview> gallery_previews;
  struct PendingPreview {
    std::shared_ptr<RemoteSession> props;
    PreviewSubscription demand;
    bool needs_sync = false;
  };
  std::vector<PendingPreview> gallery_pending_previews;
  std::vector<gallery::PreviewBandwidthDemand> gallery_bandwidth_demands;
  gallery::PreviewBandwidthAllocator gallery_bandwidth_allocator;
  struct BatchOperation {
    std::string id, action, file;
    // Only explicit add-device requests carry credentials; never persisted.
    std::optional<std::string> password;
    bool remember_password = false;
    enum class State { Queued, Running, AwaitingPassword, Finished };
    State state = State::Queued;
    uint32_t file_id = 0;
    std::weak_ptr<RemoteSession> session;
    std::chrono::steady_clock::time_point started{};
  };
  // Transient concurrency control only; completed operations are discarded.
  std::vector<BatchOperation> batch_operations;
  std::string saved_window_signature;
  std::chrono::steady_clock::time_point window_saved{};
  std::shared_ptr<slint::VectorModel<ui::GalleryTile>> gallery_model =
      std::make_shared<slint::VectorModel<ui::GalleryTile>>();
  std::shared_ptr<slint::VectorModel<ui::GalleryActionDevice>> gallery_selected_model =
      std::make_shared<slint::VectorModel<ui::GalleryActionDevice>>();
  float pointer_x = 0, pointer_y = 0;
  std::set<int> pressed_mouse_buttons;
  PointerMotion pointer_motion;
  CursorOverlay gallery_cursor;
  bool relative_input = false;
  std::optional<VideoPoint> relative_position;
  VideoPoint relative_remainder{};
  uint64_t announcement_version = UINT64_MAX;
  std::string announcement_selected_id, announcement_selected_revision;
  // Share the window shell and dialogs, but keep each component's UI state and
  // native window independent. Only the wall instance ever uses gallery mode.
  slint::ComponentHandle<ui::MainWindow> main = ui::MainWindow::create();
  slint::ComponentHandle<ui::MainWindow> wall = ui::MainWindow::create();
  auto& Window(bool gallery) { return gallery ? wall : main; }
  std::shared_ptr<slint::VectorModel<ui::ReleaseNoteBlock>>
      release_note_blocks_model =
          std::make_shared<slint::VectorModel<ui::ReleaseNoteBlock>>();
  std::map<std::string, StreamView> streams;
  bool releasing_input = false;
  bool gallery_previous_mouse_control = false;
  std::shared_ptr<slint::VectorModel<ui::RecentConnection>> recent_model =
      std::make_shared<slint::VectorModel<ui::RecentConnection>>();
  struct TransferNotification {
    std::optional<slint::ComponentHandle<ui::FileTransferNotification>> window;
    RemoteSession::FileTransferInfo info;
    transfer_notification::Presentation presentation;
  };
  std::map<uint32_t, TransferNotification> transfer_notifications;
  std::optional<slint::ComponentHandle<ui::ClipboardFileNotification>> clipboard_notification;
  uint64_t clipboard_notification_id = 0;
  SDL_DisplayID clipboard_notification_display = 0;
  std::map<std::string, std::unique_ptr<FileBrowserWindow>> file_browsers;
  SDL_DisplayID transfer_display = 0;
  std::shared_ptr<slint::VectorModel<ui::ControllerEntry>> controller_model =
      std::make_shared<slint::VectorModel<ui::ControllerEntry>>();
  std::vector<std::string> controller_ids;
  std::string trusted_device_signature;
  std::shared_ptr<slint::VectorModel<ui::TrustedDeviceEntry>> trusted_device_model =
      std::make_shared<slint::VectorModel<ui::TrustedDeviceEntry>>();
  std::shared_ptr<slint::VectorModel<ui::TrustedDeviceEntry>> trust_candidate_model =
      std::make_shared<slint::VectorModel<ui::TrustedDeviceEntry>>();
  std::string connection_dialog_remote_id;
  bool connection_password_initialized = false;
  bool connection_dialog_gallery = false;
  bool portable_service_dialog_initialized = false;
  std::string recent_model_signature;
  gallery::PreviewResolutionDebouncer recent_preview_resolution;
  gallery::PreviewResolution recent_preview_size;
  std::unordered_map<std::string, slint::Image> recent_preview_images;
  std::optional<std::string> recent_group_filter;
  std::vector<std::string> recent_filter_groups;
  slint::Timer timer;
  std::shared_ptr<void> file_dialog_lifetime = std::make_shared<int>(0);
  bool file_dialog_open = false;
#if _WIN32
  struct ReceiveFolderDialog {
    bool gallery;
    std::stop_source stop;
    std::future<std::string> result;
  };
  std::optional<ReceiveFolderDialog> receive_folder_dialog;
#endif
  std::future<feedback::ExportResult> diagnostic_export;
  std::string diagnostic_saved_path;
  WindowDragState main_drag, gallery_drag;
  int main_native_titlebar_attempts = 30;
  int gallery_native_titlebar_attempts = 0;
  int localized_language = -1;
  LoginLaunchTrayPolicy login_launch_tray;
  slint::Timer video_timer;
#if defined(__APPLE__)
  MacVideoFrameScheduler video_scheduler;
#endif
#ifndef __OHOS__
  std::unique_ptr<platform::InstanceActivationReceiver> activation_receiver;
#endif
#if _WIN32
  std::unique_ptr<WinTray> tray;
  WindowFullscreenShortcut window_shortcut;
#elif defined(__APPLE__)
  std::unique_ptr<MacTray> tray;
#elif defined(__OHOS__)
  std::unique_ptr<HarmonyTray> tray;
#elif (defined(__linux__) && !defined(__OHOS__))
  std::unique_ptr<LinuxTray> tray;
  Display* x11_focus_display = nullptr;
  int main_activation_attempts = 0;
  std::string main_activation_token;
  std::chrono::steady_clock::time_point last_x11_activation_poll{};
#endif

  ~SlintUi() {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    if (x11_focus_display) {
      XCloseDisplay(x11_focus_display);
    }
#endif
  }
};

GuiApplication::GuiApplication(std::unique_ptr<ConfigCenter> config) {
  config_center_ = std::move(config);
}
GuiApplication::~GuiApplication() = default;

int GuiApplication::Run(bool login_launch) {
#ifndef __OHOS__
  // Publish the GUI endpoint before configuration/media initialization, so a
  // second launch can queue activation even while this window is starting.
  auto activation_receiver =
      std::make_unique<platform::InstanceActivationReceiver>();
  std::string activation_error;
  activation_receiver->Start(activation_error);
#endif
  path_manager_ = std::make_unique<PathManager>("CrossDesk");
  if (!path_manager_) {
    return -1;
  }
  exec_log_path_ = path_manager_->GetLogPath().string();
  dll_log_path_ = exec_log_path_;
  InitializeLogger();
#ifndef __OHOS__
  if (!activation_error.empty()) LOG_WARN("{}", activation_error);
#endif
  cache_path_ = path_manager_->GetCachePath().string();
  announcements_.SetStorageDirectory(path_manager_->GetCachePath() /
                                     "announcement_reads");
  if (!config_center_)
    config_center_ = std::make_unique<ConfigCenter>(cache_path_ + "/config.ini");
#if defined(__linux__) && !defined(__OHOS__)
  if (config_center_->IsIpDirectOnly() &&
      (HeadlessConsole::Instance().active() || std::getenv("CROSSDESK_HEADLESS_ACTIVE"))) {
    auto& console = HeadlessConsole::Instance();
    console.SetLanguage(static_cast<int>(config_center_->GetLanguage()));
    const auto message = console.Text("console_ip_only_unsupported");
    console.Notify(message);
    LOG_ERROR("{}", message);
    return -1;
  }
#endif
#ifdef _WIN32
  if (SupportsServiceAutostart() && SharedHostIdentity::Configured()) {
    // User-session features attach after unlock; the persistent host keeps
    // its transport, capture and input across this transition.
    if (IsUnattendedEnabled() && !IsCurrentSessionUserDesktopActive()) {
      LOG_INFO("Waiting for the unlocked user desktop before attaching GUI features");
#if CROSSDESK_HAS_UPDATER
      // Lock-on-disconnect can keep this GUI waiting past the coordinator's
      // startup timeout. A fresh heartbeat proves the persistent host is back.
      std::error_code error;
      bool awaiting_host = std::filesystem::exists(path_manager_->GetCachePath() / "last-update", error);
#endif
      do {
        Sleep(250);
#if CROSSDESK_HAS_UPDATER
        if (awaiting_host) {
          const auto host = nlohmann::json::parse(ReadUnattendedHostPresence(), nullptr, false);
          if (host.is_object() && host.value("ok", false) && host.value("online", false)) {
            updater::Controller(path_manager_->GetCachePath()).ConfirmStartup();
            awaiting_host = false;
          }
        }
#endif
      } while (IsUnattendedEnabled() && !IsCurrentSessionUserDesktopActive());
    }
    std::string identity_error;
    if (!PrepareSharedGuiIdentity(true, &identity_error)) {
      // Startup has already retried transient I/O. A new process would reset
      // the retry budget and hide a persistent failure.
      platform::WindowsRuntimeDaemon::Instance().Shutdown(false);
      if (!login_launch) {
        std::wstring text =
            L"CrossDesk could not attach to the shared machine identity.\n\n";
        if (!identity_error.empty()) {
          const int needed = MultiByteToWideChar(
              CP_UTF8, 0, identity_error.data(),
              static_cast<int>(identity_error.size()), nullptr, 0);
          if (needed > 0) {
            std::wstring wide_error(static_cast<size_t>(needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, identity_error.data(),
                                static_cast<int>(identity_error.size()),
                                wide_error.data(), needed);
            text += L"Reason: " + wide_error + L"\n\n";
          }
        }
        text += L"Correct the reported problem, then open CrossDesk again.";
        MessageBoxW(nullptr, text.c_str(), L"CrossDesk",
                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
      }
      return -1;
    }
  }
#endif
  InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
#ifdef __APPLE__
  StartMacPermissionMigration(false);
#endif

  LOG_INFO("CrossDesk version: {} (Slint UI)", CROSSDESK_VERSION);

  strncpy(signal_server_ip_self_, config_center_->GetSignalServerHost().c_str(),
          sizeof(signal_server_ip_self_) - 1);
  const int signal_port = config_center_->GetSignalServerPort();
  if (signal_port > 0 && signal_port <= 65535) {
    std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_),
                  "%d", signal_port);
  }

#if defined(__linux__) && !defined(__OHOS__)
  try {
    if (!InitializeSettings()) return -1;
  } catch (const std::system_error&) {
    // Credential I/O errors are logged by SettingsManager. Exit cleanly rather
    // than initializing a new identity or crashing with an uncaught exception.
    return -1;
  }
#else
  if (!InitializeSettings()) return -1;
#endif
#ifdef _WIN32
  // Older credential caches and trust stores are available after settings initialization.
  MigrateServiceAutostart(true);
  // Upgrade an already-enabled standalone host before the GUI opens its peer.
  // Until an identity is attached the GUI can still run on its own identity,
  // e.g. before its first connection has obtained a device ID.
  if (SupportsServiceAutostart() && IsUnattendedEnabled() && !shared_identity_) {
    if (!PrepareSharedGuiIdentity(false))
      LOG_WARN("Could not upgrade the unattended host; boot startup stays off");
    else if (config_center_->SetAutostart(true) != 0)
      return -1;  // Attached to a host that could not be configured.
  }
#endif
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().BindSettings(
      config_center_.get(), [this] {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        return HasActiveSession() || password_change_pending_ || credential_recovery_in_progress_;
      }, [this](SettingEffect effect) {
        ApplySettingsFromConfig(effect == SettingEffect::reconnect);
      });
#endif
#ifdef __APPLE__
  if (login_launch) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#endif
  if (!InitializeSDL()) {
    return -1;
  }
#if _WIN32
  const auto backend = ConfigureWindowsSlintBackend();
  if (!backend.success) {
    LOG_ERROR("{}", backend.diagnostic);
    SDL_Quit();
    return -1;
  }
  LOG_INFO("Slint backend: {}; {}", backend.backend, backend.diagnostic);
#endif
  InitializeModules();
  update_checker_ = std::make_unique<UpdateChecker>(CROSSDESK_VERSION);
#if CROSSDESK_HAS_UPDATER
  updater_ = std::make_unique<updater::Controller>(path_manager_->GetCachePath());
#endif
  InitializeUi();
  InitializeLan();
#ifndef __OHOS__
  ui_->activation_receiver = std::move(activation_receiver);
#endif
  // Configure the initial geometry before the native window becomes visible.
  // Subsequent ticks only acknowledge that placement and its resolved DPI.
  RestoreWindowGeometry(true);

  // The native tray icon is managed outside Slint, so Slint cannot count it
  // when deciding whether the last hidden window should stop the event loop.
  // Keep the loop alive until the tray's explicit Exit action requests quit.
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  const bool tray_supported = ui_->tray != nullptr;
#else
  const bool tray_supported = false;
#endif
  const bool minimized_to_tray =
      login_launch && tray_supported && MinimizeMainWindowToTray();
  if (ui_->login_launch_tray.Begin(login_launch, tray_supported,
                                   minimized_to_tray,
                                   std::chrono::steady_clock::now()) ==
      LoginLaunchTrayPolicy::Action::kShowMainWindow) {
    PresentInitialMainWindow();
  }
  UpdateTickInterval();
  slint::run_event_loop(slint::EventLoopMode::RunUntilQuit);
  Cleanup();
  return 0;
}

void GuiApplication::InitializeLogger() { InitLogger(exec_log_path_); }

bool GuiApplication::InitializeSettings() {
  settings_.Load();
  if (!settings_.UpgradeHistory()) return false;
  settings_.SelectHistoryServer();
  settings_.ApplyPreviewPreference();
  ReloadRecentConnections();
  if (!remote_resolutions_.Load(
          std::filesystem::path(cache_path_) / "remote_display_resolutions.json"))
    LOG_WARN("Could not load remembered remote display resolutions");
  localization_language_index_ =
      localization::detail::ClampLanguageIndex(language_button_value_);
  localization_language_ =
      static_cast<ConfigCenter::LANGUAGE>(language_button_value_);
  SyncPrivacyScreenSettings();
  return true;
}

bool GuiApplication::InitializeSDL() {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  ConfigureLinuxCudaGraphics();
  // Standard Wayland top-level windows cannot choose an absolute screen
  // position. Use the session's XWayland compatibility server for the GUI so
  // auxiliary windows such as the controlled-side status window can be
  // placed deterministically. Capture and input still detect the surrounding
  // Wayland session through XDG_SESSION_TYPE and continue to use the portal.
  const char* requested_video_driver = std::getenv("SDL_VIDEODRIVER");
  const bool video_driver_allows_x11 =
      requested_video_driver == nullptr || requested_video_driver[0] == '\0' ||
      std::strcmp(requested_video_driver, "x11") == 0;
  use_xwayland_gui_ = IsWaylandSession() &&
                      HasNonEmptyEnvironmentVariable("DISPLAY") &&
                      video_driver_allows_x11;
  if (use_xwayland_gui_) {
    setenv("SDL_VIDEODRIVER", "x11", 1);
    LOG_INFO(
        "Wayland session detected; using XWayland for positioned GUI "
        "windows while retaining Wayland portal capture and input");
  }
#endif
  // SDL disables the screensaver by default. A background remote desktop app
  // should leave automatic display sleep under the user's system settings.
#ifndef __OHOS__
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
#endif
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
    LOG_ERROR("SDL initialization failed: {}", SDL_GetError());
    return false;
  }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  const char* active_video_driver = SDL_GetCurrentVideoDriver();
  // X11 permits the manual move/position operations used by the frameless
  // main window. Keep native Wayland decorations as a compatibility fallback.
  use_x11_custom_titlebar_ =
      active_video_driver != nullptr &&
      std::strcmp(active_video_driver, "x11") == 0;
#endif

  if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(0)) {
    screen_width_ = mode->w;
    screen_height_ = mode->h;
  }
  clipboard_.Initialize();
  return true;
}

void GuiApplication::InitializeModules() {
  if (modules_inited_) {
    return;
  }
  devices_.Initialize();
  CreateConnectionPeer();
  modules_inited_ = true;
}

void GuiApplication::InitializeUi() {
#if defined(__APPLE__)
  // Slint's renderer must be selected before the first component creates the
  // process-wide backend. The macOS package contains Skia (Metal) and the
  // software fallback, but no OpenGL window renderer.
  const char* requested_slint_backend = std::getenv("SLINT_BACKEND");
  if (requested_slint_backend == nullptr ||
      requested_slint_backend[0] == '\0') {
    if (setenv("SLINT_BACKEND", "winit-skia", 1) == 0) {
      LOG_INFO("Using Slint winit-skia renderer with the macOS Metal backend");
    } else {
      LOG_WARN("Unable to select the Slint Metal backend through SLINT_BACKEND");
    }
  } else {
    LOG_INFO("Using requested Slint backend: {}", requested_slint_backend);
  }
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Detect the desktop session before temporarily hiding Wayland variables
  // for the XWayland GUI backend below.
  const bool is_wayland_session = IsWaylandSession();
  // Winit prefers Wayland whenever WAYLAND_DISPLAY/WAYLAND_SOCKET is present.
  // Hide them only while Slint selects its process-wide window backend, then
  // restore the environment before the rest of the application starts.
  std::optional<ScopedUnsetEnvironmentVariable> wayland_display_guard;
  std::optional<ScopedUnsetEnvironmentVariable> wayland_socket_guard;
  if (use_xwayland_gui_) {
    wayland_display_guard.emplace("WAYLAND_DISPLAY");
    wayland_socket_guard.emplace("WAYLAND_SOCKET");
  }
  // Match crossdesk.desktop even when the Debian launcher runs crossdesk-bin.
  // Set this before creating any windows so X11 and Wayland share the same id.
  slint::set_xdg_app_id("crossdesk");
#endif
  ui_ = std::make_unique<SlintUi>();
#if defined(__linux__) && !defined(__OHOS__)
  // Headless sessions already report the corrections in the log.
  if (!HeadlessConsole::Instance().active() && !std::getenv("CROSSDESK_HEADLESS_ACTIVE"))
#endif
  {
    std::string details;
    for (const auto& correction : config_center_->TakeInvalidStartingBitrates()) {
      if (!details.empty()) details += "\n";
      details += correction.key + " = ";
      if (!correction.entered.empty()) details += correction.entered + " → ";
      details += std::to_string(correction.fallback_bps) + " bps";
    }
    ui_->main->set_config_warning(UiText(details));
  }
  for (const auto& window : {ui_->main, ui_->wall})
    window->set_ip_direct_enabled(config_center_->IsIpDirectEnabled());
  ui_->main->set_lan_mode(config_center_->GetConnectionMode() ==
                          ConfigCenter::CONNECTION_MODE::DIRECT_IP);
#if _WIN32
  ui_->session_end.Start();
  if (!ui_->window_shortcut.Start([this](HWND target) {
        if (!ui_ || exit_ || !target || target != GetForegroundWindow()) return false;
        for (auto& [_, view] : ui_->streams) {
          if (view.Visible() && target == view.window->window().win32_hwnd())
            return RequestWindowFullscreen(view);
        }
        return false;
      })) {
    LOG_WARN("Could not install the fullscreen shortcut for window keyboard input");
  }
#endif
  const auto last_presented = config_center_->GetLastPresentedRelease();
  ui_->main->set_release_welcome_pending(
      last_presented.empty() || IsNewerVersion(last_presented, CROSSDESK_VERSION));
#if defined(__APPLE__)
  ui_->video_scheduler.Start([this](double queued_ms) {
    for (auto& [_, view] : ui_->streams)
      if (view.Visible() && view.video->frame_dirty_)
        view.video->video_latency_->RecordFrameWake(queued_ms);
    PresentPendingVideoFrame();
  });
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::make_shared<const std::function<void()>>(
          ui_->video_scheduler.Notifier()), std::memory_order_release);
#else
  // Wake the event loop as decoded frames arrive, including on high-rate
  // streams. The timer also handles redraws when no new frames arrive.
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::make_shared<const std::function<void()>>(
          [this] { RequestVideoPresent(); }), std::memory_order_release);
#endif
  std::atomic_store_explicit(&captured_keyboard_wakeup_,
      std::make_shared<const std::function<void()>>(
          [this] { RequestKeyboardDrain(); }), std::memory_order_release);
  // Keep the native Windows frame. On some OpenGL drivers winit's undecorated
  // window draws at the caption inset while mouse events use the client origin.
#if defined(__linux__) && !defined(__OHOS__)
  ui_->main->set_custom_titlebar(use_x11_custom_titlebar_);
  ui_->main->set_wayland_titlebar(use_xwayland_gui_);
  // Set this only at startup so dismissing the notice lasts until exit.
  ui_->main->set_wayland_notice_open(is_wayland_session);
#endif
  ui_->main->set_release_note_blocks(ui_->release_note_blocks_model);
  RegisterFontAwesome(ui_->main->window());
  ui_->main->set_recent_connections(ui_->recent_model);
  LoadHistoryWorkspace();
  ui_->wall->set_gallery_tiles(ui_->gallery_model);
  ui_->wall->set_gallery_selected_devices(ui_->gallery_selected_model);
  ui_->wall->set_gallery_network_devices(ui_->gallery_network_model);
  ui_->wall->set_gallery_mode(true);
  ui_->wall->set_custom_titlebar(ui_->main->get_custom_titlebar());
  ui_->wall->set_wayland_titlebar(ui_->main->get_wayland_titlebar());
  ui_->wall->set_release_note_blocks(ui_->release_note_blocks_model);
  ui_->wall->set_update_open(false);
  RegisterFontAwesome(ui_->wall->window());
  // The first DeskHub window is 960 x 720 logical pixels including its titlebar.
  // Slint sizes the client area, which excludes native window decorations.
  auto default_gallery_size =
      slint::LogicalSize(slint::Size<float>{960.0f, 720.0f});
#if defined(_WIN32)
  default_gallery_size =
      WindowsGalleryClientSize(ui_->wall->window(), default_gallery_size);
#elif defined(__APPLE__)
  default_gallery_size.height -= MainWindowInitialPositionYOffset();
#endif
  ui_->gallery_window.wall_size = default_gallery_size;
  try {
    std::ifstream file(std::filesystem::path(cache_path_) / "deskhub.json.window");
    if (file) {
      const auto saved = nlohmann::json::parse(file);
      const float scale = std::max(ui_->main->window().scale_factor(), 1.0f);
      ui_->loaded_window_scale[0] = ui_->loaded_window_scale[1] = scale;
      const int width = std::clamp(
          saved.value("width", int(default_gallery_size.width)), 640, 7680);
      const int height = std::clamp(
          saved.value("height", int(default_gallery_size.height)), 486, 4320);
      ui_->gallery_window.wall_size =
          slint::LogicalSize(slint::Size<float>{float(width), float(height)});
      ui_->gallery_window.wall_fullscreen = saved.value("fullscreen", false);
      ui_->gallery_window.wall_maximized = saved.value("maximized", false);
#if defined(__APPLE__)
      // Older state used Slint's cached zoom flag, which could misclassify the
      // fixed-size connection window as maximized. Keep its geometry/fullscreen
      // state, but only trust the maximized flag written by the native check.
      if (saved.value("version", 1) < 2)
        ui_->gallery_window.wall_maximized = false;
#endif
      if (saved.contains("wall_x"))
        ui_->gallery_window.wall_position =
            slint::PhysicalPosition(slint::Point<int32_t>{
                int(saved.at("wall_x").get<float>() * scale),
                int(saved.at("wall_y").get<float>() * scale)});
      if (saved.contains("connection_x"))
        ui_->connection_window.connection_position =
            slint::PhysicalPosition(slint::Point<int32_t>{
                int(saved.at("connection_x").get<float>() * scale),
                int(saved.at("connection_y").get<float>() * scale)});
      const float tile_width = saved.value("tile_width", 216.0f);
      if (std::isfinite(tile_width))
        // The rendered grid constrains the restored width to available space.
        ui_->wall->set_gallery_tile_width(std::max(tile_width, 184.0f));
      const float focus_rail_height = saved.value("focus_rail_height", 70.875f);
      if (std::isfinite(focus_rail_height))
        ui_->wall->set_gallery_focus_rail_height(std::max(focus_rail_height, 54.0f));
      ui_->connection_window.BeginRestore();
    }
  } catch (...) {
    LOG_WARN("Could not restore DeskHub window state");
  }
  ResetSettingsUi();
  ResetSettingsUi(true);
  ui_->main->set_controllers(ui_->controller_model);
  ui_->main->on_controller_selected([this](int index) {
    if (index >= 0 && index < static_cast<int>(ui_->controller_ids.size()))
      selected_server_remote_id_ = ui_->controller_ids[index];
  });
  ui_->main->on_send_controller_file([this](slint::SharedString id) {
    OpenFileManager(std::string(id));
  });
  ui_->main->on_disconnect_controller([this](slint::SharedString id) {
    CloseServerController(std::string(id));
  });
  ui_->main->on_disconnect_all_controllers([this] {
    const auto ids = ui_->controller_ids;
    for (const auto& id : ids) CloseServerController(id);
  });
  BindMainCallbacks();
  BindMainCallbacks(true);
  InitializeSystemTray();
  UpdateLocalization();
  SyncMainWindow();
}

void GuiApplication::PresentInitialMainWindow() {
  if (!ui_) {
    return;
  }
  ui_->login_launch_tray.Cancel();
  ui_->main->show();
#if _WIN32
  ConfigureWindowsWindowIcons(ui_->main->window().win32_hwnd());
#elif defined(__APPLE__)
  ConfigureMainWindowChrome(ui_->main->window().appkit_view());
  PrepareNativeFileDialog();
#endif
}

void GuiApplication::ShowMainWindow(const std::string& activation_token) {
#if !defined(__linux__) || defined(__OHOS__)
  (void)activation_token;
#endif
  if (!ui_) {
    return;
  }
  ui_->login_launch_tray.Cancel();
  ui_->main->show();
  ui_->main->window().set_minimized(false);
#if _WIN32
  const HWND window = ui_->main->window().win32_hwnd();
  ConfigureWindowsWindowIcons(window);
  ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(window);
#endif
#if defined(__APPLE__)
  ConfigureMainWindowChrome(ui_->main->window().appkit_view());
  MacActivateWindow(ui_->main->window().appkit_view());
  // A window restored from the tray may only obtain its NSWindow after the
  // callback returns, so let the regular UI tick configure it.
  ui_->main_native_titlebar_attempts = 30;
#elif defined(__linux__) && !defined(__OHOS__)
  // Mapping/unminimizing through Slint is asynchronous. Retry native lookup
  // after the window manager has updated its client list and geometry.
  ui_->main_activation_attempts = 30;
  ui_->main_activation_token = activation_token;
#endif
}

void GuiApplication::InitializeSystemTray() {
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  if (!ui_) {
    return;
  }
  auto show_window = [this] { ShowMainWindow(); };
  auto hide_window = [this] {
    if (ui_) {
      ui_->main->hide();
    }
  };
  auto open_settings = [this, show_window] {
    if (!ui_) {
      return;
    }
    show_window();
    ui_->main->set_settings_open(true);
  };
  auto exit_app = [this] {
    exit_ = true;
  };
#if _WIN32
  ui_->tray = std::make_unique<WinTray>(
      std::move(show_window), std::move(hide_window),
      std::move(open_settings), std::move(exit_app), LoadSlintTrayIcon(),
      L"CrossDesk", localization_language_index_);
#elif defined(__APPLE__)
  ui_->tray = std::make_unique<MacTray>(
      std::move(show_window), std::move(hide_window), std::move(open_settings),
      std::move(exit_app), "CrossDesk", localization_language_index_);
#elif defined(__OHOS__)
  ui_->tray = std::make_unique<HarmonyTray>(
      std::move(show_window), std::move(hide_window), std::move(open_settings),
      std::move(exit_app), "CrossDesk", localization_language_index_);
#elif (defined(__linux__) && !defined(__OHOS__))
  ui_->tray = std::make_unique<LinuxTray>(
      std::move(show_window), std::move(hide_window),
      std::move(open_settings), std::move(exit_app), "CrossDesk",
      localization_language_index_);
#endif
#endif
}

bool GuiApplication::MinimizeMainWindowToTray() {
  if (!ui_) {
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  return ui_->tray && ui_->tray->MinimizeToTray();
#else
  return false;
#endif
}

void GuiApplication::ResetSettingsUi(bool gallery_window) {
  if (!ui_) {
    return;
  }
#if _WIN32
  if (ui_->receive_folder_dialog &&
      ui_->receive_folder_dialog->gallery == gallery_window) {
    CancelReceiveFolderDialog();
  }
#endif
  auto& main = ui_->Window(gallery_window);
  main->set_language_index(language_button_value_);
  main->set_codec_index(video_encode_format_button_value_);
  main->set_ip_direct_enabled_draft(config_center_->IsIpDirectEnabled());
  main->set_ip_only_draft(config_center_->IsIpDirectOnly());
  main->set_can_change_ip_only(CanChangeIpOnlyPolicy());
  main->set_settings_save_error("");
  try {
    bool listen_all = true;
    if (lan_) {
      listen_all = lan_->identity().listen_all();
    } else {
      const auto directory = path_manager_->GetConfigPath() / "lan";
      if (std::filesystem::exists(directory / "identity.json")) {
        lan::Identity identity(directory);
        identity.Load();
        listen_all = identity.listen_all();
      }
    }
    main->set_lan_listen_all(listen_all);
    main->set_lan_listen_all_draft(listen_all);
  } catch (const std::exception& error) {
    main->set_settings_save_error(
        main->global<ui::LanStrings>().invoke_error_message(UiText(error.what())));
  }
  main->set_force_relay_enabled(config_center_->IsForceRelay());
  main->set_self_hosted_enabled(enable_self_hosted_);
#ifdef _WIN32
  // The machine setting can also be changed by the CLI or another admin.
  enable_autostart_ = config_center_->IsEnableAutostart();
#endif
  main->set_autostart_enabled(enable_autostart_);
#if defined(__OHOS__)
  main->set_autostart_system_managed(true);
#endif
  main->set_daemon_enabled(enable_daemon_);
  main->set_save_remote_previews(config_center_->IsSaveRemotePreviews());
  main->set_desktop_realtime_rate_control(config_center_->IsDesktopRealtimeRateControlEnabled());
  main->set_pause_video_when_minimized(config_center_->IsPauseVideoWhenMinimized());
  main->set_mute_local_audio_available(SpeakerCapturer::SupportsMutedOutput());
  main->set_mute_local_audio(config_center_->IsMuteLocalAudio());
  main->set_privacy_on_connect_enabled(
      config_center_->IsEnablePrivacyScreen());
  main->set_privacy_local_unlock_allowed(config_center_->IsPrivacyLocalUnlockAllowed());
#ifdef __APPLE__
  main->set_auto_virtual_display_available(true);
  main->set_auto_virtual_display(config_center_->IsAutoVirtualDisplay());
#endif
  main->set_swap_macos_ctrl_cmd_available(MacosModifierSwap::kSupported);
  main->set_swap_macos_ctrl_cmd(config_center_->IsSwapMacosCtrlCmd());
  main->invoke_sync_swap_macos_ctrl_cmd(main->get_swap_macos_ctrl_cmd());
  main->set_lock_on_disconnect_enabled(config_center_->IsLockOnDisconnect());
  main->set_trusted_devices_only(config_center_->IsTrustedDevicesOnly());
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  main->set_privacy_setting_available(true);
  const auto mode = config_center_->GetPrivacyScreenMode();
  const auto& modes = kPrivacyScreenModes;
  const auto selected = std::find(std::begin(modes), std::end(modes), mode);
  main->set_privacy_mode_index(selected == std::end(modes) ? 0 : static_cast<int>(selected - modes));
  main->set_lock_on_disconnect_available(true);
#else
  main->set_privacy_setting_available(false);
  main->set_lock_on_disconnect_available(false);
#endif
#if defined(__OHOS__)
  // The sandbox default is not the system desktop. Show the actual receive
  // location until a public directory has been selected and authorized.
  main->set_file_save_path(UiText(file_transfer_save_path_buf_[0]
      ? std::string(file_transfer_save_path_buf_)
      : FileReceiver().OutputDir().string()));
#else
  main->set_file_save_path(file_transfer_save_path_buf_);
#endif
  const auto host = config_center_->IsSelfHosted() ? config_center_->GetSignalServerHost() : config_center_->GetDefaultServerHost();
  const auto port = config_center_->IsSelfHosted() ? config_center_->GetSignalServerPort() : config_center_->GetDefaultSignalServerPort();
  main->set_active_endpoint(UiText(host + ":" + std::to_string(port)));
  main->set_default_host(UiText(config_center_->GetDefaultServerHost()));
  main->set_default_port(UiText(std::to_string(config_center_->GetDefaultSignalServerPort())));
  main->set_server_host(signal_server_ip_self_);
  main->set_server_port(signal_server_port_self_);
  main->set_self_host_settings_error("");
  main->set_gallery_resolution_index(ui_->gallery.stream_settings.resolution);
  main->set_gallery_frame_rate_index(ui_->gallery.stream_settings.FrameRateIndex());
  main->set_gallery_resolution_draft(ui_->gallery.stream_settings.resolution);
  main->set_gallery_frame_rate_draft(ui_->gallery.stream_settings.FrameRateIndex());
  main->set_gallery_bandwidth_index(ui_->gallery.stream_settings.BandwidthIndex());
  main->set_gallery_bandwidth_draft(ui_->gallery.stream_settings.BandwidthIndex());
  main->set_gallery_settings_error("");
}

void GuiApplication::BindMainCallbacks(bool gallery_window) {
  auto* main = ui_->Window(gallery_window).operator->();
  main->on_gallery_pointer([this, main](slint::PointerEventButton button,
                                 slint::PointerEventKind kind, float x,
                                 float y) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      SendPointerInput(static_cast<int>(button), static_cast<int>(kind), x, y,
                       main->get_gallery_pointer_shift());
  });
  main->on_gallery_scroll([this, main](float dx, float dy, float x, float y) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      SendScrollInput(dx, dy, x, y, main->get_gallery_pointer_shift());
  });
  main->on_gallery_key([this](slint::SharedString text, bool pressed,
                             bool ctrl, bool alt, bool shift, bool meta) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      SendKeyInput(std::string(text), pressed, ctrl, alt, shift, meta);
  });
  main->on_open_gallery([this] { ShowGalleryWindow(); });
  main->on_open_terminal([this] { ShowTerminalWindow(); });
  const auto tool_access_link = [this, main]() -> std::optional<DesktopTcpForward::Link> {
    const int index = main->get_tool_access_selected();
    if (index < 0 || size_t(index) >= ui_->tcp_peers.size()) return {};
    const auto link = ui_->tcp_peers[index];
    if (!link.host || TcpLink(link.peer, true) != link) return {};
    return link;
  };
  main->on_tool_access_revoke([this, tool_access_link] {
    if (const auto link = tool_access_link()) {
      tool_access_deadlines_.Block(*link);
      RevokeSensitiveTools(*link);
      TickTcpForward();
    }
  });
  main->on_tool_access_limit([this, tool_access_link](int choice) {
    constexpr unsigned minutes[] = {15, 30, 60};
    if (choice < 0 || choice >= 3) return;
    if (const auto link = tool_access_link()) {
      if (!tool_access_deadlines_.CanGrant(*link)) RevokeSensitiveTools(*link);
      tool_access_deadlines_.Arm(*link, minutes[choice]);
      TickTcpForward();
    }
  });
  main->on_tool_access_clear([this, tool_access_link] {
    if (const auto link = tool_access_link()) {
      if (!tool_access_deadlines_.CanGrant(*link)) RevokeSensitiveTools(*link);
      tool_access_deadlines_.Clear(*link);
      TickTcpForward();
    }
  });
  main->on_gamepad_refresh([this, main] {
    ui_->gamepad_inputs = gamepad_.Inputs();
    std::vector<slint::SharedString> devices;
    for (const auto& device : ui_->gamepad_inputs) devices.push_back(UiText(device.name));
    for (auto window : {ui_->main, ui_->wall}) {
      window->set_gamepad_inputs(std::make_shared<slint::VectorModel<slint::SharedString>>(devices));
      window->set_gamepad_device(0);
    }
  });
  main->on_gamepad_grant([this, main](bool allowed) {
    const int index = main->get_gamepad_selected();
    if (index < 0 || static_cast<size_t>(index) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[index];
    if (!link.host || TcpLink(link.peer, true) != link) return;
    if (allowed && !tool_access_deadlines_.CanGrant(link)) { main->set_gamepad_error("此会话的工具授权已暂停，请在敏感工具权限中解除暂停"); return; }
    main->set_gamepad_error(gamepad_.Grant(link, allowed) ? "" : "无法授权，请确认已安装 ViGEmBus 驱动");
    TickTcpForward();
  });
  main->on_gamepad_toggle([this, main] {
    const int index = main->get_gamepad_selected(), device = main->get_gamepad_device();
    if (index < 0 || static_cast<size_t>(index) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[index];
    if (link.host || TcpLink(link.peer, false) != link) return;
    const auto send = [this](const auto& target, auto data) { return SendTcpFrame(target, data); };
    const auto state = gamepad_.Snapshot(link);
    if (state.sending || state.starting) gamepad_.Stop(link, send);
    else if (device < 0 || static_cast<size_t>(device) >= ui_->gamepad_inputs.size() ||
             !gamepad_.Start(link, ui_->gamepad_inputs[device].id, send))
      main->set_gamepad_error("无法开启手柄，请检查设备、对端授权以及其他会话占用");
    else main->set_gamepad_error("");
    TickTcpForward();
  });
  main->on_mic_refresh([this, main] {
    ui_->mic_inputs = microphone_.Inputs(); ui_->mic_outputs = microphone_.Outputs();
    std::vector<slint::SharedString> inputs, outputs;
    for (const auto& device : ui_->mic_inputs) inputs.push_back(UiText(device.name));
    for (const auto& device : ui_->mic_outputs) outputs.push_back(UiText(device.name));
    for (auto window : {ui_->main, ui_->wall}) {
      window->set_mic_inputs(std::make_shared<slint::VectorModel<slint::SharedString>>(inputs));
      window->set_mic_outputs(std::make_shared<slint::VectorModel<slint::SharedString>>(outputs));
      window->set_mic_device(0);
    }
  });
  main->on_mic_grant([this, main](bool allowed) {
    const int peer = main->get_mic_selected(), device = main->get_mic_device();
    if (peer < 0 || static_cast<size_t>(peer) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[peer];
    if (!link.host || TcpLink(link.peer, true) != link) return;
    if (allowed && (device < 0 || static_cast<size_t>(device) >= ui_->mic_outputs.size())) return;
    if (allowed && !tool_access_deadlines_.CanGrant(link)) { main->set_mic_error("此会话的工具授权已暂停，请在敏感工具权限中解除暂停"); return; }
    if (!microphone_.Grant(link, allowed, allowed ? ui_->mic_outputs[device].id : 0))
      main->set_mic_error("无法使用所选虚拟麦克风，请刷新设备后重试");
    else main->set_mic_error("");
    TickTcpForward();
  });
  main->on_mic_toggle([this, main] {
    const int peer = main->get_mic_selected(), device = main->get_mic_device();
    if (peer < 0 || static_cast<size_t>(peer) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[peer];
    if (link.host || TcpLink(link.peer, false) != link) return;
    const auto send = [this](const auto& target, auto data) { return SendTcpFrame(target, data); };
    const auto status = microphone_.Snapshot(link);
    if (status.sending || status.starting) microphone_.Stop(link, send);
    else if (device < 0 || static_cast<size_t>(device) >= ui_->mic_inputs.size() ||
             !microphone_.Start(link, ui_->mic_inputs[device].id, send))
      main->set_mic_error("无法开启麦克风，请确认录音权限、对端授权，且其他会话未占用麦克风");
    else main->set_mic_error("");
    TickTcpForward();
  });
  main->on_power_grant([this, main](bool allowed) {
    const int index = main->get_power_selected();
    if (index < 0 || static_cast<size_t>(index) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[index];
    if (!link.host || TcpLink(link.peer, true) != link) return;
    if (allowed && !tool_access_deadlines_.CanGrant(link)) { main->set_power_error("此会话的工具授权已暂停，请在敏感工具权限中解除暂停"); return; }
    power_control_.Grant(link, allowed);
    LOG_INFO("Power permission changed: peer={}, allowed={}", link.peer, allowed);
    TickTcpForward();
  });
  const auto refresh_wake = [this, main] {
    std::vector<slint::SharedString> names;
    for (const auto& target : config_center_->GetWakeTargets()) names.push_back(UiText(target.mac + " · " + target.broadcast));
    main->set_wake_presets(std::make_shared<slint::VectorModel<slint::SharedString>>(names));
    main->set_wake_preset(-1);
  };
  main->on_wake_refresh(refresh_wake);
  main->on_wake_store([this, main, refresh_wake] {
    const auto target = wake_on_lan::Normalize({std::string(main->get_wake_mac()), std::string(main->get_wake_broadcast())});
    if (!target) { main->set_wake_error("请输入有效的单播 MAC 和 IPv4 广播地址"); return; }
    auto targets = config_center_->GetWakeTargets();
    if (std::find(targets.begin(), targets.end(), *target) == targets.end()) targets.push_back(*target);
    if (config_center_->SetWakeTargets(targets) != 0) { main->set_wake_error("保存失败，最多可保存 32 个唤醒目标"); return; }
    refresh_wake(); main->set_wake_error("目标已保存，未发送唤醒包");
  });
  main->on_wake_load([this, main](int index) {
    const auto targets = config_center_->GetWakeTargets();
    if (index < 0 || size_t(index) >= targets.size() || (main->get_wake_proxy() && main->get_wake_allowed())) return;
    main->set_wake_mac(UiText(targets[index].mac)); main->set_wake_broadcast(UiText(targets[index].broadcast));
    main->set_wake_error("");
  });
  main->on_wake_delete([this, main, refresh_wake](int index) {
    auto targets = config_center_->GetWakeTargets();
    if (index < 0 || size_t(index) >= targets.size()) return;
    targets.erase(targets.begin() + index);
    if (config_center_->SetWakeTargets(targets) != 0) { main->set_wake_error("删除保存目标失败"); return; }
    refresh_wake(); main->set_wake_error("");
  });
  main->on_wake_grant([this, main](bool allowed) {
    const int index = main->get_wake_selected();
    if (index < 0 || size_t(index) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[index];
    if (!link.host || TcpLink(link.peer, true) != link) return;
    if (allowed && !tool_access_deadlines_.CanGrant(link)) { main->set_wake_error("此会话的工具授权已暂停，请在敏感工具权限中解除暂停"); return; }
    if (!wake_on_lan_.Grant(link, allowed, {std::string(main->get_wake_mac()), std::string(main->get_wake_broadcast())}))
      main->set_wake_error("无法授权，请检查 MAC、广播地址及连接状态");
    else main->set_wake_error("");
    TickTcpForward();
  });
  main->on_wake_send([this, main] {
    main->set_wake_error("");
    if (main->get_wake_proxy()) {
      const int index = main->get_wake_selected();
      if (index < 0 || size_t(index) >= ui_->tcp_peers.size()) return;
      const auto link = ui_->tcp_peers[index];
      if (link.host || TcpLink(link.peer, false) != link ||
          !wake_on_lan_.Request(link, [this](const auto& peer, auto bytes) { return SendTcpFrame(peer, bytes); }))
        main->set_wake_error("未发送，请确认代理在线并已为此连接授权");
      TickTcpForward(); return;
    }
    const auto target = wake_on_lan::Normalize({std::string(main->get_wake_mac()), std::string(main->get_wake_broadcast())});
    if (!target) { main->set_wake_error("请输入有效的单播 MAC 和 IPv4 广播地址"); return; }
    const auto error = ExecuteNativeWake(*target);
    main->set_wake_error(error.empty() ? "唤醒包已发出，请等待目标上线" :
        error == "broadcast_not_on_local_network" ? "广播地址不属于本机已连接的局域网，请检查网卡及子网" : "唤醒包发送失败，请检查网卡和系统网络权限");
  });
  main->on_power_action([this, main](slint::SharedString action, slint::SharedString delay) {
    main->set_power_error("");
    const int index = main->get_power_selected();
    if (index < 0 || static_cast<size_t>(index) >= ui_->tcp_peers.size()) return;
    const auto link = ui_->tcp_peers[index];
    if (link.host || TcpLink(link.peer, false) != link) return;
    unsigned seconds = 0;
    const auto end = delay.data() + delay.size();
    const auto parsed = std::from_chars(delay.data(), end, seconds);
    if (parsed.ec != std::errc{} || parsed.ptr != end || seconds > 86400) {
      main->set_power_error("请输入 0–86400 之间的整秒数");
      return;
    }
    if (!power_control_.Request(link, std::string(action), seconds,
        [this](const auto& peer, auto data) { return SendTcpFrame(peer, data); }))
      main->set_power_error("操作未发送，请确认授权和连接状态后重试");
    TickTcpForward();
  });
  main->on_tcp_store([this, main] {
    auto presets = config_center_->GetTcpForwardPresets();
    const int editing = main->get_tcp_edit_preset(), selected = main->get_tcp_selected();
    const bool existing = editing >= 0 && size_t(editing) < presets.size();
    TcpForwardPreset preset;
    if (selected >= 0 && size_t(selected) < ui_->tcp_peers.size()) {
      preset.peer = ui_->tcp_peers[selected].peer; preset.host = ui_->tcp_peers[selected].host;
    } else if (existing) { preset.peer = presets[editing].peer; preset.host = presets[editing].host; }
    else { main->set_tcp_error("请选择设备，或载入已有规则后编辑"); return; }
    const auto port = [](slint::SharedString value) -> uint16_t {
      unsigned result = 0;
      const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
      return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && result <= 65535 ? result : 0;
    };
    preset.local = preset.host ? 0 : port(main->get_tcp_local());
    preset.service = port(main->get_tcp_service());
    preset.target = preset.host ? std::string(main->get_tcp_target()) : "127.0.0.1";
    if (!ValidTcpForwardPreset(preset) || !DesktopTcpForward::IsValidTarget(preset.target)) {
      main->set_tcp_error("请输入有效端口及目标主机"); return;
    }
    int index = editing;
    if (existing) presets[editing] = preset;
    else {
      const auto found = std::find(presets.begin(), presets.end(), preset);
      if (found != presets.end()) index = int(found - presets.begin());
      else { index = int(presets.size()); presets.push_back(preset); }
    }
    if (config_center_->SetTcpForwardPresets(presets) != 0) {
      main->set_tcp_error("规则保存失败，请检查配置目录权限；最多保存 32 项"); return;
    }
    main->set_tcp_edit_preset(index); main->set_tcp_draft_host(preset.host); main->set_tcp_draft_peer(UiText(preset.peer));
    main->set_tcp_error(""); TickTcpForward();
  });
  main->on_tcp_load([this, main](int index) {
    const auto presets = config_center_->GetTcpForwardPresets();
    if (index < 0 || size_t(index) >= presets.size()) return;
    const auto& preset = presets[index];
    int selected = -1;
    for (size_t i = 0; i < ui_->tcp_peers.size(); ++i)
      if (ui_->tcp_peers[i].peer == preset.peer && ui_->tcp_peers[i].host == preset.host) { selected = int(i); break; }
    main->set_tcp_selected(selected); main->set_tcp_edit_preset(index);
    main->set_tcp_draft_host(preset.host); main->set_tcp_draft_peer(UiText(preset.peer));
    main->set_tcp_target(UiText(preset.target));
    main->set_tcp_local(UiText(preset.local ? std::to_string(preset.local) : ""));
    main->set_tcp_service(UiText(std::to_string(preset.service)));
    main->set_tcp_error("");
  });
  main->on_tcp_delete([this, main](int index) {
    auto presets = config_center_->GetTcpForwardPresets();
    if (index < 0 || size_t(index) >= presets.size()) return;
    presets.erase(presets.begin() + index);
    if (config_center_->SetTcpForwardPresets(presets) != 0) { main->set_tcp_error("删除规则失败，请检查配置目录权限"); return; }
    for (auto window : {ui_->main, ui_->wall}) {
      const int editing = window->get_tcp_edit_preset();
      if (editing == index) { window->set_tcp_edit_preset(-1); window->set_tcp_draft_peer(""); }
      else if (editing > index) window->set_tcp_edit_preset(editing - 1);
    }
    main->set_tcp_error(""); TickTcpForward();
  });
  main->on_tcp_add([this,main](int index, slint::SharedString local, slint::SharedString service, slint::SharedString target) {
    const auto& peers = ui_->tcp_peers;
    if (index < 0 || static_cast<size_t>(index) >= peers.size() ||
        TcpLink(peers[index].peer, peers[index].host) != peers[index]) {
      main->set_tcp_error("请选择已连接的设备");
      return;
    }
    const auto parse = [](const char* text) -> uint16_t {
      unsigned port = 0;
      const auto end = text + std::strlen(text);
      const auto result = std::from_chars(text, end, port);
      return result.ec == std::errc{} && result.ptr == end && port <= 65535 ? port : 0;
    };
    if (!tool_access_deadlines_.CanGrant(peers[index])) { main->set_tcp_error("此会话的工具授权已暂停，请在敏感工具权限中解除暂停"); return; }
    main->set_tcp_error(UiText(tcp_forward_.Add(peers[index], parse(local.data()), parse(service.data()),
        peers[index].host ? std::string(target) : "127.0.0.1")));
    TickTcpForward();
  });
  main->on_tcp_stop([this](int index) {
    if (index >= 0 && static_cast<size_t>(index) < ui_->tcp_rule_ids.size())
      tcp_forward_.Remove(ui_->tcp_rule_ids[index], [this](const auto& link, auto data) { return SendTcpFrame(link,data); });
    TickTcpForward();
  });
  main->on_connection_mode_changed([this, main](bool lan_mode) {
    if (!IdConnectionsAllowed()) return;
    const auto mode = lan_mode ? ConfigCenter::CONNECTION_MODE::DIRECT_IP
                               : ConfigCenter::CONNECTION_MODE::DEVICE_ID;
    if (config_center_->SetConnectionMode(mode) != 0) {
      LOG_WARN("Could not save connection mode preference");
      main->set_offline_warning(UiText(
          localization::Literal("无法保存连接模式，下次启动可能不会恢复当前模式。", localization_language_index_)));
    }
  });
  main->on_toggle_gallery_fullscreen(
      [this] { ToggleGalleryFullscreen(); });
  main->on_gallery_action(
      [this, main](slint::SharedString action, slint::SharedString value) {
        GalleryAction(std::string(action), std::string(value),
                      main->get_gallery_mode());
      });
  main->on_gallery_swap([this, main](slint::SharedString source,
                                     slint::SharedString target) {
    if (!main->get_gallery_mode()) return true;
    auto updated = ui_->gallery;
    if (!updated.SwapPositions(std::string(source), std::string(target),
                               ui_->gallery_ids))
      return true;
    if (!updated.Save(ui_->gallery_path)) return false;
    ui_->gallery = std::move(updated);
    ui_->gallery_synced = {};
    SyncGallery();
    return true;
  });
  main->on_gallery_add_device(
      [this](slint::SharedString id, slint::SharedString password,
             slint::SharedString group, bool remember) {
        return AddGalleryDevice(std::string(id), std::string(password),
                                std::string(group), remember);
      });
  main->on_gallery_add_ip(
      [this](slint::SharedString endpoint, slint::SharedString password,
             slint::SharedString group, bool remember) {
        return AddGalleryDevice(std::string(endpoint), std::string(password),
                                std::string(group), remember, true);
      });
  main->on_gallery_import_recent([this](slint::SharedString group) {
    return ImportGalleryRecent(std::string(group));
  });
  main->on_device_group_action(
      [this, main](slint::SharedString action, slint::SharedString value) {
        DeviceGroupAction(std::string(action), std::string(value),
                          main->get_gallery_mode());
      });
  main->on_device_group_save([this, main](slint::SharedString group) {
    return SaveDeviceGroups(std::string(group), main->get_gallery_mode());
  });
  main->on_recent_group_selected([this](int index) {
    if (index == 1) ui_->recent_group_filter = "";
    else if (index >= 2 && index - 2 < int(ui_->recent_filter_groups.size()))
      ui_->recent_group_filter = ui_->recent_filter_groups[index - 2];
    else ui_->recent_group_filter.reset();
    SyncMainWindow();
  });
  main->on_recent_direction_selected([this] { SyncMainWindow(); });
  main->on_rename_group(
      [this, main](slint::SharedString old_name, slint::SharedString new_name) {
        return RenameGroup(std::string(old_name), std::string(new_name),
                           main->get_gallery_mode());
      });
  main->on_delete_group([this](slint::SharedString name) {
    return DeleteGroup(std::string(name));
  });
  main->on_delete_announcement([this](slint::SharedString id,
                                          slint::SharedString revision) {
    const auto parse = [](const slint::SharedString& value)
        -> std::optional<int64_t> {
      const std::string_view text(value.data());
      int64_t number = 0;
      const auto result =
          std::from_chars(text.data(), text.data() + text.size(), number);
      if (result.ec != std::errc{} ||
          result.ptr != text.data() + text.size() || number <= 0)
        return std::nullopt;
      return number;
    };
    const auto announcement_id = parse(id);
    const auto announcement_revision = parse(revision);
    if (!announcement_id || !announcement_revision) return;
    announcements_.Dismiss(*announcement_id, *announcement_revision);
    SyncAnnouncements();
  });
  main->on_refresh_announcements([this] { announcements_.Refresh(); });
  main->on_read_all_announcements([this] {
    announcements_.ReadAll();
    SyncAnnouncements();
  });
  main->on_open_announcement_link([this](slint::SharedString link) {
    const std::string url(link);
    if (announcement_text::IsWebUrl(url)) OpenUrl(url);
  });
  main->on_load_more_announcements([this] {
    announcements_.LoadMore();
    SyncAnnouncements();
  });
  main->on_open_announcement([this](slint::SharedString id,
                                         slint::SharedString revision) {
    const auto snapshot = announcements_.Get();
    for (const auto& item : snapshot.items) {
      if (std::to_string(item["id"].get<int64_t>()) != id.data() ||
          std::to_string(item["revision"].get<int64_t>()) != revision.data())
        continue;
      ui_->announcement_selected_id = id.data();
      ui_->announcement_selected_revision = revision.data();
      ui_->announcement_version = UINT64_MAX;
      announcements_.Read(item["id"], item["revision"]);
      SyncAnnouncements();
      break;
    }
  });
  main->window().on_close_requested([this, main] {
    // Closing DeskHub disconnects its remote sessions. The connection window
    // still minimizes to the tray without terminating the application.
    if (main->get_gallery_mode()) CloseGalleryWindow();
    else MinimizeMainWindowToTray();
    return slint::CloseRequestResponse::HideWindow;
  });
  main->on_main_title_drag([this, main](int phase, float x, float y) {
    if (ui_) {
      DragWindow(ui_->Window(main->get_gallery_mode()), phase, x, y,
                 main->get_gallery_mode() ? ui_->gallery_drag : ui_->main_drag);
    }
  });
  main->on_minimize_main_window([this, main] {
    if (ui_) {
      main->window().set_minimized(true);
    }
  });
  main->on_close_main_window([this, main] {
    if (!ui_) {
      return;
    }
    if (main->get_gallery_mode()) CloseGalleryWindow();
    else MinimizeMainWindowToTray();
    main->hide();
  });
  main->on_copy_local_id([this] {
    if (!SDL_SetClipboardText(client_id_)) {
      LOG_WARN("Copy local id failed: {}", SDL_GetError());
      return false;
    }
    return true;
  });
  main->on_copy_password([this](slint::SharedString password) {
    return !password.empty() && clipboard_.SetLocalTextWithoutSync(std::string(password));
  });
  main->on_signal_reconnect_requested([this](bool register_device) {
#ifdef _WIN32
    if (DetachedHostFrontend() && service_host_in_other_session_) {
      offline_warning_text_ = localization::host_other_session[localization_language_index_];
      show_offline_warning_window_ = true;
      return;
    }
#endif
    LOG_INFO("Signal reconnect requested from the status bar");
    if (ForceSignalReconnect(register_device) != 0) {
      LOG_WARN("Signal reconnect could not be started");
      offline_warning_text_ = localization::host_reconnect_failed[localization_language_index_];
      show_offline_warning_window_ = true;
    }
  });
  main->on_toggle_password_visibility([this, main] {
    show_password_ = !show_password_;
    main->set_password_visible(show_password_);
  });
  main->on_reset_password([this, main](slint::SharedString value) {
    const std::string password(value);
    if (!main->get_lan_mode()) return RequestPasswordChange(password);
    if (!lan::ValidPassword(password)) return false;
    if (!LanAvailable()) return true;  // The initialization error is shown on the main view.
    try {
      lan_error_.clear();
      lan_->SetPassword(password);
      main->set_lan_password_pending(lan_->password_pending());
    } catch (const std::exception& error) {
      lan_error_ = error.what();
    }
    return true;
  });
  main->on_refresh_password([this] {
    const auto password = GenerateRandomPassword(password_saved_);
    if (!password) {
      LOG_ERROR("Could not generate a random password");
      offline_warning_text_ = localization::failed[localization_language_index_];
      show_offline_warning_window_ = true;
      return;
    }
    RequestPasswordChange(*password);
  });
  main->on_lan_select_address([this, main](slint::SharedString address) {
    if (!LanAvailable()) {
      main->set_lan_endpoint_error(UiText(lan_error_.empty() ? "Busy" : lan_error_));
      return false;
    }
    try {
      lan_->identity().SelectAddress(std::string(address));
      const auto port =
          UiText(std::to_string(lan_->PortFor(std::string(address))));
      main->set_lan_listener_ip(address);
      main->set_lan_listener_ipv6(std::string(address).find(':') !=
                                  std::string::npos);
      main->set_lan_listener_port(port);
      main->set_lan_local_port(port);
      main->set_lan_port_dirty(false);
      main->set_lan_endpoint_error("");
      return true;
    } catch (const std::exception& error) {
      main->set_lan_endpoint_error(UiText(error.what()));
      return false;
    }
  });
  main->on_lan_configure([this, main](slint::SharedString address,
                                      slint::SharedString port) {
    if (!LanAvailable()) {
      main->set_lan_endpoint_error(UiText(lan_error_.empty() ? "Busy" : lan_error_));
      return false;
    }
    try {
      const auto port_number = lan::ParsePort(std::string(port));
      lan_->Configure(std::string(address), port_number);
      const auto normalized_port = UiText(std::to_string(port_number));
      main->set_lan_listener_ip(address);
      main->set_lan_listener_ipv6(std::string(address).find(':') !=
                                  std::string::npos);
      main->set_lan_listener_port(normalized_port);
      main->set_lan_local_port(normalized_port);
      main->set_lan_port_dirty(false);
      lan_error_.clear();
      main->set_lan_endpoint_error("");
      return true;
    } catch (const std::exception& error) {
      main->set_lan_endpoint_error(UiText(error.what()));
      return false;
    }
  });
  main->on_lan_reset_password([this] {
    if (LanAvailable()) {
      lan_error_.clear();
      lan_->ResetPassword();
    }
  });
  main->on_lan_copy_text([this](slint::SharedString value) {
    if (!SDL_SetClipboardText(std::string(value).c_str())) {
      lan_error_ = "Cannot copy text";
      return false;
    }
    return true;
  });
  main->on_lan_prepare_connect([this, main, gallery_window](slint::SharedString endpoint, bool use_saved_password) {
    if (ui_->Window(!gallery_window)->get_lan_open() || lan_connecting_)
      return UiText("Busy");
    try {
      const auto [address, port] = lan::ParseEndpoint(Trim(std::string(endpoint)), 52888);
      if (!LanAvailable()) return UiText(lan_error_.empty() ? "Busy" : lan_error_);
      lan_expected_key_.clear();
      lan_saved_password_ = false;
      main->set_lan_key_change("");
      main->set_lan_prompt_endpoint(UiText(lan::FormatEndpoint(address, port)));
      main->set_lan_remote_address(UiText(address));
      main->set_lan_remote_port(UiText(std::to_string(port)));
      main->set_lan_retry_after(lan_->RetryAfter(address, port));
      // History is newest first. Match both address and port, and only use
      // the latest matching record when an endpoint has been reused.
      for (const auto& [_, recent] : recent_connections_) {
        if (recent.lan.address != address ||
            recent.lan.port != port)
          continue;
        lan_expected_key_ = recent.lan.fingerprint;
        if (use_saved_password && recent.remember_password && lan::ValidAccessPassword(recent.password) &&
            (!lan::IsDnsName(address) ||
             lan::ValidFingerprint(lan_expected_key_))) {
          lan_saved_password_ = true;
          main->set_lan_access_password(UiText(recent.password));
          main->set_lan_remember_password(true);
        }
        break;
      }
      lan_error_.clear();
      main->set_lan_message("");
      return slint::SharedString{};
    } catch (const std::exception& error) {
      return UiText(error.what());
    }
  });
  main->on_lan_cancel_connect([this, main] {
    if (lan_ && lan_connecting_) lan_->Close(lan_connecting_);
    lan_connecting_.reset();
    main->set_lan_connecting(false);
    lan_error_.clear();
    main->set_lan_message("");
  });
  main->on_lan_connect([this, main](slint::SharedString address,
                              slint::SharedString port,
                              slint::SharedString password, bool remember) {
    try {
      ConnectLan(std::string(address), lan::ParsePort(std::string(port)),
                 std::string(password), remember, main->get_gallery_mode());
      if (lan_connecting_) main->set_lan_key_change("");
    } catch (const std::exception& error) {
      lan_error_ = error.what();
    }
    main->set_lan_connecting(lan_connecting_ != nullptr);
    main->set_lan_message(UiText(lan_error_));
  });
  main->on_connect_requested(
      [this](slint::SharedString id) { ConnectFromUi(std::string(id)); });
  main->on_format_remote_id([](slint::SharedString value) {
    return UiText(FormatRemotePeerIdInput(std::string_view(value)));
  });
  main->on_recent_connect(
      [this](slint::SharedString id) { ConnectFromUi(std::string(id)); });
  main->on_recent_disconnect([this](slint::SharedString id) {
    const std::string remote_id(id);
    if (auto props = FindRemoteSession(remote_id);
        props && props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        !props->closing_) {
      DisconnectSession(props->remote_id_);
      SyncMainWindow();
    }
  });
  main->on_recent_edit_alias(
      [this](slint::SharedString id, slint::SharedString alias) {
        const std::string remote_id(id);
        const std::string trimmed = Trim(std::string(alias));
        if (trimmed.empty()) {
          settings_.EraseRecentConnectionAlias(remote_id);
        } else {
          settings_.SetRecentConnectionAlias(remote_id, trimmed);
        }
        settings_.SaveRecentConnectionAliases();
        reload_recent_connections_ = true;
        ui_->gallery_synced = {};
      });
  main->on_recent_delete([this](slint::SharedString id) {
    const std::string remote_id(id);
    const auto connection = std::find_if(
        recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& entry) { return entry.second.remote_id == remote_id; });
    if (connection != recent_connections_.end()) {
      if (thumbnail_->DeleteThumbnail(connection->first) != 0) return;
      if (ui_->gallery.HasAssignments(remote_id) && !ui_->gallery.Contains(remote_id)) {
        auto updated = ui_->gallery;
        updated.Forget(remote_id);
        if (updated.Save(ui_->gallery_path)) ui_->gallery = std::move(updated);
      }
      settings_.EraseRecentConnectionAlias(remote_id);
      settings_.SaveRecentConnectionAliases();
      reload_recent_connections_ = true;
    }
  });
  main->on_browse_save_path([this, main, gallery_window] {
    const auto& title =
        localization::file_transfer_save_path[localization_language_index_];
#if _WIN32
    if (exit_ || ui_->file_dialog_open) return;
    const HWND owner = main->window().win32_hwnd();
    if (!owner) return;
    try {
      std::stop_source stop;
      std::packaged_task<std::string()> select(
          [owner, title, initial_folder = std::string(main->get_file_save_path()),
           token = stop.get_token()] {
            return ChooseWindowsFolder(owner, title, initial_folder, token);
          });
      auto result = select.get_future();
      std::thread(std::move(select)).detach();
      ui_->receive_folder_dialog.emplace(gallery_window, std::move(stop),
                                         std::move(result));
      main->set_receive_folder_pending(true);
      ui_->file_dialog_open = true;
    } catch (const std::system_error& error) {
      LOG_WARN("Failed to start the Windows folder picker: {}", error.what());
    }
#else
    (void)gallery_window;
    const char* folder = tinyfd_selectFolderDialog(
        title.c_str(),
        file_transfer_save_path_buf_[0] ? file_transfer_save_path_buf_
                                        : nullptr);
    if (folder) {
      main->set_file_save_path(folder);
    }
#endif
  });
  BindTrustedDeviceCallbacks(gallery_window);
  main->on_save_settings([this, main] {
    return SaveSettingsFromUi(main->get_gallery_mode());
  });
  main->on_cancel_settings([this, main] {
    ResetSettingsUi(main->get_gallery_mode());
  });
#if defined(__OHOS__)
  main->on_refresh_autostart_status([] { RefreshHarmonyAutostartStatus(); });
#endif
  main->on_save_self_hosted_settings([this, main] {
    // Stage the endpoint until the surrounding settings dialog is confirmed.
    return !main->get_self_hosted_enabled() || ValidateSelfHostedSettingsFromUi(main->get_gallery_mode());
  });
  main->on_cancel_update([this] {
#if CROSSDESK_HAS_UPDATER
    if (updater_ && updater_->busy()) updater_->Cancel();
#endif
  });
  main->on_open_manual_download([this] {
    const auto& latest = update_checker_->latest();
    OpenUrl(latest && !latest->download_url.empty() ? latest->download_url
                                                   : crossdesk::release_channel::releases);
  });
  main->on_open_download([this, main] {
#if CROSSDESK_HAS_UPDATER
    const auto& latest = update_checker_->latest();
    if (updater_ && updater_->busy()) return;
    if (updater_ && latest && updater_->Available(latest->update_envelope, latest->version)) {
      update_confirmation_envelope_ = latest->update_envelope;
      main->set_about_open(false);
      main->set_update_open(true);
      main->set_update_confirm_open(true);
      return;
    }
#endif
    main->invoke_open_manual_download();
  });
  main->on_confirm_update([this, main] {
    if (!main->get_update_confirm_open()) return;
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_update_confirm_open(false);
#if CROSSDESK_HAS_UPDATER
    const auto& latest = update_checker_->latest();
    // Only an explicit confirmation may start a download, for the exact signed offer shown.
    if (!updater_ || updater_->busy() || !latest ||
        latest->update_envelope != update_confirmation_envelope_ ||
        !updater_->Available(latest->update_envelope, latest->version)) return;
    update_confirmation_envelope_.clear();
    updater_->Start(latest->update_envelope);
    // Disable both windows immediately, before the next polling tick.
    for (const auto& window : {ui_->main, ui_->wall}) {
      window->set_update_install_busy(updater_->busy());
      window->set_update_install_failed(
          updater_->state() == updater::Controller::State::Failed);
      window->set_update_install_status("");
    }
#endif
  });
  about::Populate(ui_->Window(gallery_window));
  main->on_open_about_link([this](slint::SharedString url) {
    const std::string link(url);
    if (link.starts_with("https://")) OpenUrl(link);
  });
  main->on_open_release_page([this] { OpenUrl(release_channel::releases); });
  main->on_open_website([this] { OpenUrl("https://crossdesk.cn"); });
  main->on_open_feedback_github([this, main] {
    if (!OpenUrl("https://github.com/kunkundi/crossdesk/issues/new/choose")) {
      main->set_feedback_succeeded(false);
      main->set_feedback_status(UiText(localization::Literal(
          "无法打开浏览器，请访问 GitHub 项目页面。", localization_language_index_)));
    }
  });
  main->on_export_diagnostic_logs([this] { ExportDiagnosticLogs(); });
  main->on_open_afdian_sponsor([this] {
    OpenUrl("https://afdian.com/a/kunkundi");
  });
  main->on_open_github_sponsor([this] {
    OpenUrl("https://github.com/sponsors/kunkundi");
  });
  main->on_open_kofi_sponsor([this] {
    OpenUrl("https://ko-fi.com/kunkundi");
  });
  main->on_dismiss_release_welcome([this] {
    ui_->main->set_release_welcome_open(false);
    // Retry if the initial write failed while the dialog was on screen.
    if (config_center_->GetLastPresentedRelease() != CROSSDESK_VERSION &&
        config_center_->SetLastPresentedRelease(CROSSDESK_VERSION) != 0) {
      LOG_WARN("Could not persist the displayed release version");
    }
  });
  main->on_check_for_updates([this] {
    update_checker_->RequestCheck();
    SyncMainWindow();
  });
  main->on_connection_cancel([this] {
    const auto props = FindRemoteSession(ui_->connection_dialog_remote_id);
    if (!props) {
      show_connection_status_window_ = false;
      return;
    }
    DisconnectSession(props->remote_id_);
    re_enter_remote_id_ = true;
    show_connection_status_window_ = false;
  });
  main->on_connection_acknowledge([this] {
    const auto props = FindRemoteSession(ui_->connection_dialog_remote_id);
    if (props) {
      const MiniRtcConnectionStatus status = props->connection_status_.load();
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionNoSuchTransmissionId ||
          status == MiniRtcConnectionStatus::MiniRtcConnectionRemoteUnavailable) {
        DisconnectSession(props->remote_id_);
        re_enter_remote_id_ = true;
      }
    }
    show_connection_status_window_ = false;
  });
  main->on_connection_submit_password([this](slint::SharedString value,
                                             bool remember) {
    const auto props = FindRemoteSession(ui_->connection_dialog_remote_id);
    const std::string password(value);
    if (!props || password.empty() || password.size() > 128) {
      return;
    }
    if (!props->connection_auth_.Begin(password)) return;
    std::memset(props->remote_password_, 0, sizeof(props->remote_password_));
    std::memcpy(props->remote_password_, password.data(), password.size());
    props->remember_password_ = remember;
    props->rejoin_ = true;
  });
  main->on_open_permissions([this, main] {
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ = false;
    mac_permission_dialog_requested_ = true;
    show_request_permission_window_ = true;
    if (main->get_gallery_mode()) ShowMainWindow();
#endif
  });
  main->on_dismiss_permissions([this] {
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ = true;
    mac_permission_dialog_requested_ = false;
    show_request_permission_window_ = false;
#endif
  });
  main->on_retry_permission_migration([this] {
#ifdef __APPLE__
    StartMacPermissionMigration(true);
#endif
  });
  main->on_request_screen_recording_permission([this] {
#ifdef __APPLE__
    OpenScreenRecordingPreferences();
    mac_screen_recording_permission_requested_ = true;
    RefreshMacPermissionStatus(true);
#endif
  });
  main->on_install_virtual_microphone([this] {
#ifdef __APPLE__
    OpenMacMicrophoneInstaller();
#endif
  });
  main->on_request_accessibility_permission([this] {
#ifdef __APPLE__
    OpenAccessibilityPreferences();
    mac_accessibility_permission_requested_ = true;
    RefreshMacPermissionStatus(true);
#endif
  });
  main->on_open_portable_service([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::installing) return;
    JoinPortableWindowsServiceInstallThread();
    portable_service_prompt_checked_ = false;
    CheckPortableWindowsService();
    portable_service_needs_repair_ =
        portable_service_needs_repair_ || portable_service_installed_;
    portable_service_install_state_.store(PortableServiceInstallState::idle,
                                          std::memory_order_release);
    show_portable_service_install_window_ = true;
    ShowMainWindow();
#endif
  });
  main->on_install_portable_service([this, main] {
#if _WIN32 && CROSSDESK_PORTABLE
    portable_service_do_not_remind_ = false;
    main->set_portable_service_do_not_remind(false);
    if (main->get_gallery_mode()) ui_->main->show();
    StartPortableWindowsServiceInstall();
#endif
  });
  main->on_cancel_portable_service([this, main] {
#if _WIN32 && CROSSDESK_PORTABLE
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::installing) {
      return;
    }
    portable_service_do_not_remind_ =
        main->get_portable_service_do_not_remind();
    if (portable_service_do_not_remind_ && !portable_service_needs_repair_) {
      portable_service_prompt_suppressed_ = true;
      config_center_->SetPortableServicePromptSuppressed(true);
      show_portable_service_prompt_suppressed_window_ = true;
    }
    show_portable_service_install_window_ = false;
#endif
  });
  main->on_acknowledge_portable_service([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    show_portable_service_install_window_ = false;
    portable_service_installed_ =
        portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::succeeded;
    JoinPortableWindowsServiceInstallThread();
#endif
  });
  main->on_acknowledge_portable_service_suppressed([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    show_portable_service_prompt_suppressed_window_ = false;
#endif
  });
}

void GuiApplication::SyncMacosModifierSwapSetting() {
  const bool saved = config_center_->IsSwapMacosCtrlCmd();
  for (const auto& main : {ui_->main, ui_->wall})
    main->invoke_sync_swap_macos_ctrl_cmd(saved);
  for (auto& [_, view] : ui_->streams)
    view.window->set_swap_macos_ctrl_cmd(saved);
}

void GuiApplication::BindStreamCallbacks(StreamView& view) {
  auto& stream = view.window;
  const auto clipboard_policy = clipboard_.LocalPolicy(view.session->remote_id_);
  stream->set_clipboard_send_enabled(clipboard_policy.send);
  stream->set_clipboard_receive_enabled(clipboard_policy.receive);
  stream->on_change_clipboard_policy([this, &view](bool send, bool receive) {
    const auto old = clipboard_.LocalPolicy(view.session->remote_id_);
    if (!clipboard_.SetLocalPolicy(view.session->remote_id_, {send, receive})) {
      view.window->set_clipboard_send_enabled(old.send);
      view.window->set_clipboard_receive_enabled(old.receive);
      view.window->set_clipboard_settings_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    for (auto& [_, other] : ui_->streams) {
      if (other.session->device_preference_key_ != view.session->device_preference_key_) continue;
      other.window->set_clipboard_send_enabled(send);
      other.window->set_clipboard_receive_enabled(receive);
      other.window->set_clipboard_settings_error("");
    }
  });
#if defined(__APPLE__)
  stream->on_fullscreen_video_inset([&view](float width, float height) {
    return StreamWindowVideoTransitionInset(view.window->window().appkit_view(), width, height);
  });
#endif
  stream->on_place_control_pointer([&view](float x, float y) {
    return PlaceStreamControlPointer(view.window->window(), x, y);
  });
  stream->set_mouse_sensitivity_percent(config_center_->GetMouseSensitivityPercent());
  stream->set_wheel_sensitivity_percent(
      config_center_->GetWheelSensitivityPercent(view.session->device_preference_key_));
  stream->on_save_input_sensitivity([this, &view](int mouse, int wheel) {
    auto& window = view.window;
    const int old_mouse = config_center_->GetMouseSensitivityPercent();
    const auto& device = view.session->device_preference_key_;
    const int old_wheel = config_center_->GetWheelSensitivityPercent(device);
    if (mouse == old_mouse && wheel == old_wheel) return;
    if (config_center_->SetInputSensitivity(device, mouse, wheel) != 0) {
      window->set_mouse_sensitivity_percent(old_mouse);
      window->set_wheel_sensitivity_percent(old_wheel);
      window->set_sensitivity_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    for (auto& [_, other] : ui_->streams) {
      if (mouse != old_mouse) other.window->set_mouse_sensitivity_percent(mouse);
      if (other.session->device_preference_key_ == device) {
        other.window->set_wheel_sensitivity_percent(wheel);
        other.window->set_sensitivity_error("");
      }
    }
    if (mouse != old_mouse) ResetPointerMotion();
  });
  stream->set_swap_macos_ctrl_cmd(config_center_->IsSwapMacosCtrlCmd());
  stream->on_save_swap_macos_ctrl_cmd([this, &view](bool enabled) {
    auto& window = view.window;
    const bool previous = config_center_->IsSwapMacosCtrlCmd();
    if (enabled == previous) return;
    if (config_center_->SetSwapMacosCtrlCmd(enabled) != 0) {
      window->set_swap_macos_ctrl_cmd(previous);
      window->set_sensitivity_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    window->set_sensitivity_error("");
    SyncMacosModifierSwapSetting();
  });
  stream->on_dismiss_remote_update([&view] {
    std::lock_guard lock(view.session->remote_version_mutex_);
    view.session->remote_update_dismissed_ = true;
  });
  const auto close_window = [this, &view] {
    const auto& props = view.session;
    if (view.fixed_display >= 0) {
      if (ui_->focused_stream == &view) ReleaseControl();
      view.video->stream_window_open_ = false;
      props->display_subscription_dirty_ = true;
    } else if (props->wall_managed_) {
      if (ui_->gallery_control_id.empty() && controlled_remote_id_ == props->remote_id_)
        ReleaseControl();
      if (microphone_target_ == props) StopMicrophone();
      props->stream_window_open_ = false;
    } else if (FindRemoteSession(props->remote_id_) == props) {
      DisconnectSession(props->remote_id_);
    }
  };
  stream->window().on_close_requested([close_window] {
    close_window();
    // The next UI tick detaches the renderer and native chrome before hiding.
    return slint::CloseRequestResponse::KeepWindowShown;
  });
  stream->on_close_stream_window(close_window);
  stream->on_stream_title_drag([&view](int phase, float x, float y) {
    DragWindow(view.window, phase, x, y, view.drag);
  });
  stream->on_minimize_stream_window([&view] {
    view.ObserveWindowState();
#if defined(__APPLE__)
    MinimizeMacStreamWindow(view.window->window().appkit_view());
#else
    view.window->window().set_minimized(true);
#endif
  });
  stream->on_toggle_maximize_stream_window([&view] {
    view.ObserveWindowState();
    auto& window = view.window->window();
    const bool maximize = !window.is_maximized();
    view.window->set_window_maximized(maximize);
    window.set_maximized(maximize);
  });
  stream->on_open_display_windows([this, &view] {
    const auto& props = view.session;
    if (!props->multiple_displays_supported_ || !props->peer_ || props->closing_) return;
    std::lock_guard metadata_lock(props->remote_version_mutex_);
    std::lock_guard frame_lock(props->display_frames_mutex_);
    for (size_t index = 0; index < props->display_info_list_.size() && index < kMaxDisplaySlots; ++index) {
      if (int(index) == props->selected_display_ ||
          props->display_info_list_[index].width <= 0 || props->display_info_list_[index].height <= 0) continue;
      if (props->display_frames_.size() >= kMaxSubscribedDisplays - 1) break;
      auto& frame = props->display_frames_[int(index)];
      if (!frame) {
        frame = std::make_shared<RemoteSession>();
        frame->remote_id_ = props->remote_id_;
      }
      frame->stream_window_open_ = true;
    }
    props->display_subscription_dirty_ = true;
  });
  stream->on_switch_display([this, &view](int index) {
    const auto& props = view.session;
    if (!props->peer_ || index < 0 || view.fixed_display >= 0) return;
    {
      std::lock_guard lock(props->remote_version_mutex_);
      if (index >= static_cast<int>(props->display_info_list_.size())) return;
    }
    if (index == props->selected_display_) return;
    if (controlled_remote_id_ == props->remote_id_) ReleaseControl();
    {
      std::lock_guard route_lock(props->display_frames_mutex_);
      std::lock_guard delivery_lock(props->video_delivery_mutex_);
      props->selected_display_ = index;
      props->input_display_ = index;
      if (auto it = props->display_frames_.find(index); it != props->display_frames_.end())
        it->second->stream_window_open_ = false;
      props->display_subscription_dirty_ = true;
      if (auto renderer = props->GetVideoRenderer()) renderer->DiscardStream(props->remote_id_);
      std::lock_guard frame_lock(props->video_frame_mutex_);
      props->front_frame_.reset(); props->front_bgra_frame_.reset(); props->back_frame_.reset();
      props->video_width_ = props->video_height_ = 0;
      ++props->video_frame_sequence_;
    }
    NotifyVideoFrameReady(*props);
    view.window->global<ui::RemoteCursor>().invoke_reset();
    // The presentation belongs to the session. Other open display windows
    // still need its most recent bitmap and cursor sequence.
    // Multi-display peers route independently; changing this window must not
    // change another controller's primary capture.
    if (props->multiple_displays_supported_) return;
    RemoteAction action{};
    action.type = ControlType::display_id;
    action.d = index;
    const std::string message = action.to_json();
    MiniRtcSendReliableDataFrame(props->peer_, message.c_str(), message.size(),
                          props->control_data_label_.c_str());
  });
  stream->on_send_shortcut([&view](slint::SharedString shortcut) {
    const auto& props = view.session;
    if (!props->peer_ || !props->control_mouse_ ||
        props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      return;
    }
    const std::string name(shortcut);
    if (name != "Ctrl+Alt+Del" && name != "Win+L") return;
    {
      std::lock_guard lock(props->remote_version_mutex_);
      if (props->remote_platform_ != HostPlatform::Windows) return;
    }
    RemoteAction action{};
    action.type = ControlType::service_command;
    action.c.flag = name == "Ctrl+Alt+Del"
                        ? ServiceCommandFlag::send_sas
                        : ServiceCommandFlag::lock_workstation;
    const std::string message = action.to_json();
    MiniRtcSendReliableDataFrame(props->peer_, message.c_str(), message.size(),
                          props->control_data_label_.c_str());
  });
  const auto send_privacy = [&view](bool relock) {
    const auto& props = view.session;
    if (!props->peer_ || (!relock && !props->control_mouse_) ||
        props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) return;
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    {
      std::lock_guard lock(props->privacy_status_mutex_);
      const auto& status = props->privacy_status_;
      const uint64_t now = SDL_GetTicks();
      const auto controls = GetPrivacyControlState(
          status, props->privacy_status_received_, props->privacy_command_pending_,
          now - props->privacy_status_tick_, now - props->privacy_command_tick_);
      const bool can_lock = props->privacy_status_received_ && status.supported &&
          now - props->privacy_status_tick_ <= 5000 &&
          (!props->privacy_command_pending_ || now - props->privacy_command_tick_ >= 15000);
      if (!props->privacy_desktop_available_ || !(relock ? can_lock : controls.can_toggle)) return;
      action.pc.flag = relock ? PrivacyCommandFlag::lock
          : controls.active ? PrivacyCommandFlag::disable : PrivacyCommandFlag::enable;
      action.pc.block_local_input = true;
      props->privacy_command_pending_ = true;
      props->privacy_command_tick_ = now;
      props->privacy_request_revision_ = status.revision;
    }
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                              props->control_data_label_.c_str()) != 0) {
      std::lock_guard lock(props->privacy_status_mutex_);
      props->privacy_command_pending_ = false;
      if (!relock) props->privacy_status_received_ = false;
      LOG_WARN("Privacy command send failed");
    }
  };
  stream->on_toggle_privacy([send_privacy] { send_privacy(false); });
  stream->on_lock_privacy([send_privacy] { send_privacy(true); });
  stream->on_dismiss_privacy_unlock([&view] {
    std::lock_guard lock(view.session->privacy_status_mutex_);
    view.session->privacy_unlock_notice_ = false;
  });
  stream->on_choose_cursor_mode([this, &view](int mode) {
    if (mode < int(CursorMode::local) || mode > int(CursorMode::game)) return;
    if (!AcceptStreamInput(view)) return;
    UnlockMouse();
    ReleasePressedMouseButtons();
    ResetPointerMotion();
    view.fallback_until = 0;
    view.cursor_mode = static_cast<CursorMode>(mode);
    // Following the host is independent of capturing the local mouse. Only
    // an explicit game-mode selection may confine the system pointer.
    const bool game = view.cursor_mode == CursorMode::game;
    if (game && view.session->relative_mouse_supported_ && view.overlay.available &&
        PollLockedMouse(view, true)) {
      ui_->relative_input = true;
      keyboard_.SetMouseLocked(true);
      view.window->set_cursor_locked(true);
    } else if (game || (view.cursor_mode == CursorMode::remote && !view.overlay.position_ready)) {
      view.cursor_mode = CursorMode::local;
      view.fallback_until = SDL_GetTicks() + 2500;
    }
    view.window->set_cursor_mode(int(view.cursor_mode));
  });
  stream->on_toggle_mouse_control([this, &view] {
    const auto& props = view.session;
    if (!props->connection_established_) {
      return;
    }
    props->control_mouse_ = !props->control_mouse_;
    props->enable_mouse_control_ = props->control_mouse_;
    SetStreamKeyboardFocus(view, true);
  });
  const auto change_video_settings = [&view](int quality, int frame_rate_index,
                                          int preference, int full_chroma = -1, int hdr_video = -1) {
    const auto& props = view.session;
    if (!props->peer_ ||
        props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
      return;
    RemoteAction action{};
    action.type = ControlType::video_settings;
    if (frame_rate_index < 0 || frame_rate_index >= int(kVideoFrameRates.size())) return;
    action.vs = {quality, kVideoFrameRates[frame_rate_index], preference};
    if (!ValidVideoSettings(action.vs) ||
        (action.vs.frame_rate > 60 && !props->high_frame_rate_supported_))
      return;
    {
      std::lock_guard lock(props->video_settings_mutex_);
      if (!props->video_settings_supported_ || props->video_settings_pending_) return;
      action.vs.color_settings = props->full_chroma_supported_ || props->hdr_video_supported_;
      action.vs.hdr_settings = props->hdr_video_supported_;
      action.vs.hdr_video = props->hdr_video_supported_ &&
          (hdr_video < 0 ? props->video_settings_.hdr_video : hdr_video != 0);
      action.vs.full_chroma = props->full_chroma_supported_ &&
          (full_chroma < 0 ? props->video_settings_.full_chroma : full_chroma != 0);
      if (full_chroma > 0) action.vs.hdr_video = false;
      if (hdr_video > 0) action.vs.full_chroma = false;
      if (!ValidVideoSettings(action.vs)) return;
      action.vs.request_id = props->video_settings_.request_id + 1;
      const auto message = action.to_json();
      if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                props->control_data_label_.c_str()) != 0)
        return;
      props->video_settings_ = action.vs;
      props->video_settings_pending_ = true;
      props->video_settings_failed_ = false;
      props->video_settings_request_tick_ = SDL_GetTicks();
    }
  };
  stream->on_change_video_settings([change_video_settings](int quality, int fps, int preference) {
    change_video_settings(quality, fps, preference);
  });
  stream->on_change_video_chroma([&view, change_video_settings](bool enabled) {
    VideoSettings settings;
    {
      std::lock_guard lock(view.session->video_settings_mutex_);
      if (!view.session->full_chroma_supported_) return;
      settings = view.session->video_settings_;
    }
    const auto fps = std::find(kVideoFrameRates.begin(), kVideoFrameRates.end(), settings.frame_rate)
                     - kVideoFrameRates.begin();
    change_video_settings(settings.quality, int(fps), settings.preference, enabled ? 1 : 0);
  });
  stream->on_change_video_hdr([&view, change_video_settings](bool enabled) {
    VideoSettings settings{};
    {
      std::lock_guard lock(view.session->video_settings_mutex_);
      if (!view.session->hdr_video_supported_) return;
      settings = view.session->video_settings_;
    }
    const auto fps = std::find(kVideoFrameRates.begin(), kVideoFrameRates.end(), settings.frame_rate)
                     - kVideoFrameRates.begin();
    change_video_settings(settings.quality, int(fps), settings.preference, enabled ? 0 : -1, enabled ? 1 : 0);
  });
  stream->on_change_video_bitrate([this, &view](slint::SharedString input) {
    const std::string text(input);
    int mbps = 0;
    if (text.empty() || text.size() > 3 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }) ||
        (mbps = std::stoi(text)) > 100) {
      view.window->set_video_bitrate_feedback(UiText(localization::Literal(
          "请输入 0–100 的整数", localization_language_index_)));
      return;
    }
    const auto& props = view.session;
    if (mbps < 0 || mbps > 100 || props->closing_ ||
        !props->connection_established_ || !props->preview_subscription_supported_ ||
        !props->preview_bandwidth_supported_) return;
    int mode;
    {
      std::lock_guard lock(props->video_settings_mutex_);
      if (props->video_settings_pending_) return;
      mode = props->video_settings_.preference;
    }
    if (config_center_->RememberVideoBitrate(props->device_preference_key_, mode, mbps) != 0) {
      view.window->set_video_bitrate_feedback(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    view.window->set_video_bitrate_feedback("");
    props->preview_needs_sync_ = true;
  });
  stream->on_change_video_mode([&view, change_video_settings](int mode) {
    if (mode < 0 || mode > 2) return;
    VideoSettings settings;
    {
      std::lock_guard lock(view.session->video_settings_mutex_);
      settings = view.session->video_settings_;
    }
    const auto index = std::find(kVideoFrameRates.begin(), kVideoFrameRates.end(),
                                 settings.frame_rate) - kVideoFrameRates.begin();
    change_video_settings(settings.quality, static_cast<int>(index), mode);
  });
  stream->on_change_remote_resolution([this, &view](int index) {
    const auto& props = view.session;
    if (!props->peer_ || props->closing_ || index < 0 ||
        props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
        view.resolution_choices.display_id != view.Display() ||
        index >= int(view.resolution_choices.modes.size())) return;
    RemoteAction action;
    action.type = ControlType::display_resolution;
    {
      std::lock_guard lock(props->display_resolution_mutex_);
      auto& state = props->display_resolution_;
      const DisplayResolutionChange selection{view.Display(),
          view.resolution_choices.display_key, view.resolution_choices.modes[index]};
      // Explicitly choosing the current mode also establishes a preference.
      const auto current = std::find_if(state.displays.begin(), state.displays.end(),
          [&](const auto& display) {
            return SupportsDisplayResolution(display, selection) &&
                   display.current == selection.resolution;
          });
      if (!state.pending && current != state.displays.end()) {
        if (!remote_resolutions_.Remember(props->device_preference_key_,
                current->CurrentPreference()))
          LOG_WARN("Could not save remote display resolution");
        return;
      }
      if (!state.Begin(selection, SDL_GetTicks())) return;
      action.resolution_change = state.requested;
    }
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                    props->control_data_label_.c_str()) != 0) {
      std::lock_guard lock(props->display_resolution_mutex_);
      if (props->display_resolution_.requested.request_id == action.resolution_change.request_id) {
        props->display_resolution_.pending = false;
        props->display_resolution_.failed = true;
      }
    }
  });
  stream->on_toggle_audio([this, &view] {
    const auto& props = view.session;
    if (!props->connection_established_) {
      return;
    }
    if (props->audio_capture_button_pressed_)
      MuteRemoteAudio(props);
    else
      UnmuteRemoteAudio(props);
    SyncAudioPlayback();
  });
  stream->on_change_audio_volume([this, &view](int percent) {
    const auto& props = view.session;
    if (!props->connection_established_ || props->closing_) return;
    percent = std::clamp(percent, 0, 100);
    if (percent > 0 && props->audio_volume_percent_ != percent) {
      std::lock_guard lock(audio_delivery_mutex_);
      props->audio_volume_percent_ = percent;
      devices_.SetAudioVolume(props->remote_id_, percent);
    }
    // Only crossing zero changes the remote subscription.
    if ((percent > 0) == props->audio_capture_button_pressed_) return;
    if (percent == 0)
      MuteRemoteAudio(props);
    else
      UnmuteRemoteAudio(props);
    SyncAudioPlayback();
  });
  stream->on_toggle_microphone([this, &view] { ToggleMicrophone(view.session); });
  stream->on_select_file([this, &view] {
    OpenFileManager(view.session->remote_id_);
  });
  stream->on_can_drop_file(
      [](const slint::DataTransfer& data) { return data.has_plain_text(); });
  stream->on_file_dropped([this, &view](const slint::DataTransfer& data) {
    const auto text = data.plain_text();
    const auto& props = view.session;
    if (!text) {
      return;
    }
    const std::string path = DecodeDroppedPath(std::string(*text));
    if (!path.empty()) {
      transfers_.ProcessSelectedFile(path, props, props->file_label_,
                                     props->remote_id_);
    }
  });
  stream->on_toggle_stats([&view] {
    view.session->net_traffic_stats_button_pressed_ =
        !view.session->net_traffic_stats_button_pressed_;
  });
  stream->on_toggle_fullscreen([this, &view] {
    auto& stream = view.window;
    view.ObserveWindowState();
    const bool enter_fullscreen = !stream->get_fullscreen_enabled();
    stream->set_fullscreen_enabled(enter_fullscreen);
    auto& window = stream->window();
    window.request_redraw();
    window.set_fullscreen(enter_fullscreen);
#if defined(__APPLE__)
    NotifyVideoFrameReady(*view.video);
#endif
  });
  stream->on_disconnect([this, &view] {
    if (FindRemoteSession(view.session->remote_id_) == view.session)
      DisconnectSession(view.session->remote_id_);
  });
  stream->on_pointer_input([this, &view](slint::PointerEventButton button,
                                        slint::PointerEventKind kind, float x,
                                        float y) {
    if (kind == slint::PointerEventKind::Cancel) {
      // Pointer capture can end while the same window still owns the keyboard.
      if (ui_->gallery_control_id.empty() &&
          controlled_remote_id_ == view.session->remote_id_) {
        ReleasePressedMouseButtons();
        UnlockMouse();
      }
      return;
    }
    const auto mouse_button = static_cast<int>(button);
    const bool accepted = AcceptStreamInput(view);
    if (accepted) {
      SendPointerInput(mouse_button, static_cast<int>(kind), x, y,
                       view.window->get_pointer_shift());
    }
    // A down over a letterbox or an inactive window never starts a remote drag.
    if (kind == slint::PointerEventKind::Down &&
        (!accepted || !ui_->pressed_mouse_buttons.count(mouse_button))) {
      view.window->invoke_set_remote_button(button, false);
    }
  });
  stream->on_scroll_input([this, &view](float dx, float dy, float x, float y) {
    if (!AcceptStreamInput(view)) return;
    SendScrollInput(dx, dy, x, y, view.window->get_pointer_shift());
  });
  stream->on_key_input([this, &view](slint::SharedString text, bool pressed,
                              bool control, bool alt, bool shift, bool meta) {
    if (!AcceptStreamInput(view)) return;
    SendKeyInput(std::string(text), pressed, control, alt, shift, meta);
  });
  stream->on_keyboard_focus_changed([this, &view](bool focused) {
    SetStreamKeyboardFocus(view, focused);
  });
}

void GuiApplication::UpdateTickInterval() {
  const auto visible = [](const auto& window) {
    return window->window().is_visible() && !window->window().is_minimized();
  };
  const bool active = exit_ || visible(ui_->main) || visible(ui_->wall) ||
      !ui_->streams.empty() || !ui_->file_browsers.empty() ||
      !ui_->batch_operations.empty() || show_connection_status_window_ ||
      !session_cleanup_tasks_.empty() || !controller_cleanup_tasks_.empty() ||
      connection_peer_cleanup_.valid() || HasActiveSession();
  // Tray actions, instance activation and incoming LAN requests are polled here.
  const auto interval = active ? 16ms : 100ms;
  if (ui_->timer.interval() != interval)
    ui_->timer.start(slint::TimerMode::Repeated, interval, [this] { Tick(); });
}

void GuiApplication::Tick() {
#if _WIN32
  if (ui_) {
    ui_->session_end.Start();
    ui_->window_shortcut.RetryInstallation();
    if (ui_->session_end.Ending()) exit_ = true;
  }
#endif
  if (exit_) {
    UpdateTickInterval();
    BeginShutdown();
    if (ShutdownDrained()) slint::quit_event_loop();
    return;
  }
  std::string otp_id, otp_nonce;
  {
    std::shared_lock sessions(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) {
      if (props->closing_) continue;
      std::lock_guard otp(props->otp_mutex_);
      if (props->otp_nonce_.empty()) continue;
      otp_id = id; otp_nonce = props->otp_nonce_; break;
    }
  }
  for (const auto& window : {ui_->main, ui_->wall}) {
    if (std::string(window->get_otp_nonce().data()) != otp_nonce ||
        std::string(window->get_otp_target().data()) != otp_id) {
      window->set_otp_target(UiText(otp_id));
      window->set_otp_nonce(UiText(otp_nonce));
    }
  }
  std::optional<nlohmann::json> account;
  {
    std::lock_guard lock(account_mutex_);
    account.swap(pending_account_result_);
  }
  if (account) {
    const auto error = account->value("error", account->value("error_code", ""));
    for (bool gallery : {false, true}) ui_->Window(gallery)->set_account_status(UiText(error));
    if (account->contains("devices") && account->at("devices").is_array()) {
      password_join_server_ = account->value("password_join_version", 0) == 1;
      const bool account_only = account->value("account_only", false);
      account_only_endpoint_ = account_only ? AccountKey(params_.signal_server_ip, params_.signal_server_port) : "";
      const auto name = account->value("account", "");
      const auto self = account->value("self", "");
      std::vector<ui::AccountDevice> rows;
      std::map<std::string, AccountMember> members;
      for (const auto& device : account->at("devices")) {
        const auto id = device.value("id", "");
        if (id.empty() || name.empty()) continue;
        auto [it, added] = members.emplace(id, AccountMember{
            device.value("name", ""), device.value("online", false)});
        if (!added) continue;
        ui::AccountDevice row{};
        row.id = UiText(id);
        row.name = UiText(it->second.name);
        row.online = it->second.online;
        row.local = id == self;
        rows.push_back(std::move(row));
      }
      const bool changed = members != owned_account_devices_ ||
                           ui_->main->get_account_name() != UiText(name);
      auto ids = nlohmann::json::array();
      for (const auto& [id, _] : members) ids.push_back(id);
      const auto binding = nlohmann::json::array({params_.signal_server_ip, params_.signal_server_port,
                                                  self, account_only, password_join_server_, std::move(ids)}).dump();
      if (ui_->saved_account_binding != binding) {
        try {
          SaveAccountEndpoint(params_.signal_server_ip, params_.signal_server_port,
                              self, account->at("devices"), account_only, password_join_server_);
          ui_->saved_account_binding = binding;
        } catch (const std::exception& e) {
          ui_->saved_account_binding.clear();
          LOG_WARN("Cannot save local account list: {}", e.what());
        }
      }
      owned_account_devices_ = std::move(members);
      if (changed) {
        auto model = std::make_shared<slint::VectorModel<ui::AccountDevice>>(std::move(rows));
        for (auto window : {ui_->main, ui_->wall}) {
          window->set_account_devices(model);
          window->set_account_name(UiText(name));
        }
        ui_->gallery_synced = {};
      }
      for (bool gallery : {false, true}) {
        auto window = ui_->Window(gallery);
        if (name.empty() && account->value("operation", "") == "bootstrap" &&
            !window->get_settings_open() && !window->get_account_open()) {
          window->set_account_open(true);
        }
      }
    }
  }
  const auto now_account = std::chrono::steady_clock::now();
  if (!ui_->main->get_account_name().empty() &&
      (ui_->main->get_my_devices() || ui_->main->get_account_open() || ui_->wall->window().is_visible()) &&
      now_account - ui_->account_refreshed >= 15s && peer_) {
    RequestAccountList();
  }
  TickTcpForward();
  PollDiagnosticExport();
#ifdef _WIN32
  PollReceiveFolderDialog();
  TickLocalHost();
#endif
  TickLan();
  TickControllerTrust();
  TickMicrophone();
  auto& lan_dialog = ui_->Window(ui_->wall->get_lan_open());
  if (LanAvailable()) {
    const auto address = lan_->identity().settings().value("address", "");
    ui_->main->set_lan_listen_all(lan_->identity().listen_all());
    ui_->main->set_lan_password_pending(lan_->password_pending());
    ui_->main->set_lan_listening(lan_->listening());
    if (lan_connecting_ && lan_connecting_->authorized) {
      lan_dialog->set_lan_open(false);
      lan_connecting_.reset();
    } else if (lan_connecting_ && lan_connecting_->closing) {
      const auto& observed = lan_connecting_->observed_host_key;
      if (!observed.empty()) {
        lan_dialog->set_lan_key_change(
            UiText(lan_expected_key_ + "\n↓\n" + observed));
        lan_dialog->set_lan_access_password("");
        lan_expected_key_ = observed;
        lan_saved_password_ = false;
        lan_error_ = "HostKeyChanged";
      }
      lan_connecting_.reset();
    }
    lan_dialog->set_lan_connecting(lan_connecting_ != nullptr);
    int retry_after = 0;
    if (lan_dialog->get_lan_open()) {
      try {
        retry_after = lan_->RetryAfter(
            std::string(lan_dialog->get_lan_remote_address()),
            lan::ParsePort(std::string(lan_dialog->get_lan_remote_port())));
      } catch (const std::exception&) {
        // An incomplete address has no cooldown; input validation handles it.
      }
    }
    lan_dialog->set_lan_retry_after(retry_after);
    if (auto password = lan_->TakeNewPassword(); !password.empty())
      ui_->main->set_lan_new_password(UiText(password));
    const auto& available_interfaces = lan_->interfaces();
    const auto previous = ui_->main->get_lan_interfaces();
    bool changed = !previous || previous->row_count() != available_interfaces.size();
    for (size_t i = 0; !changed && i < available_interfaces.size(); ++i)
      changed = std::string_view(previous->row_data(i).value()) !=
                available_interfaces[i].address;
    if (changed) {
      std::vector<slint::SharedString> addresses;
      addresses.reserve(available_interfaces.size());
      std::vector<slint::SharedString> labels;
      labels.reserve(available_interfaces.size());
      for (const auto& network_interface : available_interfaces) {
        const auto& ip = network_interface.address;
        addresses.push_back(UiText(ip));
        labels.push_back(
            UiText(ip.find(':') == std::string::npos ? ip : "[" + ip + "]"));
      }
      ui_->main->set_lan_interface_labels(
          std::make_shared<slint::VectorModel<slint::SharedString>>(
              std::move(labels)));
      ui_->main->set_lan_interfaces(
          std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(addresses)));
    }
    // Keep the current displayed address while it remains available, including
    // when a previously missing preferred address returns during a port edit.
    const auto previous_address = std::string(ui_->main->get_lan_listener_ip());
    auto display_address = previous_address.empty() ? address : previous_address;
    int interface_index = -1;
    for (size_t i = 0; i < available_interfaces.size(); ++i)
      if (available_interfaces[i].address == display_address) {
        interface_index = static_cast<int>(i);
        break;
      }
    if (interface_index < 0) {
      interface_index = available_interfaces.empty() ? -1 : 0;
      display_address = interface_index == 0
          ? available_interfaces.front().address : "";
    }
    const auto port =
        UiText(std::to_string(lan_->PortFor(display_address)));
    if (previous_address != display_address) {
      // A disappearing address must not transfer its unfinished port edit to
      // another interface. Explicit selection commits the old edit first.
      if (!previous_address.empty() && ui_->main->get_lan_port_dirty()) {
        ui_->main->set_lan_access_warning_endpoint(UiText(previous_address));
        ui_->main->set_lan_access_warning("Selected LAN interface is unavailable");
      }
      ui_->main->set_lan_port_dirty(false);
      ui_->main->set_lan_endpoint_error("");
      ui_->main->set_lan_local_port(port);
    }
    ui_->main->set_lan_listener_ip(UiText(display_address));
    ui_->main->set_lan_listener_ipv6(display_address.find(':') !=
                                     std::string::npos);
    ui_->main->set_lan_listener_port(port);
    ui_->main->set_lan_interface_index(interface_index);
    ui_->main->set_lan_interface_draft_index(interface_index);
    if (!ui_->main->get_lan_port_editing() && !ui_->main->get_lan_port_dirty())
      ui_->main->set_lan_local_port(port);
    ui_->main->set_lan_listener_error(UiText(
        display_address.empty() && !lan_->identity().listen_all()
                                ? "Selected LAN interface is unavailable"
                                : lan_->ListenerError(display_address)));
    // Show failures one address at a time, without interrupting edits or another
    // dialog. A working listener must not clear another address's error.
    if (ui_->main->get_lan_mode() && ui_->main->get_can_show_release_welcome() &&
        !ui_->main->get_lan_port_editing() && !ui_->main->get_lan_port_dirty()) {
      if (auto issue = lan_->TakeListenerWarning()) {
        ui_->main->set_lan_access_warning_endpoint(
            UiText(lan::FormatEndpoint(issue->address, issue->port)));
        ui_->main->set_lan_access_warning(UiText(issue->error));
      }
    }
  }
  const auto lan_message = lan_error_.rfind("ConnectionFailed", 0) == 0
                               ? std::string("ConnectionFailed")
                               : lan_error_;
  lan_dialog->set_lan_message(UiText(lan_message));
  PollUpdateCheck();
  if (exit_) return;
  HandleSessionCleanup();
  HandlePasswordChangeResult();
  HandleCredentialRecovery();
  if (!peer_ && (managed_host_frontend_ || IdConnectionsAllowed())) {
    signal_connection_indicator_.Reset();
    CreateConnectionPeer();
  }
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().Poll(
      signal_connected_.load(),
      [this](const std::string& password) { RequestPasswordChange(password); },
      [this] {
        const auto password = GenerateRandomPassword(password_saved_);
        if (password) RequestPasswordChange(*password);
        else HeadlessConsole::Instance().NotifyKey("console_random_failed");
      },
      [this] { exit_ = true; });
#endif

  auto clipboard_update = ClipboardController::LocalUpdate::Poll;
  SDL_Event event;
#if defined(__APPLE__)
  // Slint's winit backend owns the macOS AppKit event loop. SDL_PollEvent()
  // implicitly pumps Cocoa events, so calling it from this Slint timer would
  // re-enter winit's event handler and abort the process. Only drain events
  // that are already in SDL's queue; clipboard changes are polled below and
  // tray/window actions use direct Slint callbacks on macOS.
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST,
                        SDL_EVENT_LAST) > 0) {
#else
  while (SDL_PollEvent(&event)) {
#endif
    if (event.type == SDL_EVENT_QUIT) {
      exit_ = true;
#ifndef __OHOS__
    } else if (event.type == SDL_EVENT_AUDIO_DEVICE_REMOVED) {
      HandleMicrophoneDeviceRemoved(event.adevice.which);
#endif
    } else if (event.type == SDL_EVENT_CLIPBOARD_UPDATE) {
#ifdef __OHOS__
      // Harmony's pasteboard reports content changes without an SDL owner.
      clipboard_update = ClipboardController::LocalUpdate::ExternalChange;
#else
      if (!event.clipboard.owner)
        clipboard_update = ClipboardController::LocalUpdate::ExternalChange;
      else if (clipboard_update == ClipboardController::LocalUpdate::Poll)
        clipboard_update = ClipboardController::LocalUpdate::Check;
#endif
    }
  }
  clipboard_.HandleLocalUpdate(clipboard_update);
  clipboard_.ApplyPendingRemoteText();
  ProcessAutomationRequests();
#ifndef __OHOS__
  std::string activation_token;
  bool activation_requested =
      ui_->activation_receiver && ui_->activation_receiver->TakeRequest(&activation_token);
#ifdef __APPLE__
  if (ui_->tray) {
    const auto reopen = ui_->tray->TakeReopenRequest();
    if (reopen == MacTray::ReopenRequest::MainWindow) activation_requested = true;
    if (reopen == MacTray::ReopenRequest::Dock && !activation_requested)
      ShowWindowForDockReopen();
  }
#endif
  if (activation_requested) ShowMainWindow(activation_token);
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  if (ui_->main_activation_attempts > 0) {
    --ui_->main_activation_attempts;
    const auto& window = ui_->main->window();
    if (window.wayland_surface()) {
      if (platform::ActivateWaylandWindow(window.wayland_display(),
              window.wayland_surface(), ui_->main_activation_token))
        ui_->main_activation_attempts = 0;
    } else {
      if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
      if (X11ActivateWindow(ui_->x11_focus_display, "CrossDesk"))
        ui_->main_activation_attempts = 0;
    }
    if (ui_->main_activation_attempts == 0) ui_->main_activation_token.clear();
  }
  if (ui_->tray) {
    ui_->tray->ProcessEvents();
  }
#elif defined(_WIN32)
  if (ui_->tray) {
    ui_->tray->ProcessEvents();
  }
#endif
  if (ui_->login_launch_tray.pending()) {
    bool tray_ready_now = false;
#if _WIN32
    tray_ready_now = ui_->tray && ui_->tray->IsReady();
#endif
    const auto poll_time = std::chrono::steady_clock::now();
    if (ui_->login_launch_tray.Poll(poll_time, tray_ready_now) ==
        LoginLaunchTrayPolicy::Action::kRetryMinimizeToTray) {
      if (ui_->login_launch_tray.CompleteRetry(MinimizeMainWindowToTray(),
                                               poll_time) ==
          LoginLaunchTrayPolicy::Action::kShowMainWindow) {
        LOG_WARN(
            "System tray did not become ready during login startup; showing "
            "main window");
        PresentInitialMainWindow();
      }
    }
  }
  const auto now = std::chrono::steady_clock::now();

  if (now - last_rejoin_check_time_ >= 1s) {
    last_rejoin_check_time_ = now;
    HandlePendingRejoins();
  }

  const bool was_reloading_recent_connections = reload_recent_connections_;
  HandleRecentConnections();
  if (was_reloading_recent_connections && !reload_recent_connections_) {
    ui_->recent_model_signature.clear();
    ui_->recent_preview_images.clear();
  }
  HandleConnectionStatusChange();
  HandlePendingPresenceProbe();
  HandlePresenceProbeTimeout();
  HandlePrivacy();
  if (privacy_settings_changed_) {
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_privacy_local_unlock_allowed(config_center_->IsPrivacyLocalUnlockAllowed());
    privacy_settings_changed_ = false;
  }
  HandleScreenLock();
  HandleWindowsServiceIntegration();
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  SyncXWaylandWindowActivation();
#else
  SyncStreamKeyboardFocus();
#endif
  if (devices_.TakeFullscreenToggle() && focus_on_stream_window_ && ui_->gallery_control_id.empty()) {
    if (auto* view = FindStreamView(controlled_remote_id_))
      view->window->invoke_toggle_fullscreen();
  }
  devices_.UpdateInteractions(WindowFullscreenKeyDown());
  if (devices_.TakeLocalMuteFailure())
    ui_->main->set_offline_warning(UiText(localization::mute_local_audio_failed[localization_language_index_]));
  if (!ui_->gallery_control_id.empty()) keyboard_.SendHeartbeat(false);
  ShareLocalCursorState();

  CloseDisconnectedSessions();
  UpdateLocalization();
  SyncMainWindow();
  SyncGallery();
  SyncConnectionDialog();
  SyncPlatformDialogs();
  // A background or obstructed launch must not consume the first presentation.
  if (ui_->main->get_release_welcome_pending() &&
      ui_->main->window().is_visible() &&
      !ui_->main->window().is_minimized() &&
      ui_->main->get_can_show_release_welcome() &&
      !ui_->file_dialog_open && !HasActiveSession()) {
    ui_->main->set_release_welcome_open(true);
    ui_->main->set_release_welcome_pending(false);
    if (config_center_->SetLastPresentedRelease(CROSSDESK_VERSION) != 0) {
      LOG_WARN("Could not persist the displayed release version");
    }
  }
  SyncStreamWindows();
  SyncSessionVideoStats();
  UpdateVideoFrameScheduler();
  SyncIncomingControllers();
  SyncTrustedDevices();
  for (auto it = ui_->file_browsers.begin(); it != ui_->file_browsers.end();) {
    if (!it->second->Tick()) it = ui_->file_browsers.erase(it);
    else {
      if (it->second->Visible())
        it->second->SetPeerName(SessionDisplayName(it->first));
      ++it;
    }
  }
  SyncClipboardFileNotification();
  SyncFileTransferNotifications();
#if defined(__APPLE__)
  // Native hide/show may complete after its callback. Re-evaluate after all
  // session windows have been synchronized, including the last session close.
  if (ui_->tray) ui_->tray->SyncDockVisibility();
#endif
  UpdateTickInterval();
}

#if CROSSDESK_HAS_UPDATER
bool GuiApplication::PollUpdateInstall() {
  if (!updater_->busy()) return false;
  // Include pending joins and reconnects, not just live streaming windows.
  bool busy = (lan_ && !lan_->Quiescent()) || !pending_reconnects_.empty() ||
      !session_cleanup_tasks_.empty() || !controller_cleanup_tasks_.empty() ||
      !ui_->batch_operations.empty();
  {
    std::lock_guard lock(pending_presence_probe_mutex_);
    busy |= pending_presence_probe_;
  }
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_) {
      if (!session || session->closing_ || !session->peer_) continue;
      const auto status = session->connection_status_.load();
      if (session->was_connected_ || session->media_reconnect_pending_ || session->rejoin_ ||
          status == MiniRtcConnectionGathering || status == MiniRtcConnectionConnecting ||
          status == MiniRtcConnectionConnected) {
        busy = true;
        break;
      }
    }
  }
#ifdef _WIN32
  // Only the GUI listens for LAN sessions. After lock-on-disconnect a new
  // GUI may wait for unlock, so keep the current listener available instead.
  if (!busy && config_center_->IsIpDirectOnly() && !IsCurrentSessionUserDesktopActive())
    busy = true;
#endif
  if (busy) return updater_->Poll(true);
  // LAN and outbound joins run on this thread. Serialize the final commit
  // with RTC callback admission, including controllers still negotiating.
  std::unique_lock lock(connection_status_mutex_);
  update_committed_ = updater_->Poll(!connection_status_.empty());
  return update_committed_;
}
#endif

void GuiApplication::PollUpdateCheck() {
  const bool checked = update_checker_->Poll();
#if CROSSDESK_HAS_UPDATER
  if (updater_) {
    // The event loop is running and initialization has completed.
    static bool startup_confirmed = false;
    bool host_ready = true;
#ifdef _WIN32
    // An attached pipe alone (or an offline heartbeat) does not prove the
    // host can accept ID connections. IP-only mode has no signaling login.
    if (config_center_->IsIpDirectOnly()) {
      host_ready = LanAvailable() && lan_->listening();
    } else if (!managed_host_frontend_) {
      host_ready = signal_connected_.load();
    } else if (local_host_ && local_host_->Connected()) {
      host_ready = signal_connected_.load() && local_host_status_.values.value("online", false);
    } else {
      host_ready = service_host_online_.value_or(false);
    }
#endif
    if (!startup_confirmed && host_ready) {
      updater_->ConfirmStartup();
      startup_confirmed = true;
    }
    if (PollUpdateInstall()) {
      exit_ = true;
      return;
    }
    const auto& latest = update_checker_->latest();
    const bool can_install = latest && updater_->Available(latest->update_envelope, latest->version);
    if (checked && (!can_install || latest->update_envelope != update_confirmation_envelope_)) {
      update_confirmation_envelope_.clear();
      for (const auto& window : {ui_->main, ui_->wall}) window->set_update_confirm_open(false);
    }
    const bool failed = updater_->state() == updater::Controller::State::Failed;
    const int language = localization::detail::ClampLanguageIndex(localization_language_index_);
    std::string status;
    if (updater_->busy()) {
      status = updater_->waiting() ? localization::update_waiting_for_idle[language]
                                  : localization::update_preparing[language];
      if (updater_->state() == updater::Controller::State::Downloading)
        status += " " + std::to_string(updater_->progress()) + "%";
    } else if (failed) {
      status = (can_install ? localization::update_install_failed[language]
                            : localization::update_install_failed_manual[language]) +
               "\n" + updater_->error();
    }
    for (const auto& main : {ui_->main, ui_->wall}) {
      main->set_update_install_available(can_install);
      main->set_update_install_busy(updater_->busy());
      main->set_update_install_failed(failed);
      main->set_update_install_status(UiText(status));
    }
  }
#endif
  // The first tick runs after show()/event-loop startup. Poll never waits for
  // networking and all application/model changes remain on this UI thread.
  if (!checked || update_checker_->status() == UpdateChecker::Status::Failed) {
    return;
  }
  const auto& info = *update_checker_->latest();
  latest_version_ = "v" + info.version;
  release_name_ = info.release_name;
  release_notes_ = info.release_notes;
  release_date_ = info.release_date;
  update_available_ = update_checker_->update_available();
  std::vector<ui::ReleaseNoteBlock> blocks;
  for (const auto& parsed : release_notes_text::Parse(release_notes_)) {
    ui::ReleaseNoteBlock block;
    block.content = parsed.content;
    block.section_gap = parsed.section_gap;
    blocks.push_back(std::move(block));
  }
  ui_->release_note_blocks_model->set_vector(std::move(blocks));
}

void GuiApplication::ShareLocalCursorState() {
  constexpr auto kLegacyEchoSuppressionInterval = 300ms;
  constexpr auto kCursorStateHeartbeatInterval = 500ms;
  constexpr auto kCursorPositionShareInterval = 16ms;
  constexpr float kCursorPositionEpsilon = 0.00005f;

  std::vector<std::string> connected_controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    connected_controllers.reserve(connection_status_.size());
    for (const auto& [remote_id, status] : connection_status_) {
      if (managed_host_frontend_ && remote_id.rfind("lan/", 0) != 0) continue;
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        connected_controllers.push_back(remote_id);
      }
    }
  }
  if (!is_server_mode_ || connected_controllers.empty()) {
    cursor_delivery_states_.clear();
    return;
  }

  const auto sample_start = std::chrono::steady_clock::now();
  CursorState sampled{};
  const bool sample_ok = cursor_state_provider_.Sample(
      devices_.display_info_list(), selected_display_, &sampled);
  if (!sample_ok) {
    sampled.render_mode = CursorRenderMode::unknown;
    if (sampled.hidden_reason == CursorHiddenReason::unspecified) {
      sampled.hidden_reason = CursorHiddenReason::sampling_failed;
    }
  } else if (sampled.render_mode == CursorRenderMode::legacy) {
    // Providers without platform-specific presentation metadata only need to
    // sample visible/shape; normalize that common case once for every peer.
    sampled.render_mode = sampled.visible ? CursorRenderMode::separate
                                          : CursorRenderMode::hidden;
    sampled.hidden_reason = sampled.visible ? CursorHiddenReason::unspecified
                                            : CursorHiddenReason::system_hidden;
  }

  const auto now = std::chrono::steady_clock::now();

  decltype(last_remote_pointer_input_time_) last_input_times;
  {
    std::lock_guard lock(remote_pointer_input_mutex_);
    for (const auto& remote_id : connected_controllers) {
      const auto input_it = last_remote_pointer_input_time_.find(remote_id);
      if (input_it != last_remote_pointer_input_time_.end()) {
        last_input_times.emplace(remote_id, input_it->second);
      }
    }
  }

  std::unordered_set<std::string> connected_ids(connected_controllers.begin(),
                                                connected_controllers.end());
  std::erase_if(cursor_delivery_states_, [&](const auto& entry) {
    return connected_ids.find(entry.first) == connected_ids.end();
  });

  struct CursorRecipient {
    std::string remote_id;
    bool include_position = true;
    bool include_bitmap = false;
  };
  std::vector<CursorRecipient> recipients;
  for (const auto& remote_id : connected_controllers) {
    auto& delivery = cursor_delivery_states_[remote_id];
    const auto input_it = last_input_times.find(remote_id);
    const bool has_input = input_it != last_input_times.end();
    const bool suppress_position = has_input && !input_it->second.feedback &&
        now - input_it->second.applied < kLegacyEchoSuppressionInterval;
    // Re-send the real position even if the host immediately recentered or
    // clipped the mouse to its previous position. Do not acknowledge input
    // that arrived during capture until the following sample.
    const bool needs_feedback = has_input && input_it->second.feedback &&
        input_it->second.applied > delivery.last_feedback_sample;
    delivery.feedback_pending = delivery.feedback_pending || suppress_position;

    const CursorState& previous = delivery.last_sent;
    const bool shape_changed =
        !delivery.has_sent || sampled.render_mode != previous.render_mode ||
        sampled.hidden_reason != previous.hidden_reason ||
        (sample_ok &&
         (sampled.bitmap_id != previous.bitmap_id || sampled.visible != previous.visible ||
          sampled.shape != previous.shape ||
          std::abs(sampled.visual_offset_x - previous.visual_offset_x) >
              kCursorPositionEpsilon ||
          std::abs(sampled.visual_offset_y - previous.visual_offset_y) >
              kCursorPositionEpsilon));
    // Preserve sub-point cursor motion. At 10x client zoom, the old roughly
    // one-logical-pixel threshold became several visible phone points.
    const bool position_changed =
        sample_ok &&
        (!delivery.has_sent || sampled.position_valid != previous.position_valid ||
         sampled.display_id != previous.display_id ||
         (sampled.position_valid && previous.position_valid &&
          (std::abs(sampled.x - previous.x) > kCursorPositionEpsilon ||
           std::abs(sampled.y - previous.y) > kCursorPositionEpsilon)));
    const bool position_update_due =
        (position_changed || needs_feedback) &&
        (delivery.last_sent_time.time_since_epoch().count() == 0 ||
         now - delivery.last_sent_time >= kCursorPositionShareInterval);
    // Continuous motion must not starve bitmap recovery after a lost update.
    const bool heartbeat_due = !delivery.has_sent ||
        now - delivery.last_heartbeat >= kCursorStateHeartbeatInterval;
    // Position feedback waits for a good sample and the echo-suppression
    // interval. Appearance changes and heartbeats are independent of both.
    const bool include_position = sample_ok && !suppress_position;
    if (shape_changed || heartbeat_due ||
        (include_position && (delivery.feedback_pending || position_update_due))) {
      recipients.push_back({remote_id, include_position, sampled.bitmap_id &&
          (heartbeat_due || sampled.bitmap_id != previous.bitmap_id || !delivery.has_sent)});
    }
  }
  if (recipients.empty()) return;

  sampled.seq = ++cursor_state_sequence_;
  for (const auto& recipient : recipients) {
    auto& delivery = cursor_delivery_states_[recipient.remote_id];
    CursorState outgoing = sampled;
    if (!sample_ok) {
      // Explicitly report unknown to new receivers, but retain the last
      // presentation for peers that only understand visible/shape.
      outgoing = delivery.has_sent ? delivery.last_sent : CursorState{};
      if (!delivery.has_sent) {
        outgoing.visible = true;
        outgoing.shape = RemoteCursorShape::default_cursor;
      }
      outgoing.seq = sampled.seq;
      outgoing.render_mode = sampled.render_mode;
      outgoing.hidden_reason = sampled.hidden_reason;
    }
    outgoing.position_update = recipient.include_position;
    if (!recipient.include_position) {
      // Keep legacy receivers at their last acknowledged position as well.
      // New receivers honor position_update=false and leave their optimistic
      // local position untouched.
      outgoing.position_valid =
          delivery.has_sent && delivery.last_sent.position_valid;
      outgoing.x = delivery.has_sent ? delivery.last_sent.x : 0.5f;
      outgoing.y = delivery.has_sent ? delivery.last_sent.y : 0.5f;
      outgoing.display_id = delivery.has_sent
                                ? delivery.last_sent.display_id
                                : -1;
    }

    RemoteAction action{};
    action.type = ControlType::cursor_state;
    action.cs = outgoing;
    if(recipient.include_bitmap) action.cursor_bitmap=cursor_state_provider_.Image();
    const std::string message = action.to_json();
    const int result = SendControllerData(recipient.remote_id, message.c_str(),
                                          message.size(), mouse_label_.c_str());
    if (result != 0) {
      LOG_WARN("Send cursor state failed, ret={}", result);
      continue;
    }

    if (!delivery.has_sent ||
        delivery.last_sent.render_mode != outgoing.render_mode ||
        delivery.last_sent.hidden_reason != outgoing.hidden_reason) {
      LOG_INFO("Send cursor presentation: mode={}, reason={}",
               static_cast<int>(outgoing.render_mode),
               static_cast<int>(outgoing.hidden_reason));
    }
    delivery.last_sent = outgoing;
    delivery.has_sent = true;
    if (recipient.include_position) {
      delivery.feedback_pending = false;
      delivery.last_feedback_sample = sample_start;
    }
    delivery.last_sent_time = now;
    if (recipient.include_bitmap || !sampled.bitmap_id) delivery.last_heartbeat = now;
  }
}

bool GuiApplication::RequestPasswordChange(const std::string &password) {
  if (!IdConnectionsAllowed()) return false;
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (password.size() != 6 || password.find_first_not_of(
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != std::string::npos)
      return false;
    if (!SendLocalHostCommand({{"op", "password"}, {"password", password}})) {
      offline_warning_text_ = service_host_in_other_session_
          ? localization::host_other_session[localization_language_index_]
          : localization::signal_disconnected[localization_language_index_];
      show_offline_warning_window_ = true;
    }
    return true;
  }
#endif
  const auto notify = [](const std::string& message) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey(message.c_str());
#else
    (void)message;
#endif
  };
  if (password.size() != 6 ||
      password.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") !=
          std::string::npos) {
    notify("console_password_invalid");
    return false;
  }

  if (!peer_ || !signal_connected_) {
    offline_warning_text_ =
        localization::signal_disconnected[localization_language_index_];
    show_offline_warning_window_ = true;
    notify("console_password_offline");
    return true;
  }

  std::string request_id;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (password_change_pending_) {
      notify("console_password_pending");
      return true;
    }
    request_id =
        CreatePasswordChangeRequestId(++next_password_change_request_id_);
    password_change_pending_ = true;
    password_change_result_ready_ = false;
    password_change_succeeded_ = false;
    password_change_result_uncertain_ = false;
    password_change_recovery_ = false;
    password_change_requested_at_ = std::chrono::steady_clock::now();
    pending_password_change_request_id_ = request_id;
    pending_local_password_ = password;
    password_change_error_.clear();
  }

  const bool self_hosted = config_center_->IsSelfHosted();
  const std::string server_host =
      self_hosted ? config_center_->GetSignalServerHost()
                  : config_center_->GetDefaultServerHost();
  const int server_port =
      self_hosted ? config_center_->GetSignalServerPort()
                  : config_center_->GetDefaultSignalServerPort();
  const std::string pending_identity = std::string(client_id_) + "@" + password;
  if (!settings_.StagePendingPasswordChange(
          pending_identity, self_hosted, server_host, server_port, request_id)) {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    password_change_pending_ = false;
    pending_password_change_request_id_.clear();
    pending_local_password_.clear();
    password_change_error_.clear();
    offline_warning_text_ = localization::failed[localization_language_index_];
    show_offline_warning_window_ = true;
    LOG_ERROR("Could not durably stage password change");
    notify("console_password_stage_failed");
    return true;
  }

  const nlohmann::json request = {{"type", "change_password"},
                                {"request_id", request_id},
                                {"new_password", password}};
  const std::string message = request.dump();
  if (PeerSendSignalMessage(peer_, message.data(), message.size()) != 0) {
    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      password_change_pending_ = false;
      pending_password_change_request_id_.clear();
      pending_local_password_.clear();
      offline_warning_text_ =
          localization::signal_disconnected[localization_language_index_];
      show_offline_warning_window_ = true;
    }
    if (!settings_.ClearPendingPasswordChange()) {
      LOG_WARN("Could not clear unsent pending password change");
    }
    notify("console_password_send_failed");
  } else {
    notify("console_password_submitted");
  }
  return true;
}

void GuiApplication::HandlePasswordChangeResult() {
  if (managed_host_frontend_ || !IdConnectionsAllowed()) return;
  bool succeeded = false;
  bool uncertain = false;
  std::string error;

  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (password_change_pending_ && !password_change_result_ready_ &&
        std::chrono::steady_clock::now() - password_change_requested_at_ >=
            std::chrono::seconds(10)) {
      password_change_result_ready_ = true;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = true;
      password_change_error_ = "Server did not respond";
    }

    if (!password_change_result_ready_) {
      return;
    }

    succeeded = password_change_succeeded_;
    uncertain = password_change_result_uncertain_;
    error = password_change_error_;
    password_change_pending_ = false;
    password_change_result_ready_ = false;
    password_change_succeeded_ = false;
    password_change_result_uncertain_ = false;
    password_change_recovery_ = false;
    pending_password_change_request_id_.clear();
    pending_local_password_.clear();
    password_change_error_.clear();
  }

  if (!succeeded) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey(
        uncertain ? "console_password_uncertain" : "console_password_rejected");
#endif
    if (uncertain) {
      LOG_WARN("Password change outcome is unknown; re-authenticating");
    } else {
      LOG_WARN("Password change failed");
      if (!settings_.ClearPendingPasswordChange()) {
        LOG_WARN("Could not clear rejected pending password change");
      }
    }
    offline_warning_text_ = localization::failed[localization_language_index_];
    if (!error.empty()) {
      offline_warning_text_ += ": " + error;
    }
    show_offline_warning_window_ = true;
    if (uncertain && peer_) {
      CloseConnectionPeer();
    }
    return;
  }

  if (!settings_.PromotePendingPasswordChange()) {
    // The pending credential was persisted before the request was sent, so it
    // remains sufficient for recovery even when promotion cannot be written.
    LOG_WARN("Password changed on server; pending recovery record retained");
  }

  LOG_INFO("Password changed successfully");
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().NotifyKey("console_password_confirmed");
#endif
  if (peer_) {
    CloseConnectionPeer();
  }
}

void GuiApplication::HandleCredentialRecovery() {
  if (managed_host_frontend_ || !IdConnectionsAllowed()) return;
  CredentialRecoveryAction action;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    action = std::exchange(credential_recovery_action_, CredentialRecoveryAction::Idle);
    if (action == CredentialRecoveryAction::RetryActive) {
      credential_recovery_attempt_pending_ = false;
    }
  }

  if (action == CredentialRecoveryAction::ResumePending) {
    // Key authentication proves device ownership, not which password committed.
    // Replay the durable request and promote only its successful server reply.
    const bool self_hosted = config_center_->IsSelfHosted();
    std::string request_id;
    const auto identity = settings_.PendingPasswordChangeIdentity(self_hosted,
        self_hosted ? config_center_->GetSignalServerHost() : config_center_->GetDefaultServerHost(),
        self_hosted ? config_center_->GetSignalServerPort() : config_center_->GetDefaultSignalServerPort(),
        &request_id);
    const auto at = identity.find('@');
    if (!peer_ || !signal_connected_ || at == std::string::npos || request_id.empty() ||
        identity.substr(0, at) != client_id_) return;
    const auto password = identity.substr(at + 1);
    {
      std::lock_guard lock(password_change_mutex_);
      if (password_change_pending_) return;
      password_change_pending_ = true;
      password_change_result_ready_ = false;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = false;
      password_change_recovery_ = true;
      password_change_requested_at_ = std::chrono::steady_clock::now();
      pending_password_change_request_id_ = request_id;
      pending_local_password_ = password;
      password_change_error_.clear();
    }
    const auto message = nlohmann::json{{"type", "change_password"},
        {"request_id", request_id}, {"new_password", password}}.dump();
    if (PeerSendSignalMessage(peer_, message.data(), message.size()) != 0) {
      std::lock_guard lock(password_change_mutex_);
      password_change_result_ready_ = true;
      password_change_result_uncertain_ = true;
      password_change_error_ = "Password recovery connection unavailable";
    }
    return;
  }

  if (action == CredentialRecoveryAction::RetryActive) {
    LOG_INFO("Pending credential was not accepted; retrying active credential");
    if (peer_) {
      CloseConnectionPeer();
    }
    return;
  }

  if (action == CredentialRecoveryAction::PromotePending) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey("console_password_recovered");
#endif
    if (!settings_.PromotePendingPasswordChange()) {
      LOG_WARN("Recovered credential is active but promotion remains pending");
    } else {
      LOG_INFO("Recovered password change with pending credential");
    }
  } else if (action == CredentialRecoveryAction::ClearPending) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey("console_password_retained");
#endif
    if (!settings_.ClearPendingPasswordChange()) {
      LOG_WARN("Active credential recovered but pending record could not be "
               "cleared");
    } else {
      LOG_INFO("Password change was not committed; retained active credential");
    }
  } else {
    return;
  }

  std::lock_guard<std::mutex> lock(password_change_mutex_);
  credential_recovery_in_progress_ = false;
  credential_recovery_attempt_pending_ = false;
}

void GuiApplication::UpdateLocalization() {
  const int language =
      localization::detail::ClampLanguageIndex(localization_language_index_);
  if (!ui_ || ui_->localized_language == language) {
    return;
  }
  const auto& locale = localization::GetSupportedLanguages()[language].code;
#if _WIN32
  ConfigureWindowsSlintFontFallback(locale);
  const bool available = SupportsServiceAutostart();
  for (const auto& main : {ui_->main, ui_->wall}) {
    main->set_service_autostart_platform(true);
    main->set_autostart_available(available);
    main->set_service_autostart_hint(UiText(localization::Literal(available
        ? "开机后无需登录即可连接；登录后继续使用同一 ID、密码和完整功能。建议为无人值守设备开启“连接断开后锁屏”。"
        : "开机自启需要安装版 Release；便携版和 Debug 不支持无人值守服务。", language)));
  }
#endif
  about::SetInstalledReleaseNotes(ui_->main, locale);
  ui_localization::ApplyMainWindowStrings(ui_->main, language);
  ui_localization::ApplyServerStrings(ui_->main, language);
  ui_localization::ApplyStreamWindowStrings(ui_->main, language);
  ui_localization::ApplyMainWindowStrings(ui_->wall, language);
  ui_localization::ApplyStreamWindowStrings(ui_->wall, language);
  for (auto& [_, view] : ui_->streams)
    ui_localization::ApplyStreamWindowStrings(view.window, language);
  for (auto& [_, browser] : ui_->file_browsers)
    browser->UpdateActionLabels(language);
  ui_->localized_language = language;
}

void GuiApplication::SyncAnnouncements() {
  if (IdConnectionsAllowed() && signal_connected_) {
    announcements_.Configure(params_.signal_server_ip,
                             params_.signal_server_port, client_id_);
  }
  const auto request = announcements_.TakePendingRequest();
  if (!request.is_null()) {
    const auto payload = request.dump();
    if (!IdConnectionsAllowed() || !peer_ ||
        PeerSendSignalMessage(peer_, payload.data(), payload.size()) != 0)
      announcements_.Failed(request["request_id"]);
  }
  if (ui_->announcement_version == announcements_.Version()) return;
  const auto state = announcements_.Get();
  ui_->announcement_version = state.version;
  for (const auto& main : {ui_->main, ui_->wall}) {
    main->set_announcement_unread(state.unread);
    main->set_announcement_total(state.total);
    main->set_announcement_loading(state.loading);
    main->set_announcement_failed(state.failed);
    main->set_announcement_read_save_failed(state.read_save_failed);
    main->set_announcement_delete_failed(state.delete_failed);
    main->set_announcement_loaded(state.loaded);
    std::vector<ui::AnnouncementItem> rows;
    bool selected_found = false;
    for (const auto& item : state.items) {
      ui::AnnouncementItem row;
      const auto id = std::to_string(item["id"].get<int64_t>());
      const auto revision = std::to_string(item["revision"].get<int64_t>());
      row.id = UiText(id);
      row.revision = UiText(revision);
      row.title = UiText(item["title"].get<std::string>());
      row.date = LocalDateTime(item["updated_at"].get<int64_t>());
      row.read = item["read"].get<bool>();
      if (id == ui_->announcement_selected_id &&
          revision == ui_->announcement_selected_revision) {
        selected_found = true;
        main->set_announcement_selected_id(row.id);
        main->set_announcement_selected_revision(row.revision);
        main->set_announcement_selected_title(row.title);
        main->set_announcement_selected_body(
            announcement_text::Format(item["body"].get<std::string>()));
        main->set_announcement_selected_date(row.date);
        main->set_announcement_selected_read(row.read);
      }
      rows.push_back(std::move(row));
    }
    if (!selected_found) {
      ui_->announcement_selected_id.clear();
      main->set_announcement_selected_id("");
      main->set_announcement_selected_revision("");
      main->set_announcement_selected_body(slint::StyledText{});
    }
    main->set_announcements(
        std::make_shared<slint::VectorModel<ui::AnnouncementItem>>(
            std::move(rows)));
  }
}

void GuiApplication::SyncMainWindow() {
  if (!ui_) {
    return;
  }
  SyncAnnouncements();
#if _WIN32
  ConfigureWindowsWindowIcons(ui_->main->window().win32_hwnd());
#endif
#if defined(__APPLE__)
  if (ui_->main_native_titlebar_attempts > 0) {
    if (ConfigureMainWindowChrome(ui_->main->window().appkit_view())) {
      ui_->main_native_titlebar_attempts = 0;
    } else {
      --ui_->main_native_titlebar_attempts;
    }
  }
  if (ui_->gallery_native_titlebar_attempts > 0) {
    if (ConfigureMainWindowChrome(ui_->wall->window().appkit_view(), true))
      ui_->gallery_native_titlebar_attempts = 0;
    else
      --ui_->gallery_native_titlebar_attempts;
  }
#endif
  if (re_enter_remote_id_) {
    ui_->main->invoke_reset_remote_id();
    re_enter_remote_id_ = false;
  }
  ui_->main->set_local_id(UiText(FormatPeerId(client_id_)));
  ui_->main->set_local_password(password_saved_);
  ui_->main->set_password_visible(show_password_);
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    ui_->main->set_password_change_pending(password_change_pending_);
  }
  SyncIpOnlyPolicyUi();
  const bool signal_online = IdConnectionsAllowed() && signal_connected_.load();
#ifdef _WIN32
  auto host_presence = ui::HostPresence::Unused;
  if (managed_host_frontend_) {
    const auto online = local_host_ && local_host_->Connected() && local_host_status_.values.contains("online")
        ? std::optional<bool>(signal_online) : service_host_online_;
    host_presence = !online ? ui::HostPresence::Checking
                            : *online ? ui::HostPresence::Online : ui::HostPresence::Offline;
  }
#endif
  const bool identity_rejected = CanRegisterDevice();
  const bool signal_reconnecting = signal_connection_indicator_.Update(signal_online);
  for (const auto& main : {ui_->main, ui_->wall}) {
#if defined(__OHOS__)
    // Only the operating system owns this setting. Never bind it to the local
    // saved checkbox or wait for an ArkTS request in this 16 ms GUI tick.
    switch (GetHarmonyAutostartStatus()) {
      case HarmonyAutostartStatus::checking: main->set_autostart_status(ui::AutostartStatus::Checking); break;
      case HarmonyAutostartStatus::enabled: main->set_autostart_status(ui::AutostartStatus::Enabled); break;
      case HarmonyAutostartStatus::disabled: main->set_autostart_status(ui::AutostartStatus::Disabled); break;
      case HarmonyAutostartStatus::unsupported: main->set_autostart_status(ui::AutostartStatus::Unsupported); break;
      case HarmonyAutostartStatus::failed: main->set_autostart_status(ui::AutostartStatus::Failed); break;
    }
#endif
#ifdef _WIN32
    main->set_host_presence(host_presence);
#endif
    main->set_signal_connected(signal_online);
    main->set_identity_rejected(identity_rejected);
    main->set_signal_reconnecting(signal_reconnecting);
    main->set_signal_tls_error(signal_status_ ==
                                    MiniRtcSignalStatus::MiniRtcSignalTlsCertError);
    main->set_update_available(update_available_);
    switch (update_checker_->status()) {
      case UpdateChecker::Status::Idle:
        main->set_update_check_status(ui::UpdateCheckStatus::Idle);
        break;
      case UpdateChecker::Status::Checking:
        main->set_update_check_status(ui::UpdateCheckStatus::Checking);
        break;
      case UpdateChecker::Status::UpToDate:
        main->set_update_check_status(ui::UpdateCheckStatus::UpToDate);
        break;
      case UpdateChecker::Status::Available:
        main->set_update_check_status(ui::UpdateCheckStatus::Available);
        break;
      case UpdateChecker::Status::Failed:
        main->set_update_check_status(ui::UpdateCheckStatus::Failed);
        break;
    }
    main->set_current_version(CROSSDESK_VERSION);
    main->set_latest_version(UiText(latest_version_));
    main->set_release_name(UiText(release_name_));
    main->set_release_date(UiText(release_date_));
    main->set_settings_session_active(HasActiveSession());
  }
  if (show_offline_warning_window_) {
    ui_->main->set_offline_warning(UiText(offline_warning_text_));
    show_offline_warning_window_ = false;
  }

  // Keep this filter separate from DeskHub's current group, keyed by name so
  // adding/removing groups does not silently select a different one by index.
  const auto tr_group = [this](const char* zh) {
    return UiText(localization::Literal(zh, localization_language_index_).c_str());
  };
  std::vector<slint::SharedString> recent_groups{
      tr_group("全部设备"),
      tr_group("未分组")};
  const bool lan_mode = ui_->main->get_lan_mode();
  const bool incoming = ui_->main->get_recent_incoming();
  int recent_group_index = 0;
  if (!lan_mode && ui_->recent_group_filter) {
    if (ui_->recent_group_filter->empty()) recent_group_index = 1;
    else {
      const auto found = std::find(ui_->gallery.groups.begin(),
                                  ui_->gallery.groups.end(), *ui_->recent_group_filter);
      if (found == ui_->gallery.groups.end()) ui_->recent_group_filter.reset();
      else recent_group_index = int(found - ui_->gallery.groups.begin()) + 2;
    }
  }
  ui_->recent_filter_groups = ui_->gallery.groups;
  for (const auto& group : ui_->recent_filter_groups)
    recent_groups.push_back(UiText(group));
  const auto old_recent_groups = ui_->main->get_recent_groups();
  bool recent_groups_changed = !old_recent_groups ||
      old_recent_groups->row_count() != recent_groups.size();
  if (!recent_groups_changed)
    for (size_t i = 0; i < recent_groups.size(); ++i)
      recent_groups_changed |= old_recent_groups->row_data(i) != recent_groups[i];
  if (recent_groups_changed) {
    ui_->main->set_recent_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(recent_groups));
    for (const auto& window : {ui_->main, ui_->wall}) {
      if (!window->get_rename_group_open()) continue;
      const std::string target(window->get_rename_group_target());
      if (!target.empty() && !ui_->gallery.HasGroup(target)) {
        window->invoke_invalidate_group_rename(tr_group(
            GroupNameErrorMessage(gallery::Workspace::GroupNameError::kNotFound)));
      }
    }
  }
  ui_->main->set_recent_group_index(recent_group_index);

  // Derive group labels from the shared workspace, including devices with
  // multiple memberships. No separate grouping metadata is stored in history.
  std::unordered_map<std::string, std::string> group_labels;
  for (const auto& member : ui_->gallery.members) {
    if (member.group.empty()) continue;
    auto& label = group_labels[member.id];
    if (!label.empty()) label += " · ";
    label += member.group;
  }
  const auto is_connected = [this](const std::string& id) {
    const auto props = FindRemoteSession(id);
    return props && props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
           !props->closing_;
  };
  const auto preview_size = ui_->recent_preview_resolution.Update(
      gallery::PreviewResolution::Viewport(
          ui_->main->get_recent_preview_width(),
          ui_->main->get_recent_preview_height(),
          ui_->main->window().scale_factor()),
      gallery::PreviewResolutionDebouncer::Clock::now());
  const bool save_previews = config_center_->IsSaveRemotePreviews();
  if (!(preview_size == ui_->recent_preview_size) || !save_previews) {
    ui_->recent_preview_size = preview_size;
    ui_->recent_preview_images.clear();
  }
  const auto matches_view = [&](const Thumbnail::RecentConnection& connection) {
    const bool is_lan = connection.incoming_lan || !connection.lan.address.empty();
    return lan_mode == is_lan && incoming == !connection.controller_id.empty() &&
           (incoming || lan_mode ||
            ui_->gallery.MatchesGroup(connection.remote_id, ui_->recent_group_filter));
  };
  std::ostringstream signature_builder;
  signature_builder << save_previews << '\n'
                    << preview_size.width << ':' << preview_size.height << '\n'
                    << lan_mode << ':' << incoming << '\n'
                    << bool(ui_->recent_group_filter) << '\0'
                    << ui_->recent_group_filter.value_or("") << '\n';
  for (const auto& [key, connection] : recent_connections_) {
    if (!matches_view(connection)) continue;
    signature_builder << key << '\0' << connection.remote_id << '\0'
                      << connection.lan.address << ':' << connection.lan.port << '\0'
                      << connection.remote_host_name << '\0'
                      << static_cast<int>(connection.platform) << '\0'
                      << settings_.RecentConnectionDisplayName(connection) << '\0';
    if (incoming) {
      signature_builder << connection.controller_id << '\0' << connection.connected_at << '\n';
      continue;
    }
    signature_builder << group_labels[connection.remote_id] << '\0'
                      << device_presence_cache_.IsOnline(connection.remote_id)
                      << '\0' << is_connected(connection.remote_id)
                      << '\n';
  }
  const std::string signature = signature_builder.str();
  if (ui_->recent_model_signature == signature) {
    return;
  }
  ui_->recent_model_signature = signature;

  std::vector<ui::RecentConnection> model;
  model.reserve(recent_connections_.size());
  for (const auto& [_, connection] : recent_connections_) {
    if (!matches_view(connection)) continue;
    // Slint-generated scalar fields have no defaults. With no image,
    // has_thumbnail must remain false so the remote platform is rendered.
    ui::RecentConnection item{};
    item.remote_id = UiText(connection.remote_id);
    item.host_name = UiText(connection.remote_host_name);
    item.display_name = UiText(settings_.RecentConnectionDisplayName(connection));
    item.platform = UiText(HostPlatformName(connection.platform));
    item.lan = lan_mode;
    item.incoming = incoming;
    if (incoming) {
      item.source = UiText(connection.controller_id);
      item.last_connected = LocalDateTime(connection.connected_at);
      model.push_back(std::move(item));
      continue;
    }
    item.group_names = UiText(group_labels[connection.remote_id]);
    if (item.lan)
      item.endpoint = UiText(lan::FormatEndpoint(connection.lan.address,
                                                 connection.lan.port));
    item.online =
        !item.lan && device_presence_cache_.IsOnline(connection.remote_id);
    item.connected = is_connected(connection.remote_id);
    if (save_previews && !connection.image_path.empty()) {
      const auto path = connection.image_path.string();
      auto cached = ui_->recent_preview_images.find(path);
      if (cached == ui_->recent_preview_images.end()) {
        std::vector<unsigned char> rgba;
        int image_width = 0, image_height = 0;
        if (thumbnail_->DecodeImage(connection.image_path, preview_size.width,
                                    preview_size.height, &rgba, &image_width,
                                    &image_height)) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(image_width,
                                                           image_height);
          std::memcpy(pixels.begin(), rgba.data(), rgba.size());
          cached = ui_->recent_preview_images.emplace(
              path, slint::Image(std::move(pixels))).first;
        }
      }
      if (cached != ui_->recent_preview_images.end()) {
        item.thumbnail = cached->second;
        item.has_thumbnail = true;
      }
    }
    model.push_back(std::move(item));
  }
  // LoadThumbnail already orders connections by last update time. Keep that
  // order within each presence group while placing online devices first.
  std::stable_partition(
      model.begin(), model.end(),
      [](const ui::RecentConnection& connection) { return connection.online; });
  ui_->recent_model->set_vector(std::move(model));
}

void GuiApplication::SyncConnectionDialog() {
  const bool gallery_dialog = !ui_->gallery_auth_id.empty();
  const auto props = show_connection_status_window_
      ? FindRemoteSession(gallery_dialog ? ui_->gallery_auth_id : connection_dialog_target_)
      : nullptr;
  if (!props || props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    if (props) ui_->gallery_auth_id.clear();
    show_connection_status_window_ = false;
    for (const auto& window : {ui_->main, ui_->wall}) {
      window->set_connection_pending(false);
      window->set_connection_dialog_open(false);
    }
    ui_->connection_password_initialized = false;
    return;
  }

  if (ui_->connection_dialog_gallery != gallery_dialog ||
      ui_->connection_dialog_remote_id != props->remote_id_)
    ui_->connection_password_initialized = false;
  ui_->connection_dialog_gallery = gallery_dialog;
  ui_->connection_dialog_remote_id = props->remote_id_;
  auto& dialog = ui_->Window(gallery_dialog);
  auto& other = ui_->Window(!gallery_dialog);
  other->set_connection_pending(false);
  other->set_connection_dialog_open(false);
  const MiniRtcConnectionStatus status = props->connection_status_.load();
  const auto auth = props->connection_auth_.Get();
  const bool password_required = auth.password_required ||
      (status == MiniRtcConnectionStatus::MiniRtcConnectionIncorrectPassword && auth.validating);
  const bool pending = !password_required &&
      (status == MiniRtcConnectionStatus::MiniRtcConnectionConnecting || status == MiniRtcConnectionStatus::MiniRtcConnectionGathering);
  std::string text;
  if (password_required) {
    text = auth.validating
               ? localization::validate_password[localization_language_index_]
           : auth.incorrect_password
               ? localization::reinput_password[localization_language_index_]
               : localization::input_password[localization_language_index_];
  } else if (auth.unresponsive) {
    text = localization::join_unresponsive[localization_language_index_];
  } else if (pending && auth.checking_delivery) {
    text = localization::join_checking[localization_language_index_];
  } else if (pending && auth.received) {
    text = localization::join_received[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKind::Throttled) {
    text = localization::connection_auth_throttled[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKind::Busy) {
    text = localization::connection_service_busy[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKind::NotAuthenticated) {
    text = localization::connection_not_authenticated[localization_language_index_];
  } else {
    text = props->lan_session_ && !props->lan_session_->error.empty()
               ? props->lan_session_->error
               : ConnectionStatusText(status, localization_language_index_);
  }
  if (auth.retry_after > 0) {
    char retry_text[256];
    std::snprintf(retry_text, sizeof(retry_text),
        localization::connection_retry_after[localization_language_index_].c_str(),
        auth.retry_after);
    text += "\n" + std::string(retry_text);
  }

  dialog->set_connection_dialog_open(true);
  dialog->set_connection_status_text(UiText(text));
  dialog->set_connection_pending(pending);
  dialog->set_connection_password_required(password_required);
  dialog->set_connection_validating(auth.validating);
  if (password_required && !auth.validating &&
      !ui_->connection_password_initialized) {
    dialog->set_connection_password(props->remote_password_);
    dialog->set_connection_remember_password(props->remember_password_);
    ui_->connection_password_initialized = true;
  } else if (!password_required) {
    ui_->connection_password_initialized = false;
  }
}

void GuiApplication::SyncPlatformDialogs() {
#if _WIN32 && CROSSDESK_PORTABLE
  CheckPortableWindowsService();
  const PortableServiceInstallState state =
      portable_service_install_state_.load(std::memory_order_acquire);
  if (state == PortableServiceInstallState::succeeded) {
    portable_service_installed_ = true;
  }
  ui_->main->set_portable_service_settings_visible(true);
  ui_->main->set_portable_service_dialog_open(
      show_portable_service_install_window_);
  ui_->main->set_portable_service_suppressed_notice_open(
      show_portable_service_prompt_suppressed_window_);
  ui_->main->set_portable_service_installed(portable_service_installed_);
  ui_->wall->set_portable_service_settings_visible(true);
  ui_->wall->set_portable_service_installed(portable_service_installed_);
  ui_->main->set_portable_service_needs_repair(portable_service_needs_repair_);
  ui_->wall->set_portable_service_needs_repair(portable_service_needs_repair_);
  ui_->wall->set_portable_service_installing(
      state == PortableServiceInstallState::installing);
  ui_->main->set_portable_service_installing(
      state == PortableServiceInstallState::installing);
  ui_->main->set_portable_service_succeeded(
      state == PortableServiceInstallState::succeeded);
  const std::string* status = nullptr;
  if (state == PortableServiceInstallState::installing) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repairing
                   : localization::installing_windows_service)[localization_language_index_];
  } else if (state == PortableServiceInstallState::succeeded) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repair_success
                   : localization::windows_service_install_success)[localization_language_index_];
  } else if (state == PortableServiceInstallState::failed) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repair_failed
                   : localization::windows_service_install_failed)[localization_language_index_];
  }
  ui_->main->set_portable_service_status(status ? UiText(*status)
                                                : slint::SharedString{});
  if (show_portable_service_install_window_) {
    if (!ui_->portable_service_dialog_initialized) {
      ui_->main->set_portable_service_do_not_remind(
          portable_service_do_not_remind_);
      ui_->portable_service_dialog_initialized = true;
    }
  } else {
    ui_->portable_service_dialog_initialized = false;
  }
#else
  ui_->main->set_portable_service_settings_visible(false);
  ui_->main->set_portable_service_dialog_open(false);
  ui_->main->set_portable_service_suppressed_notice_open(false);
#endif
#ifdef __APPLE__
  RefreshMacPermissionStatus(false);
  const bool migration_running = mac_permission_migration_task_.valid();
  const bool permissions_pending = migration_running ||
      mac_permission_migration_failed_ || !mac_screen_recording_permission_granted_ ||
      !mac_accessibility_permission_granted_ || mac_microphone_state_ != MacMicrophoneState::ready;
  show_request_permission_window_ = !mac_permission_dialog_dismissed_ &&
      (mac_permission_dialog_requested_ || permissions_pending);
  ui_->main->set_microphone_installer_available(mac_microphone_installer_available_);
  ui_->main->set_microphone_installed(mac_microphone_state_ != MacMicrophoneState::missing);
  ui_->main->set_microphone_restart_required(mac_microphone_state_ == MacMicrophoneState::restart_required);
  ui_->main->set_mac_permission_settings_visible(true);
  ui_->wall->set_mac_permission_settings_visible(true);
  ui_->main->set_permission_migration_running(migration_running);
  ui_->main->set_permission_migration_failed(mac_permission_migration_failed_);
  ui_->main->set_permission_dialog_open(show_request_permission_window_);
  ui_->main->set_screen_recording_granted(
      mac_screen_recording_permission_granted_);
  ui_->main->set_accessibility_granted(mac_accessibility_permission_granted_);
#else
  ui_->main->set_permission_dialog_open(false);
#endif
}

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
void GuiApplication::SyncXWaylandWindowActivation() {
  if (!use_xwayland_gui_) {
    SyncStreamKeyboardFocus();
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->last_x11_activation_poll < 100ms) {
    return;
  }
  ui_->last_x11_activation_poll = now;

  if (!ui_->x11_focus_display) {
    ui_->x11_focus_display = XOpenDisplay(nullptr);
  }
  Display* display = ui_->x11_focus_display;
  const ::Window active_window = X11GetActiveWindow(display);
  const auto pid = active_window ? X11GetWindowProcessId(display, active_window) : std::nullopt;
  const auto title = active_window && (!pid || *pid == static_cast<unsigned long>(getpid()))
                         ? X11WindowTitle(display, active_window) : std::string{};
  ui_->main->set_window_active(title == "CrossDesk");
  const bool wall_active = title == std::string(ui_->wall->get_window_title());
  ui_->wall->set_window_active(wall_active);
  if (!wall_active && !ui_->gallery_control_id.empty()) ReleaseControl();
  for (auto& [_, view] : ui_->streams) {
    const bool active = view.Visible() && title == std::string(view.window->get_session_title());
    view.window->set_window_active(active);
    SetStreamKeyboardFocus(view, active);
  }
}
#endif

void GuiApplication::SetStreamKeyboardFocus(StreamView& view, bool focused) {
  if (ui_->releasing_input) return;
  const auto& props = view.session;
  const auto& id = props->remote_id_;
  const bool local_ui = view.window->get_local_input_active();
  focused = focused && view.Visible() && props->stream_window_open_ && view.video->stream_window_open_ &&
      !props->closing_ && !local_ui &&
      view.window->get_display_available() &&
      (!props->multiple_displays_supported_ ||
       (!props->display_subscription_dirty_ && !props->display_subscription_failed_ &&
        props->display_subscription_ack_ == props->display_subscription_request_)) &&
      props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
#if defined(__APPLE__)
  const bool active = view.Visible() && IsStreamWindowActive(view.window->window().appkit_view());
#elif defined(_WIN32)
  const auto hwnd = view.Visible() ? view.window->window().win32_hwnd() : nullptr;
  const bool active = hwnd && GetForegroundWindow() == hwnd;
#endif
#if defined(__APPLE__) || defined(_WIN32)
  view.window->set_window_active(active);
  focused = focused && active;
#elif defined(__OHOS__)
  focused = focused && IsHarmonyWindowActive(view.window->window());
#else
  focused = focused && view.window->get_window_active() && view.window->get_video_input_focused();
#endif
  if (!focused) {
    if (ui_->gallery_control_id.empty() && ui_->focused_stream == &view) {
      UpdateStreamKeyboardFocus(false, local_ui, focus_on_stream_window_,
          [this](bool preserve_local_ui) { ReleaseControl(preserve_local_ui); });
    }
    return;
  }
  if (focus_on_stream_window_ && ui_->focused_stream == &view && controlled_remote_id_ == id &&
      start_keyboard_capturer_ == props->control_mouse_) return;
  if (!controlled_remote_id_.empty()) ReleaseControl();
  controlled_remote_id_ = id;
  ui_->focused_stream = &view;
  props->input_display_ = view.Display();
  focus_on_stream_window_ = true;
  start_keyboard_capturer_ = props->control_mouse_;
  {
    std::unique_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_)
      session->last_focused_stream_ = session == props;
    props->clipboard_allowed_ = props->control_mouse_;
  }
  if (props->control_mouse_) {
#ifdef _WIN32
    // Establish heartbeat recovery even if the first key arrives before Tick.
    keyboard_.SendHeartbeat(true);
#endif
    clipboard_.HandleLocalUpdate();
  }
}

bool GuiApplication::AcceptStreamInput(StreamView& view) {
  SetStreamKeyboardFocus(view, true);
  return !ui_->releasing_input && focus_on_stream_window_ && view.session->control_mouse_ &&
         controlled_remote_id_ == view.session->remote_id_ && ui_->focused_stream == &view;
}

bool GuiApplication::RequestWindowFullscreen(StreamView& view) {
  // A shortcut can be the first input after switching between session windows.
  SetStreamKeyboardFocus(view, true);
  if (ui_->releasing_input || !focus_on_stream_window_ || !ui_->gallery_control_id.empty() ||
      controlled_remote_id_ != view.session->remote_id_ || view.window->get_local_input_active() ||
      (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_)) return false;
  devices_.RequestFullscreenToggle();
  return true;
}

bool GuiApplication::WindowFullscreenKeyDown() {
#if defined(_WIN32) || defined(__APPLE__)
  auto* view = FindStreamView(controlled_remote_id_);
  if (!view || !ui_->gallery_control_id.empty()) return false;
#if defined(_WIN32)
  return ui_->window_shortcut.InProgress(view->window->window().win32_hwnd());
#else
  return IsStreamWindowFullscreenKeyDown(view->window->window().appkit_view());
#endif
#else
  return false;
#endif
}

void GuiApplication::SyncStreamKeyboardFocus() {
#if defined(__OHOS__)
  ui_->main->set_window_active(IsHarmonyWindowActive(ui_->main->window()));
  ui_->wall->set_window_active(IsHarmonyWindowActive(ui_->wall->window()));
#endif
  if (!ui_->gallery_control_id.empty()) {
#if defined(__APPLE__)
    if (!IsGalleryWindowActive()) ReleaseControl();
#elif defined(_WIN32)
    if (GetForegroundWindow() != ui_->wall->window().win32_hwnd()) ReleaseControl();
#elif defined(__OHOS__)
    if (!IsHarmonyWindowActive(ui_->wall->window())) ReleaseControl();
#endif
  }
  for (auto& [_, view] : ui_->streams) {
#if defined(__OHOS__)
    view.window->set_window_active(IsHarmonyWindowActive(view.window->window()));
#endif
    SetStreamKeyboardFocus(view, true);
  }
}

GuiApplication::StreamView* GuiApplication::FindStreamView(const std::string& id) {
  if (!ui_) return nullptr;
  if (ui_->focused_stream && ui_->focused_stream->session->remote_id_ == id) return ui_->focused_stream;
  auto it = ui_->streams.find(id);
  return it == ui_->streams.end() ? nullptr : &it->second;
}

void GuiApplication::SyncStreamWindows() {
  struct Open { std::shared_ptr<RemoteSession> session, video; int display = -1; };
  std::map<std::string, Open> open;
  const auto now = std::chrono::steady_clock::now();
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_) {
      if (session->closing_ || !session->was_connected_) continue;
      if (session->stream_window_open_) open.emplace(id, Open{session, session});
      DisplaySubscription request;
      {
        std::lock_guard frame_lock(session->display_frames_mutex_);
        request.displays.push_back(session->selected_display_.load());
        for (auto it = session->display_frames_.begin(); it != session->display_frames_.end();) {
          if (!it->second->stream_window_open_ || !session->stream_window_open_ || !session->multiple_displays_supported_) {
            it = session->display_frames_.erase(it);
            session->display_subscription_dirty_ = true;
          } else {
            request.displays.push_back(it->first);
            open.emplace(id + "\nDisplay" + std::to_string(it->first), Open{session, it->second, it->first});
            ++it;
          }
        }
      }
      if (!session->peer_ || !session->multiple_displays_supported_ ||
          session->connection_status_ != MiniRtcConnectionConnected) continue;
      std::sort(request.displays.begin(), request.displays.end());
      const bool changed = session->display_subscription_resync_.exchange(false) || session->display_subscription_dirty_ || request.displays != session->display_subscription_sent_;
      const bool waiting = session->display_subscription_ack_ != session->display_subscription_request_;
      if (!changed && (!waiting || now - session->display_subscription_at_ < 5s)) continue;
      if (changed) {
        if (++session->display_subscription_request_ == 0) ++session->display_subscription_request_;
        session->display_subscription_failed_ = false;
      } else session->display_subscription_failed_ = true;
      request.request_id = session->display_subscription_request_;
      const auto message = request.ToJson().dump();
      const bool sent = MiniRtcSendReliableDataFrame(session->peer_, message.data(), message.size(), kControlStream) == 0;
      session->display_subscription_at_ = now;
      session->display_subscription_sent_ = request.displays;
      session->display_subscription_dirty_ = false;
      if (!sent) session->display_subscription_failed_ = true;
    }
  }
  for (auto it = ui_->streams.begin(); it != ui_->streams.end();) {
    auto entry = open.find(it->first);
    if (entry != open.end() && entry->second.session == it->second.session && entry->second.video == it->second.video) {
      ++it; continue;
    }
    if (ui_->focused_stream == &it->second) ReleaseControl();
    it->second.SaveSize(*config_center_);
    it = ui_->streams.erase(it);
  }
  for (const auto& [id, entry] : open) {
    auto [it, created] = ui_->streams.try_emplace(id, entry.session, entry.video, entry.display);
    if (created) InitializeStreamWindow(it->second);
    SyncStreamWindow(it->second);
  }
}

void GuiApplication::InitializeStreamWindow(StreamView& view) {
  auto& stream = view.window;
  if (const auto& direct = view.session->lan_session_) {
    view.endpoint = lan::FormatEndpoint(direct->target.address, direct->target.port);
    // LAN permits simultaneous connections to the same address. Give each
    // window a stable title even when the other connection closes first.
    for (const auto& [_, other] : ui_->streams)
      if (&view != &other && other.endpoint == view.endpoint)
        view.endpoint_window_number = std::max(view.endpoint_window_number,
                                               other.endpoint_window_number + 1);
  } else {
    view.endpoint = FormatPeerId(view.session->remote_id_.c_str());
  }
#if defined(__linux__) && !defined(__OHOS__)
  stream->window().set_xdg_app_id("crossdesk-remote-control");
  stream->set_custom_titlebar(use_xwayland_gui_);
#endif
#if defined(_WIN32)
  stream->set_fullscreen_shortcut_label("Ctrl+Alt+F");
#elif defined(__APPLE__)
  stream->set_fullscreen_shortcut_label("Globe+F");
#endif
  stream->set_control_hand_cursor_supported(SupportsControlHandCursor(ui_->main->window()));
  RegisterFontAwesome(stream->window());
  ui_localization::ApplyStreamWindowStrings(stream, localization_language_index_);
  stream->set_displays(view.display_model);
  stream->set_remote_resolutions(view.resolution_model);
  stream->set_stats_rows(view.stats_model);
  BindStreamCallbacks(view);
  view.presenter.PrepareWindow(stream, [this, &view] {
    NotifyVideoFrameReady(*view.video);
  });
  view.video->SetVideoRenderer(view.renderer);
  if (stream->get_custom_titlebar()) view.normal_size.height += kWaylandTitlebarLogicalHeight;
  if (auto saved = config_center_->GetStreamWindowSize(view.SizePreferenceKey()))
    view.normal_size = *saved;
  stream->window().set_size(slint::LogicalSize({
      static_cast<float>(view.normal_size.width), static_cast<float>(view.normal_size.height)}));
}

void GuiApplication::SyncStreamWindow(StreamView& view) {
  auto& stream = view.window;
  const auto& props = view.session;
  const auto& video = view.video;
  const auto name = SessionDisplayName(props->remote_id_);
  auto title = "CrossDesk — " + (name.empty() ? view.endpoint : name + " (" + view.endpoint + ")");
  if (view.endpoint_window_number > 1) title += " #" + std::to_string(view.endpoint_window_number);
  if (props->multiple_displays_supported_) title += " — " + localization::FormatDisplayLabel(view.Display(), "", localization_language_index_);
  stream->set_session_title(UiText(title));
#if _WIN32
  ConfigureWindowsStreamTaskbar(stream->window().win32_hwnd());
  ConfigureWindowsWindowIcons(stream->window().win32_hwnd());
#elif defined(__APPLE__)
  if (view.chrome_attempts > 0) {
    if (ConfigureStreamWindowLiveResize(stream->window().appkit_view(),
            [weak = slint::ComponentWeakHandle(stream)](bool active) {
              if (auto handle = weak.lock()) {
                (*handle)->set_fullscreen_transitioning(active);
                return (*handle)->get_native_video_enabled();
              }
              return false;
            }, [this, id = props->remote_id_] {
              auto* view = FindStreamView(id);
              return view && RequestWindowFullscreen(*view);
            })) {
      view.chrome_attempts = 0;
    } else {
      --view.chrome_attempts;
    }
  }
#endif
  if (view.position_attempts > 0 && NativeWindowReady(stream->window())) {
    if (PositionWindowAtCenter(stream->window(), ui_->main->window(),
            view.normal_size.width, view.normal_size.height))
      --view.position_attempts;
    else
      view.position_attempts = 0;
    if (view.position_attempts == 0) stream->show();
  }
  const bool visible = view.Visible();
  if (view.presenter.EnsureAttached() || (visible && !view.was_visible)) {
    NotifyVideoFrameReady(*video);
  }
  view.was_visible = visible;
  const MiniRtcConnectionStatus status = props->connection_status_.load();
  bool remote_update_available = false;
  HostPlatform remote_platform = HostPlatform::Unknown;
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    std::lock_guard lock(props->remote_version_mutex_);
    remote_platform = props->remote_platform_;
    // Wait for host_info: a version still in transit is not a legacy peer.
    if (props->remote_host_info_received_ && !props->remote_update_dismissed_) {
      remote_update_available = props->remote_app_version_.empty() ||
          (update_checker_->latest() &&
           AvailableAppUpdate(props->remote_app_version_,
                              *update_checker_->latest()).has_value());
    }
  }
  stream->set_remote_update_visible(remote_update_available);
  stream->set_secure_attention_supported(remote_platform == HostPlatform::Windows);
  stream->set_swap_macos_ctrl_cmd_visible(
      MacosModifierSwap::AppliesTo(remote_platform));
  const bool waiting_for_frame =
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      !stream->get_has_frame();
  // Once the peer is connected, the frame-waiting hint replaces the
  // connection status. Keeping these states mutually exclusive also avoids a
  // transient overlap when both properties are synchronized in one tick.
  stream->set_status_text(UiText(
          status == MiniRtcConnectionStatus::MiniRtcConnectionConnected
              ? std::string{}
              : ConnectionStatusText(status, localization_language_index_)));
  stream->set_receiving_text(UiText(
          props->display_subscription_failed_
              ? localization::Literal("屏幕请求失败，请关闭不用的窗口后重试", localization_language_index_)
              : waiting_for_frame ? localization::receiving_screen[localization_language_index_]
              : std::string{}));
  stream->set_mouse_control_enabled(props->control_mouse_);
  {
    std::lock_guard lock(props->privacy_status_mutex_);
    const auto& status = props->privacy_status_;
    const uint64_t now = SDL_GetTicks();
    const auto controls = GetPrivacyControlState(
        status, props->privacy_status_received_, props->privacy_command_pending_,
        now - props->privacy_status_tick_, now - props->privacy_command_tick_);
    const bool connected =
        props->connection_status_.load() == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
    stream->set_privacy_unlock_visible(connected && props->privacy_unlock_notice_);
    const bool warn = connected && remote_platform == HostPlatform::Windows &&
        view.fixed_display < 0 && visible && !stream->get_modal_visible() &&
        props->remote_service_warning_.Visible(now);
    stream->set_service_warning(UiText(warn
        ? localization::remote_service_unavailable_message[localization_language_index_]
        : std::string{}));
    stream->set_privacy_can_lock(connected && props->privacy_desktop_available_ &&
        props->privacy_status_received_ && status.supported &&
        now - props->privacy_status_tick_ <= 5000 &&
        (!props->privacy_command_pending_ || now - props->privacy_command_tick_ >= 15000));
    stream->set_privacy_active(controls.active);
    stream->set_privacy_off(connected && controls.off);
    stream->set_privacy_unsupported(controls.unsupported);
    stream->set_privacy_visible(props->privacy_desktop_available_);
    stream->set_privacy_can_toggle(
        props->privacy_desktop_available_ && props->control_mouse_ &&
        connected && controls.can_toggle);
    const int language = localization_language_index_;
    std::string text = !connected || !props->privacy_status_received_
        ? localization::privacy_screen[language]
        : controls.unsupported ? localization::privacy_unsupported[language]
        : controls.enabled ? localization::privacy_on[language]
        : controls.off ? localization::privacy_off[language]
        : localization::privacy_screen[language];
    stream->set_privacy_status_text(UiText(text));
  }
  const bool connected = status == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  const bool focused = ui_->focused_stream == &view;
  view.overlay.Sync(stream->global<ui::RemoteCursor>(), *props, *video, view.Display(), remote_platform,
                    props->control_mouse_ ? view.cursor_mode : CursorMode::remote,
                    focused && !ui_->pressed_mouse_buttons.empty(), connected && stream->get_has_frame());
  stream->set_remote_cursor_active(view.overlay.available);
  stream->set_remote_cursor_shape(int(view.overlay.shape));
  stream->set_game_mouse_supported(connected && props->control_mouse_ && props->relative_mouse_supported_ &&
                                   CanUseGlobalPointerPosition());
  const bool missing = (view.cursor_mode == CursorMode::remote && !view.overlay.position_ready) ||
                       (view.cursor_mode == CursorMode::game && !view.overlay.available);
  if (focused && ui_->relative_input) {
    const bool unlock = keyboard_.MouseUnlockRequested();
    if (unlock || missing || !props->relative_mouse_supported_ || !PollLockedMouse(view, false)) {
      UnlockMouse();
      if (!unlock && connected) view.fallback_until = SDL_GetTicks() + 2500;
    }
  } else if (missing) {
    view.cursor_mode = CursorMode::local;
    if (connected) view.fallback_until = SDL_GetTicks() + 2500;
  }
  stream->set_cursor_fallback(connected && SDL_GetTicks() < view.fallback_until);
  stream->set_cursor_mode(int(view.cursor_mode));
  stream->set_audio_enabled(props->audio_capture_button_pressed_);
  stream->set_audio_volume(props->audio_capture_button_pressed_ ? props->audio_volume_percent_ : 0);
  using MicUi = RemoteSession::MicrophoneUi;
  const auto mic = props->microphone_ui_;
#ifndef __OHOS__
  stream->set_microphone_visible(status == MiniRtcConnectionConnected && props->microphone_supported_);
#endif
  stream->set_microphone_active(mic == MicUi::sending);
  stream->set_microphone_pending(mic == MicUi::waiting);
  stream->set_microphone_error(mic == MicUi::busy || mic == MicUi::remote_error ||
                               mic == MicUi::local_error || mic == MicUi::connection_error);
  const int mic_language = localization_language_index_;
  const auto mic_tooltip = [&] {
    switch (mic) {
      case MicUi::sending: return localization::microphone_disable[mic_language];
      case MicUi::waiting: return localization::microphone_pending[mic_language];
      case MicUi::busy: return localization::microphone_busy[mic_language];
      case MicUi::remote_error:
        return remote_platform == HostPlatform::MacOS
            ? localization::microphone_mac_remote_error[mic_language]
            : localization::microphone_remote_error[mic_language];
      case MicUi::local_error: return localization::microphone_local_error[mic_language];
      case MicUi::connection_error: return localization::microphone_connection_error[mic_language];
      default: return localization::microphone_enable[mic_language];
    }
  };
  stream->set_microphone_tooltip(UiText(mic_tooltip()));
  {
    std::lock_guard lock(props->video_settings_mutex_);
    if (props->video_settings_pending_ &&
        SDL_GetTicks() - props->video_settings_request_tick_ > 5000) {
      props->video_settings_pending_ = false;
      props->video_settings_failed_ = true;
      const auto request_id = props->video_settings_.request_id;
      props->video_settings_ = props->applied_video_settings_;
      props->video_settings_.request_id = request_id;
    }
    stream->set_video_settings_enabled(status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                                     props->video_settings_supported_);
    stream->set_video_settings_feedback(UiText(
        props->video_settings_failed_
            ? localization::video_settings_failed[localization_language_index_] : ""));
    view.confirmed_frame_rate = props->confirmed_frame_rate_.Get();
    if (props->video_profile_to_save_) {
      if (config_center_->RememberVideoProfile(props->device_preference_key_, *props->video_profile_to_save_) != 0)
        LOG_WARN("Could not save device video profile");
      props->video_profile_to_save_.reset();
    }
    stream->set_video_chroma_supported(props->full_chroma_supported_);
    stream->set_video_chroma_enabled(stream->get_video_settings_enabled() && !props->video_settings_pending_);
    stream->set_video_full_chroma(props->video_settings_.full_chroma);
    stream->set_video_hdr_supported(props->hdr_video_supported_);
    stream->set_video_hdr_enabled(props->video_settings_.hdr_video);
    stream->set_video_quality_index(props->video_settings_.quality);
    stream->set_high_frame_rate_supported(props->high_frame_rate_supported_);
    stream->set_extended_video_settings_supported(props->extended_video_settings_supported_);
    stream->set_frame_rate_index(int(std::find(kVideoFrameRates.begin(), kVideoFrameRates.end(),
        props->video_settings_.frame_rate) - kVideoFrameRates.begin()));
    stream->set_adaptation_policy_index(props->video_settings_.preference);
    const bool bitrate_supported = props->preview_subscription_supported_ && props->preview_bandwidth_supported_;
    stream->set_video_bitrate_supported(bitrate_supported);
    stream->set_video_bitrate_enabled(bitrate_supported && stream->get_video_settings_enabled() && !props->video_settings_pending_);
    stream->set_video_bitrate_mbps(config_center_->GetVideoProfiles(
        props->device_preference_key_).bitrate_mbps[props->video_settings_.preference]);
  }
  view.ObserveWindowState();
  stream->set_stats_visible(props->net_traffic_stats_button_pressed_);

  std::vector<slint::SharedString> displays;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    const int display = view.Display();
    stream->set_display_available(!props->remote_host_info_received_ ||
        (display >= 0 && size_t(display) < props->display_info_list_.size() &&
         props->display_info_list_[display].width > 0 && props->display_info_list_[display].height > 0));
    displays.reserve(props->display_info_list_.size());
    for (size_t index = 0; index < props->display_info_list_.size(); ++index) {
      displays.emplace_back(UiText(localization::FormatDisplayLabel(
          index, props->display_info_list_[index].name,
          localization_language_index_)));
    }
  }
  ui::UpdateModelRows(*view.display_model, std::move(displays));
  stream->set_selected_display(view.Display());
  stream->set_display_switch_enabled(view.fixed_display < 0);
  stream->set_multiple_displays_supported(view.fixed_display < 0 && props->multiple_displays_supported_ && view.display_model->row_count() > 1);
  stream->set_display_subscription_error(props->display_subscription_failed_);
  video->UpdatePresentationFps(status == MiniRtcConnectionConnected, std::chrono::steady_clock::now());
  {
    std::lock_guard lock(props->display_resolution_mutex_);
    auto& state = props->display_resolution_;
    state.Expire(SDL_GetTicks());
    view.resolution_choices = {};
    int selected = -1;
    std::vector<slint::SharedString> resolutions;
    for (const auto& display : state.displays) {
      if (display.display_id != view.Display()) continue;
      view.resolution_choices = display;
      for (const auto& mode : display.modes) {
        if (mode == display.current) selected = int(resolutions.size());
        resolutions.emplace_back(UiText(FormatResolution(mode.width, mode.height)));
      }
      break;
    }
    const bool visible = status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                         !resolutions.empty();
    ui::UpdateModelRows(*view.resolution_model, std::move(resolutions));
    stream->set_remote_resolution_visible(visible);
    stream->set_remote_resolution_enabled(visible && !state.pending);
    stream->set_remote_resolution_index(selected);
    stream->set_remote_resolution_feedback(UiText(
        state.failed ? localization::video_settings_failed[localization_language_index_] : ""));
  }

  const auto now = std::chrono::steady_clock::now();
  const bool has_report = status == MiniRtcConnectionConnected &&
                          props->net_traffic_stats_.HasRecentReport(now);
  const auto net = props->net_traffic_stats_.Load();
  const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
  stream->set_stats_encoder(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected && !codecs.remote_encoder.empty()
          ? codecs.remote_encoder : "—"));
  stream->set_stats_decoder(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected && !codecs.local_decoder.empty()
          ? codecs.local_decoder : "—"));
  stream->set_stats_encryption_known(has_report);
  stream->set_stats_encryption_enabled(has_report && net.srtp_active);
  std::vector<ui::NetworkStatsRow> stats_rows;
  stats_rows.reserve(4);
  const auto append_stats_row = [&](const std::string& label,
                                    const auto& inbound, const auto& outbound) {
    ui::NetworkStatsRow row;
    row.label = UiText(label);
    row.inbound = UiText(FormatBitrate(inbound.bitrate));
    row.outbound = UiText(FormatBitrate(outbound.bitrate));
    row.loss_rate = UiText(FormatLossRate(inbound.loss_rate));
    stats_rows.push_back(std::move(row));
  };
  append_stats_row(localization::video[localization_language_index_],
                   net.video_inbound_stats, net.video_outbound_stats);
  append_stats_row(localization::audio[localization_language_index_],
                   net.audio_inbound_stats, net.audio_outbound_stats);
  append_stats_row(localization::data[localization_language_index_],
                   net.data_inbound_stats, net.data_outbound_stats);
  append_stats_row(localization::total[localization_language_index_],
                   net.total_inbound_stats, net.total_outbound_stats);
  ui::UpdateModelRows(*view.stats_model, std::move(stats_rows));
  {
    std::lock_guard lock(video->video_frame_mutex_);
    stream->set_stats_resolution(UiText(FormatResolution(video->video_width_, video->video_height_)));
  }
  const auto mode = has_report ? props->traversal_mode_.load() : MiniRtcTraversalUnknown;
  const bool direct = mode == MiniRtcTraversalP2P;
  stream->set_stats_connection_mode(UiText(mode == MiniRtcTraversalP2P
      ? localization::connection_mode_direct[localization_language_index_]
      : mode == MiniRtcTraversalRelay
          ? localization::connection_mode_relay[localization_language_index_] : "—"));
  stream->set_stats_local_endpoint(UiText(direct ? net.local_endpoint : ""));
  stream->set_stats_remote_endpoint(UiText(direct ? net.remote_endpoint : ""));
  const auto& session = props->lan_session_;
  stream->set_stats_remote_target(UiText(
      direct && session && lan::IsDnsName(session->target.address)
          ? lan::FormatEndpoint(session->target.address, session->target.port) : ""));

  stream->set_stats_fps(UiText(std::to_string(video->fps_)));
  if (props->net_traffic_stats_button_pressed_) {
    const auto decoded = video->received_video_stats_.Get();
    stream->set_stats_decode_fps(UiText(decoded.fps ? std::to_string(*decoded.fps) : "—"));
    stream->set_stats_target_fps(UiText(view.confirmed_frame_rate ? std::to_string(*view.confirmed_frame_rate) : "—"));
  }
  const bool show_latency = props->net_traffic_stats_button_pressed_ &&
                            status == MiniRtcConnectionConnected;
  const bool refresh_latency = show_latency &&
      (video->last_latency_refresh_ == std::chrono::steady_clock::time_point{} ||
       now - video->last_latency_refresh_ >= 1s);
  if (!show_latency) {
    video->last_latency_refresh_ = {};
    video->video_latency_snapshot_.reset();
  } else if (refresh_latency) {
    video->last_latency_refresh_ = now;
    video->video_latency_snapshot_ = video->video_latency_->Get(now);
  }
  const auto& latency = video->video_latency_snapshot_;
  stream->set_stats_video_latency(UiText(
          latency ? std::to_string(
                        static_cast<int>(std::lround(latency->average_ms))) +
                        " ms"
                  : "—"));
  const auto display_rtt = props->net_traffic_stats_.SmoothedRttMs(now);
  std::string connection_latency = "—";
  if (show_latency && display_rtt) {
    connection_latency =
        *display_rtt < 1
            ? "<1 ms"
            : std::to_string(static_cast<int>(std::lround(*display_rtt))) + " ms";
  }
  stream->set_stats_connection_latency(UiText(connection_latency));
  if (refresh_latency) {
    LOG_DEBUG("Latency stats: remote={} video_ms={} video_samples={} video_endpoint={} "
              "rtt_raw_ms={} rtt_display_ms={}",
              props->remote_id_, latency ? latency->average_ms : -1,
              latency ? latency->samples : 0,
              !latency ? "unavailable" : latency->estimated ? "estimated" : "presented",
              net.rtt_ms,
              display_rtt.value_or(-1));
  }
}

void GuiApplication::SyncSessionVideoStats() {
  const auto now = VideoLatencyFrame::Clock::now();
  const bool log = last_video_frame_gap_log_time_ ==
                       VideoLatencyFrame::Clock::time_point{} ||
      now - last_video_frame_gap_log_time_ >= std::chrono::seconds(5);
  if (log) last_video_frame_gap_log_time_ = now;
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [id, props] : remote_sessions_) {
    if (!props) continue;
    const bool connected = props->connection_status_ == MiniRtcConnectionConnected;
    props->UpdatePresentationFps(connected, now);
    const bool paused = props->preview_subscription_supported_ &&
                        props->preview_requested_.fps == 0;
    const auto primary = ui_->streams.find(id);
    const auto* view = primary == ui_->streams.end() ? nullptr : &primary->second;
    const bool active = connected && view && view->Visible() && !props->closing_ && !paused;
    LogVideoFrameDiagnostics(id,
        props->video_latency_->SetFrameGapTrackingEnabled(
            active, props->selected_display_, now));
    if (active && log) {
      LogVideoFrameDiagnostics(id, props->video_latency_->TakeDiagnostics(now));
      if (const auto latency = props->video_latency_->Get(now)) {
        const auto net = props->net_traffic_stats_.Load();
        const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
        LOG_INFO("Video latency baseline: remote={} display={} endpoint={} sample_window_ms=1000 "
                 "samples={} avg_ms={} p50_ms={} p95_ms={} p99_ms={} "
                 "capture_to_receive_avg_ms={} receive_to_endpoint_avg_ms={} split_samples={} "
                 "rtt_ms={} mode={} encoder={} decoder={} present_fps={}",
                 id, props->selected_display_.load(), latency->estimated ? "estimated" : "presented",
                 latency->samples, latency->average_ms, latency->p50_ms, latency->p95_ms, latency->p99_ms,
                 latency->capture_to_receive_ms, latency->receive_to_endpoint_ms, latency->split_samples,
                 props->net_traffic_stats_.HasRecentReport(now) ? net.rtt_ms : -1,
                 props->traversal_mode_.load() == MiniRtcTraversalP2P ? "direct" : "relay",
                 codecs.remote_encoder, codecs.local_decoder, props->fps_);
      }
    }
  }
  for (auto& [_, view] : ui_->streams) {
    if (view.fixed_display < 0) continue;
    const bool active = view.Visible() && view.session->connection_status_ == MiniRtcConnectionConnected &&
        !view.session->closing_ && view.session->preview_requested_.fps != 0;
    const auto label = view.session->remote_id_ + "/" + MakeDisplayStreamId(view.Display());
    LogVideoFrameDiagnostics(label, view.video->video_latency_->SetFrameGapTrackingEnabled(active, view.Display(), now));
    if (active && log) LogVideoFrameDiagnostics(label, view.video->video_latency_->TakeDiagnostics(now));
  }
}

void GuiApplication::SyncStreamVideoFrame(
    StreamView& view, std::optional<double> timer_lateness_ms) {
  const auto& props = view.video;
  props->video_latency_->RecordRenderTick(timer_lateness_ms);

  SlintVideoPresenter::Frame frame;
  {
    std::lock_guard lock(props->video_frame_mutex_);
    frame.nv12 = props->front_frame_;
    frame.bgra = props->front_bgra_frame_;
    frame.width = props->video_width_;
    frame.height = props->video_height_;
    frame.sequence = props->video_frame_sequence_;
    frame.timing = props->video_frame_timing_;
  }

  const auto result = view.presenter.Present(frame);
  if (result.width > 0 && result.height > 0) {
    view.window
        ->set_stats_resolution(UiText(FormatResolution(result.width, result.height)));
  }
  props->frame_count_ += result.new_frames;
}

void GuiApplication::PresentPendingVideoFrame(std::optional<double> timer_lateness_ms) {
  for (auto& [_, view] : ui_->streams) {
    if (view.Visible() && (view.video->frame_dirty_.exchange(false) || view.presenter.NeedsRedraw()))
      SyncStreamVideoFrame(view, timer_lateness_ms);
  }
}

void GuiApplication::RequestKeyboardDrain() {
  if (keyboard_drain_queued_.exchange(true, std::memory_order_acq_rel)) return;
  slint::invoke_from_event_loop([this] {
    keyboard_drain_queued_.store(false, std::memory_order_release);
    if (exit_ || !ui_ || ui_->releasing_input) return;
    // The native foreground window or display subscription may have changed
    // since the hook queued this event, before the periodic UI tick runs.
    SyncStreamKeyboardFocus();
    if (!focus_on_stream_window_ ||
        !start_keyboard_capturer_ || !keyboard_capturer_is_started_) return;
    // Focus transitions clear the capture queue synchronously. A wake queued
    // for an older window can only drain current events, never replay old keys.
    devices_.DrainCapturedKeyboardInput();
    keyboard_.SendHeartbeat(false);
  });
}

void GuiApplication::RequestVideoPresent() {
  if (!video_present_enabled_.load(std::memory_order_relaxed)) return;
  // A decoder thread can produce frames faster than the UI drains wakeups, and
  // the post itself allocates on the event queue. Coalesce to one in-flight
  // task; the newest frame is picked up when it runs because presentation reads
  // the session's latest frame, not a queued copy.
  if (video_present_queued_.exchange(true, std::memory_order_acq_rel)) return;
  const auto queued_at = std::chrono::steady_clock::now();
  // Safe to capture this: the task only runs while the event loop is running,
  // and Cleanup() (which resets ui_) runs after run_event_loop() returns.
  slint::invoke_from_event_loop([this, queued_at] {
    video_present_queued_.store(false, std::memory_order_release);
    if (exit_ || !ui_) return;
    const double queued_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - queued_at).count();
    for (auto& [_, view] : ui_->streams) {
      if (view.Visible() && view.video->frame_dirty_)
        view.video->video_latency_->RecordFrameWake(queued_ms);
    }
    PresentPendingVideoFrame();
  });
}

void GuiApplication::UpdateVideoFrameScheduler() {
#if defined(__APPLE__)
  if (ui_->video_scheduler.IsRunning()) {
    bool visible = false, pending = false;
    for (auto& [_, view] : ui_->streams) {
      if (!view.Visible()) continue;
      visible = true;
      pending |= view.video->frame_dirty_ || view.presenter.NeedsRedraw();
    }
    ui_->video_scheduler.SetEnabled(visible);
    if (pending) ui_->video_scheduler.Request();
    return;
  }
#endif
  const bool visible = std::any_of(ui_->streams.begin(), ui_->streams.end(),
      [](const auto& entry) { return entry.second.Visible(); });
  video_present_enabled_.store(visible, std::memory_order_relaxed);
  if (!visible) {
    if (ui_->video_timer.running()) ui_->video_timer.stop();
    next_video_frame_time_ = {};
  } else if (!ui_->video_timer.running()) {
    ScheduleNextVideoFrame();
  }
}

void GuiApplication::ScheduleNextVideoFrame() {
  // Frame arrival can already wake the UI immediately. This timer picks up
  // pending work between wakeups and is shared by all visible stream windows.
  // Use the fastest confirmed target; legacy peers start at the previous 60 Hz.
  int refresh_rate = 0;
  for (const auto& [_, view] : ui_->streams) {
    if (view.Visible())
      refresh_rate = std::max(refresh_rate, view.confirmed_frame_rate.value_or(60));
  }
  if (refresh_rate == 0) refresh_rate = 60;  // All streams are paused or hidden.
  const auto frame_interval = std::chrono::nanoseconds(1'000'000'000 / refresh_rate);
  const auto now = std::chrono::steady_clock::now();
  if (next_video_frame_time_ == std::chrono::steady_clock::time_point{}) {
    next_video_frame_time_ = now;
  }

  if (now >= next_video_frame_time_) {
    const double lateness_ms = std::chrono::duration<double, std::milli>(
        now - next_video_frame_time_).count();
    for (auto& [_, view] : ui_->streams) {
      if (!view.Visible()) continue;
      view.video->video_latency_->RecordSchedulerTick(
          lateness_ms, (now - next_video_frame_time_) / frame_interval);
    }
    // Measure a long stall before resynchronizing, without replaying missed
    // frames. Otherwise the most important scheduler delays appear as zero.
    if (now - next_video_frame_time_ > 250ms) next_video_frame_time_ = now;
    PresentPendingVideoFrame(lateness_ms);
    do {
      next_video_frame_time_ += frame_interval;
    } while (next_video_frame_time_ <= now);
  }

  const auto after_render = std::chrono::steady_clock::now();
  const auto remaining = std::max(next_video_frame_time_ - after_render,
                                  std::chrono::steady_clock::duration::zero());
  const auto delay_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
  const auto delay_ms = std::max<int64_t>(1, (delay_ns + 999'999) / 1'000'000);
  ui_->video_timer.start(slint::TimerMode::SingleShot,
                         std::chrono::milliseconds(delay_ms),
                         [this] { ScheduleNextVideoFrame(); });
}

bool GuiApplication::RequestAccountList() {
  ui_->account_refreshed = std::chrono::steady_clock::now();
  constexpr char request[] = R"({"type":"account_request","operation":"list"})";
  return peer_ && PeerSendSignalMessage(peer_, request, sizeof(request) - 1) == 0;
}

void GuiApplication::BindTrustedDeviceCallbacks(bool gallery_window) {
  const auto main = ui_->Window(gallery_window);
  main->on_account_action([this, main](slint::SharedString operation, slint::SharedString first,
                                      slint::SharedString second, slint::SharedString invite) {
    const std::string op(operation.data()), value(first.data());
    if (op == "account_close") {
      enrollment_secret_.clear();
      for (auto window : {ui_->main, ui_->wall}) {
        window->set_enrollment_secret("");
        window->set_enrollment_qr({});
        window->set_account_status("");
      }
      return;
    }
    if (op == "otp_submit") {
      SendControllerOtp(value, second.data(), invite.data());
      return;
    }
    if (op == "otp_cancel") {
      if (auto props = FindRemoteSession(value)) CloseRemoteSession(props);
      return;
    }
    if (op == "access_fixed" || op == "access_random" || op == "access_disabled" ||
        op == "list" || op == "local_settings") {
      try {
        if (op.rfind("access_", 0) == 0) {
          access_password::Set(op.substr(7), value);
          next_password_policy_check_ = {};
        }
        const auto policy = access_password::Read();
        for (auto w : {ui_->main, ui_->wall})
          w->set_password_access_mode(policy.is_null() ? 0 : policy.contains("fixed") ? 2 : 1);
        if (op.rfind("access_", 0) == 0) { main->set_account_status("已保存"); return; }
      } catch (const std::exception& e) { main->set_account_status(UiText(e.what())); return; }
    }
    if (op == "list" || op == "local_settings") {
      try { main->set_account_adb_path(UiText(adb::ConfiguredPath())); }
      catch (const std::exception& e) { main->set_account_status(UiText(e.what())); }
    }
    if (op == "list" || op == "local_settings" || op.rfind("otp_", 0) == 0) {
      try {
        if (op == "otp_generate") {
          if (device_totp_->Enabled()) throw std::runtime_error("已启用 2FA");
          auto member = owned_account_devices_.find(client_id_);
          std::string device = member == owned_account_devices_.end() ? "" : member->second.name;
          if (device.empty()) device = GetHostName();
          if (client_id_[0]) device += " (" + std::string(client_id_) + ")";
          auto secret = DeviceTotp::NewSecret();
          const auto qr = MakeEnrollmentQr(device, secret);
          slint::SharedPixelBuffer<slint::Rgb8Pixel> pixels(qr.width, qr.width);
          for (size_t i = 0; i < qr.pixels.size(); ++i) {
            const auto v = qr.pixels[i];
            pixels.begin()[i] = {v, v, v};
          }
          const slint::Image image(std::move(pixels));
          for (auto w : {ui_->main, ui_->wall}) {
            w->set_enrollment_qr(image);
            w->set_enrollment_device(UiText(device));
          }
          enrollment_secret_ = std::move(secret);
        } else if (op == "otp_enable" || op == "otp_duration") {
          std::string minutes(second.data());
          if (minutes.size() > 6 || minutes.find_first_not_of("0123456789") != minutes.npos)
            throw std::invalid_argument("请输入有效的分钟数");
          const int seconds = (minutes.empty() ? 0 : std::stoi(minutes)) * 60;
          if (op == "otp_duration") {
            if (!device_totp_->ChangeDuration(value, seconds, std::time(nullptr)))
              throw std::runtime_error("验证码无效");
          } else {
            device_totp_->Enable(enrollment_secret_, value, seconds, std::time(nullptr));
            enrollment_secret_.clear();
          }
        } else if (op == "otp_disable") {
          if (!device_totp_->Disable(value, std::time(nullptr))) throw std::runtime_error("验证码无效");
        } else if (op == "otp_revoke") {
          device_totp_->Revoke();
        }
        const auto duration = device_totp_->Duration();
        totp_enabled_ = duration.has_value();
        for (const auto& w : {ui_->main, ui_->wall}) {
          w->set_totp_enabled(totp_enabled_.load());
          w->set_account_minutes(UiText(std::to_string(duration.value_or(0) / 60)));
          if (enrollment_secret_.empty()) w->set_enrollment_qr({});
          w->set_enrollment_secret(UiText(enrollment_secret_));
        }
        if (op != "list") { main->set_account_status(op == "otp_revoke" ? "已撤销限时授权" : op == "otp_duration" ? "已保存授权时长" : ""); return; }
      } catch (const std::exception& e) { main->set_account_status(UiText(e.what())); if (op != "list") return; }
    }
    if (op == "list") {
      main->set_account_status(RequestAccountList() ? "…" : "信令未连接");
      return;
    }
    if (op == "adb_path") {
      try {
        adb::Save(value);
        main->set_account_adb_path(UiText(value));
        main->set_account_status(value.empty() ? "已恢复内置 ADB" : "已保存 ADB 路径");
      } catch (const std::exception& e) { main->set_account_status(UiText(e.what())); }
      return;
    }
    if (op == "connect") {
      if (!owned_account_devices_.count(value) || value == client_id_) return;
      main->set_account_open(false);
      main->set_settings_open(false);
      ConnectTo(value, "", false, true);
      return;
    }
    nlohmann::json message{{"type","account_request"},{"operation",op}};
    if (op == "login" || op == "register") {
      message["username"] = value; message["password"] = second.data();
      message["invite"] = invite.data(); message["name"] = GetHostName();
    } else { message["device"] = value; message["name"] = second.data(); }
    const auto bytes = message.dump();
    main->set_account_status(peer_ && PeerSendSignalMessage(peer_, bytes.data(), bytes.size()) == 0
        ? "…" : "信令未连接");
  });
  main->on_trust_action([this, main](
      slint::SharedString action, slint::SharedString id, slint::SharedString key) {
    const auto message = [this](const char* text) {
      return UiText(localization::Literal(text, localization_language_index_));
    };
    const bool copying = action == "copy";
    const auto set_error = [&](const char* text) {
      if (copying) main->set_trust_copy_error(message(text));
      else main->set_trusted_devices_error(message(text));
    };
    if (copying || action == "open" || action == "close") {
      main->set_trust_copy_error("");
      main->set_trust_copy_notice("");
    }
    if (!copying) {
      main->set_trusted_devices_error("");
      main->set_trusted_devices_notice("");
    }
    if (action == "open" || action == "close") {
      main->set_trust_pairing_input("");
      SyncTrustedDevices();
      return;
    }
    if (!trusted_devices_) {
      set_error("无法读取设备身份或可信列表，请修复后再启用。");
      return;
    }
    if (action == "edit") return;
    try {
      if (copying) {
        const auto text = trusted_devices_->PairingInfo(client_id_, GetHostName());
        if (SDL_SetClipboardText(text.c_str()))
          main->set_trust_copy_notice(message("配对信息已复制。"));
        else set_error("无法访问剪贴板，请重试。");
      } else if (action == "import") {
        const auto input = std::string(main->get_trust_pairing_input());
        if (input.empty()) return;
        const auto device = TrustedDevices::ParsePairingInfo(input);
        if (!device) {
          set_error("配对信息无效，请从控制端重新复制。");
          return;
        }
        // The Add action approves the current input. Import only updates the
        // list; a live connection must still complete its own authentication.
        const bool existing = trusted_devices_->Contains(device->public_key);
        if (existing ? PublishSharedIdentity() : AddTrustedDevice(*device)) {
          main->set_trusted_devices_notice(message(existing
              ? "已在可信列表中" : "已加入可信设备。"));
          main->set_trust_pairing_input("");
        } else set_error("无法更新可信设备，请检查列表容量和存储权限后重试。");
      } else if ((action == "add" && !TrustController(std::string(id), std::string(key))) ||
                 (action == "remove" && !RemoveTrustedDevice(std::string(key)))) {
        set_error("无法更新可信设备，请检查列表容量和存储权限后重试。");
      }
    } catch (const std::exception&) {
      set_error(copying ? "无法复制配对信息，请重试。"
                        : "无法更新可信设备，请检查列表容量和存储权限后重试。");
    }
    SyncTrustedDevices();
  });
}

void GuiApplication::SyncTrustedDevices() {
  if (!ui_->main->get_trusted_devices_open() && !ui_->wall->get_trusted_devices_open()) return;
  std::vector<ui::TrustedDeviceEntry> saved, candidates;
  if (trusted_devices_) {
    for (const auto& device : trusted_devices_->List()) saved.push_back(TrustRow(device));
    for (const auto& id : ConnectedControllers())
      if (const auto device = VerifiedController(id);
          device && !trusted_devices_->Contains(device->public_key))
        candidates.push_back(TrustRow(*device, id));
  }
  std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
    return std::string(a.remote_id) < std::string(b.remote_id);
  });
  std::string signature = trusted_devices_ ? "ready" : "unavailable";
  for (const auto* rows : {&saved, &candidates}) {
    signature += "|";
    for (const auto& device : *rows)
      signature += std::string(device.remote_id) + '\0' + std::string(device.public_key) + '\0' +
          std::string(device.display_name) + '\0' + std::string(device.device_id) + '\0';
  }
  if (signature != ui_->trusted_device_signature) {
    // Tick runs frequently. Hash keys and update Slint only when the rows change.
    for (auto* rows : {&saved, &candidates})
      for (auto& device : *rows)
        device.fingerprint = TrustFingerprint(TrustedDevices::Fingerprint(std::string(device.public_key)));
    ui_->trusted_device_model->set_vector(std::move(saved));
    ui_->trust_candidate_model->set_vector(std::move(candidates));
    ui_->trusted_device_signature = std::move(signature);
    const auto fingerprint = TrustFingerprint(trusted_devices_ ? trusted_devices_->Fingerprint() : "");
    for (auto& window : {ui_->main, ui_->wall}) {
      window->set_trusted_devices(ui_->trusted_device_model);
      window->set_trust_candidates(ui_->trust_candidate_model);
      window->set_device_fingerprint(fingerprint);
    }
  }
  if (!trusted_devices_) {
    for (auto& window : {ui_->main, ui_->wall})
      window->set_trusted_devices_error(UiText(localization::Literal(
          "无法读取设备身份或可信列表，请修复后再启用。", localization_language_index_)));
  }
}

void GuiApplication::SyncIncomingControllers() {
  if (!incoming_controllers_changed_.exchange(false)) return;
  std::vector<ui::ControllerEntry> controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    controllers.reserve(connection_status_.size());
    for (const auto& [id, status] : connection_status_) {
      if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) continue;
      const auto host = connection_host_names_.find(id);
      const std::string name =
          host != connection_host_names_.end() && !host->second.empty()
              ? host->second : id;
      controllers.push_back({UiText(id), UiText(name)});
    }
  }
  // Stable ordering and model identity preserve radio selection, hover and
  // scrolling while the 16 ms UI timer reconciles asynchronous peer events.
  std::sort(controllers.begin(), controllers.end(), [](const auto& a, const auto& b) {
    return std::string(a.remote_id) < std::string(b.remote_id);
  });
  std::vector<std::string> ids;
  ids.reserve(controllers.size());
  for (const auto& controller : controllers) ids.emplace_back(controller.remote_id);
  if (ids != ui_->controller_ids) ui_->main->set_confirming_disconnect(false);
  if (ids.empty()) ui_->main->set_controller_panel_open(false);
  ui_->controller_ids = std::move(ids);
  ui::UpdateModelRows(*ui_->controller_model, std::move(controllers));
  const int selected = server_window_state::ReconcileSelectedController(
      ui_->controller_ids, &selected_server_remote_id_);
  ui_->main->set_selected_controller(selected);
}

void GuiApplication::CancelFileTransfer(uint32_t file_id) {
  using Status = RemoteSession::FileTransferStatus;
  const auto found = ui_->transfer_notifications.find(file_id);
  if (found == ui_->transfer_notifications.end()) return;
  auto& info = found->second.info;
  if (info.receiving || (info.status != Status::Queued && info.status != Status::Sending))
    return;
  // DeskHub tasks waiting for a concurrency slot have no sender yet.
  for (auto& operation : ui_->batch_operations) {
    if (operation.file_id == file_id &&
        operation.state == SlintUi::BatchOperation::State::Queued) {
      operation.state = SlintUi::BatchOperation::State::Finished;
      info.status = Status::Cancelled;
      info.rate_bps = 0;
      return;
    }
  }
  if (transfers_.CancelSend(file_id)) {
    info.status = Status::Cancelling;
    info.rate_bps = 0;
  }
}

std::string GuiApplication::SessionDisplayName(const std::string& remote) {
  Thumbnail::RecentConnection device{};
  device.remote_id = remote;
  if (const auto props = FindRemoteSession(remote)) {
    device.remote_id = props->DeviceRecordId();
    std::lock_guard lock(props->remote_version_mutex_);
    device.remote_host_name = props->remote_host_name_;
  } else {
    std::shared_lock lock(connection_status_mutex_);
    if (const auto host = connection_host_names_.find(remote);
        host != connection_host_names_.end())
      device.remote_host_name = host->second;
  }
  if (device.remote_host_name.empty() || device.remote_host_name == "unknown") {
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id == device.remote_id) {
        device.remote_host_name = recent.remote_host_name;
        break;
      }
    }
  }
  const auto name = settings_.RecentConnectionDisplayName(device);
  // Keep transport IDs out of the header while peer information is arriving.
  return name == device.remote_id ? std::string{} : name;
}

void GuiApplication::OpenFileManager(const std::string& remote) {
  if (!transfers_.OpenBrowser(remote)) return;
  if (!transfers_.BrowserSupported(remote)) {
    // Host information from older clients omits the capability. Use their
    // existing file protocol and picker directly, without a directory RPC.
    const auto generation = transfers_.browser().Generation(remote);
    OpenFileDialog(std::string(localization::select_file[localization_language_index_]),
        [this, remote, generation](std::string path) {
          if (path.empty() || !transfers_.BrowserConnected(remote) ||
              transfers_.browser().Generation(remote) != generation) return;
          const auto props = FindRemoteSession(remote);
          transfers_.ProcessSelectedFile(path, props,
              props ? props->file_label_ : file_label_, remote);
        });
    return;
  }
  auto& browser = ui_->file_browsers[remote];
  if (browser && !browser->Tick()) browser.reset();
  if (!browser) {
    const bool controller = static_cast<bool>(FindRemoteSession(remote));
    browser = std::make_unique<FileBrowserWindow>(transfers_, remote, controller,
        localization_language_index_);
  }
  browser->SetPeerName(SessionDisplayName(remote));
  browser->Show();
  SyncFileTransferNotifications();
}

void GuiApplication::SyncClipboardFileNotification() {
  using Status = file_transfer::ReceiveStatus;
  const auto snapshot = clipboard_.FileReceiveSnapshot();
  const auto hide = [this] {
    if (ui_->clipboard_notification) (*ui_->clipboard_notification)->hide();
    ui_->clipboard_notification.reset();
    ui_->clipboard_notification_id = 0;
    ui_->clipboard_notification_display = 0;
  };
  if (!snapshot) { hide(); return; }
  const auto& progress = snapshot->transfer;
  const bool active = progress.status == Status::Receiving;
  const bool completed = progress.status == Status::Completed;
  const bool failed = progress.status == Status::Failed;
  using OfferError = Clipboard::FileOfferError;
  const bool unavailable = snapshot->offer_error != OfferError::NoError;
  const auto now = std::chrono::steady_clock::now();
  if (!active && now - snapshot->updated >= 5s) {
    clipboard_.DismissFileReceive(snapshot->id); hide(); return;
  }
  if (ui_->clipboard_notification_id != snapshot->id) {
    hide();
    // Avoid flashing a progress window for tiny selections; they go straight
    // to the short completion confirmation on the receiving computer.
    if (active && now - snapshot->started < 250ms) return;
    ui_->clipboard_notification.emplace(ui::ClipboardFileNotification::create());
    ui_->clipboard_notification_id = snapshot->id;
    auto& component = *ui_->clipboard_notification;
    RegisterFontAwesome(component->window());
    const auto action = [this, id = snapshot->id] {
      const auto current = clipboard_.FileReceiveSnapshot();
      if (!current || current->id != id) return;
      clipboard_.DismissFileReceive(id);
    };
    component->on_action_requested(action);
    component->on_cancel_requested([this, id = snapshot->id] { clipboard_.CancelFileReceive(id); });
    component->window().on_close_requested([action] {
      action(); return slint::CloseRequestResponse::KeepWindowShown;
    });
    if (CanUseGlobalPointerPosition()) {
      float x = 0, y = 0;
      SDL_GetGlobalMouseState(&x, &y);
      const SDL_Point point{static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
      ui_->clipboard_notification_display = SDL_GetDisplayForPoint(&point);
    }
  }
  auto& component = *ui_->clipboard_notification;
  const auto text = [this](const char* key) {
    return UiText(localization::Literal(key, localization_language_index_));
  };
  component->set_unavailable(unavailable);
  component->set_heading(text(unavailable ? "文件粘贴暂不可用"
                                     : active ? "正在接收剪贴板文件" : completed ? "剪贴板文件接收完成"
                                     : failed ? "剪贴板文件接收失败" : "已取消文件接收"));
  component->set_detail(UiText(progress.name));
  auto count = localization::Literal("{0} / {1} 个文件", localization_language_index_);
  for (const auto& [key, value] : {std::pair{"{0}", std::to_string(progress.completed_files)},
                                  std::pair{"{1}", std::to_string(progress.files)}})
    if (const auto pos = count.find(key); pos != std::string::npos) count.replace(pos, 3, value);
  component->set_summary(UiText(count + " · " + FormatFileSize(progress.received) +
                                " / " + FormatFileSize(progress.total)));
  if (unavailable) {
    const bool fuse_error = snapshot->offer_error == OfferError::UnavailableRuntime ||
                           snapshot->offer_error == OfferError::MountFailed;
    component->set_detail(fuse_error ? text("请检查 FUSE 安装和挂载权限。")
                                    : text("剪贴板文件接收失败"));
    component->set_summary(text("可使用文件传输窗口发送文件。"));
  }
  const float fraction = completed ? 1.0f : progress.total
      ? static_cast<float>(static_cast<double>(progress.received) / progress.total)
      : progress.files ? static_cast<float>(progress.completed_files) / progress.files : 0.0f;
  component->set_progress(std::clamp(fraction, 0.0f, 1.0f));
  component->set_active(active); component->set_completed(completed); component->set_failed(failed);
  component->set_action_label(text("关闭"));
  component->set_cancel_label(UiText(localization::cancel[localization_language_index_]));
  SDL_Rect bounds{};
  if (!SDL_GetDisplayUsableBounds(ui_->clipboard_notification_display, &bounds)) {
    ui_->clipboard_notification_display = SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayUsableBounds(ui_->clipboard_notification_display, &bounds)) return;
  }
#if defined(__APPLE__)
  const float scale = 1;
#else
  const float scale = std::max(0.01f, SDL_GetDisplayContentScale(ui_->clipboard_notification_display));
#endif
  auto& window = component->window();
  const float width = std::min(344.0f, std::max(1.0f, bounds.w / scale - 32));
  const float window_scale = std::max(0.01f, window.scale_factor());
  const auto size = window.size();
  if (std::abs(size.width / window_scale - width) > 0.5f ||
      std::abs(size.height / window_scale - 112) > 0.5f)
    window.set_size(slint::LogicalSize({width, 112}));
  if (CanUseGlobalPointerPosition()) {
    const float x = bounds.x / scale + std::max(0.0f, bounds.w / scale - width - 16);
    const float y = bounds.y / scale + std::max(0.0f, bounds.h / scale - 128);
#if defined(__APPLE__)
    const auto position = window.position();
    if (std::abs(position.x / window_scale - x) > 0.5f ||
        std::abs(position.y / window_scale - y) > 0.5f)
      window.set_position(slint::LogicalPosition({x, y}));
#else
    const slint::PhysicalPosition target({static_cast<int32_t>(std::lround(x * scale)),
                                         static_cast<int32_t>(std::lround(y * scale))});
    const auto position = window.position();
    if (position.x != target.x || position.y != target.y) window.set_position(target);
#endif
  }
  if (window.is_visible() || !NativeWindowReady(window)) return;
#if _WIN32
  const auto configure = [&] {
    if (const HWND hwnd = window.win32_hwnd()) {
      SetWindowLongPtr(hwnd, GWL_EXSTYLE,
          (GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) & ~WS_EX_APPWINDOW);
      SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
          SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
  };
  configure();
#endif
#if defined(__APPLE__)
  ShowFileTransferNotification(window.appkit_view(), [&window] { window.show(); });
#else
  component->show();
#endif
#if _WIN32
  configure();
#endif
}

void GuiApplication::SyncFileTransferNotifications() {
  using Status = RemoteSession::FileTransferStatus;
  using namespace transfer_notification;
  std::map<uint32_t, RemoteSession::FileTransferInfo> files;
  const auto collect = [&](FileTransferState& state) {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    for (const auto& info : state.file_transfer_list_)
      if (!info.receiving) files.emplace(info.file_id, info);
  };
  collect(transfers_.global_state());
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (props) collect(props->file_transfer_);
    }
  }
  // DeskHub reserves each recipient's notification before a transfer slot is
  // available. Keep its queued window (and dismissal) alive until dispatched.
  std::set<uint32_t> pending_files;
  for (const auto& operation : ui_->batch_operations)
    if (operation.file_id &&
        operation.state != SlintUi::BatchOperation::State::Finished)
      pending_files.insert(operation.file_id);
  // Retain the last progress independently of session lifetime. Results stay
  // visible until dismissed or presented in the browser, even after disconnect.
  for (const auto& [id, info] : files)
    ui_->transfer_notifications[id].info = info;
  std::erase_if(ui_->transfer_notifications, [&](auto& item) {
    // Progress belongs to the sender. Remove any cached receive popup as well,
    // regardless of window visibility, peer version or final transfer status.
    if (item.second.info.receiving) {
      if (item.second.window) (*item.second.window)->hide();
      return true;
    }
    if ((!item.second.presentation.dismissed && !item.second.presentation.result_seen) || files.count(item.first) ||
        pending_files.count(item.first)) return false;
    if (item.second.window) (*item.second.window)->hide();
    return true;
  });
  if (ui_->transfer_notifications.empty()) {
    ui_->transfer_display = 0;
    return;
  }
  if (!ui_->transfer_display) {
    const auto* view = FindStreamView(ui_->transfer_notifications.begin()->second.info.remote_id);
    const auto& anchor = view && view->Visible()
        ? view->window->window()
        : ui_->gallery_shown ? ui_->wall->window() : ui_->main->window();
    ui_->transfer_display = DisplayForSlintWindow(anchor);
  }
  SDL_Rect bounds{};
  if (!SDL_GetDisplayUsableBounds(ui_->transfer_display, &bounds)) {
    ui_->transfer_display = SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayUsableBounds(ui_->transfer_display, &bounds)) return;
  }
#if defined(__APPLE__)
  const float desktop_scale = 1;
#else
  const float desktop_scale = std::max(0.01f, SDL_GetDisplayContentScale(ui_->transfer_display));
#endif
  const float screen_x = bounds.x / desktop_scale;
  const float screen_y = bounds.y / desktop_scale;
  const float screen_width = bounds.w / desktop_scale;
  const bool clipboard_visible = ui_->clipboard_notification &&
      (*ui_->clipboard_notification)->window().is_visible() &&
      ui_->clipboard_notification_display == ui_->transfer_display;
  const float screen_height = bounds.h / desktop_scale - (clipboard_visible ? 122.0f : 0.0f);
  const auto layout = Fit(screen_width, screen_height);
  size_t slot = 0;
  for (auto& transfer : ui_->transfer_notifications) {
    const auto& id = transfer.first;
    auto& notification = transfer.second;
    auto& info = notification.info;
    if (!files.count(id) && !pending_files.count(id) && info.status != Status::Completed &&
        info.status != Status::Failed && info.status != Status::Cancelled) {
      info.status = Status::Failed;
      info.rate_bps = 0;
    }
    const bool completed = info.status == Status::Completed;
    const bool failed = info.status == Status::Failed;
    const auto browser = ui_->file_browsers.find(info.remote_id);
    const bool in_browser = browser != ui_->file_browsers.end() && browser->second->PresentsTransfers();
    const bool result_presented = in_browser && browser->second->PresentsResult(id, info.status);
    if (!notification.presentation.ShowNotification(in_browser, result_presented,
            completed || failed || info.status == Status::Cancelled) ||
        slot >= layout.capacity()) {
      if (notification.window) {
        (*notification.window)->hide();
        notification.window.reset();
      }
      continue;
    }
    const bool created = !notification.window;
    if (created) {
      notification.window.emplace(ui::FileTransferNotification::create());
      RegisterFontAwesome((*notification.window)->window());
      const auto dismiss = [this, id] {
        const auto found = ui_->transfer_notifications.find(id);
        if (found == ui_->transfer_notifications.end()) return;
        found->second.presentation.dismissed = true;
        if (found->second.window) (*found->second.window)->hide();
      };
      (*notification.window)->on_dismissed(dismiss);
      (*notification.window)->on_cancel_requested([this, id] { CancelFileTransfer(id); });
      (*notification.window)->window().on_close_requested([dismiss] {
        dismiss();
        return slint::CloseRequestResponse::KeepWindowShown;
      });
    }
    auto& component = *notification.window;
    ui::FileTransferEntry entry;
    entry.name = UiText(info.file_name);
    switch (info.status) {
      case Status::Queued: entry.status = UiText(localization::queued[localization_language_index_]); break;
      case Status::Sending: entry.status = UiText(localization::sending[localization_language_index_]); break;
      case Status::Receiving: entry.status = UiText(localization::receiving[localization_language_index_]); break;
      case Status::Completed: entry.status = UiText(localization::completed[localization_language_index_]); break;
      case Status::Failed: entry.status = UiText(localization::failed[localization_language_index_]); break;
      case Status::Cancelling: entry.status = UiText(localization::cancelling[localization_language_index_]); break;
      case Status::Cancelled: entry.status = UiText(localization::cancelled[localization_language_index_]); break;
    }
    entry.progress = completed ? 1.0f : info.file_size == 0 ? 0.0f
        : std::clamp(static_cast<float>(info.sent_bytes) / info.file_size, 0.0f, 1.0f);
    entry.speed = UiText(FormatTransferRate(info.rate_bps));
    entry.size = UiText(FormatFileSize(info.sent_bytes) + " / " + FormatFileSize(info.file_size));
    component->set_entry(entry);
    auto display_id = info.remote_id;
    std::erase_if(display_id, [](unsigned char c) { return c < '0' || c > '9'; });
    component->set_remote_id(UiText(display_id));
    component->set_heading(UiText(localization::file_sending_progress[localization_language_index_]));
    component->set_transferring(info.status == Status::Sending);
    component->set_completed(completed);
    component->set_failed(failed);
    component->set_cancelled(info.status == Status::Cancelled || info.status == Status::Cancelling);
    component->set_can_cancel(info.status == Status::Queued || info.status == Status::Sending);
    component->set_cancel_text(UiText(localization::cancel[localization_language_index_]));
    auto& window = component->window();
    const auto size = window.size();
    const float scale = std::max(window.scale_factor(), 0.01f);
    if (created || std::abs(size.width / scale - layout.width) > 0.5f ||
        std::abs(size.height / scale - layout.height) > 0.5f) {
      window.set_size(slint::LogicalSize({layout.width, layout.height}));
    }
    const auto position = Place(layout, screen_x, screen_y, screen_width, screen_height, slot++);
    if (CanUseGlobalPointerPosition()) {
      const auto current = window.position();
#if defined(__APPLE__)
      if (created || std::abs(current.x / scale - position.x) > 0.5f ||
          std::abs(current.y / scale - position.y) > 0.5f)
        window.set_position(slint::LogicalPosition({position.x, position.y}));
#else
      const auto x = static_cast<int32_t>(std::lround(position.x * desktop_scale));
      const auto y = static_cast<int32_t>(std::lround(position.y * desktop_scale));
      if (created || current.x != x || current.y != y)
        window.set_position(slint::PhysicalPosition({x, y}));
#endif
    }
    if (!window.is_visible()) {
      // Wait until native placement and focus restoration can be synchronous.
      if (!NativeWindowReady(window)) continue;
#if _WIN32
      // Tool windows stay out of Alt-Tab and must not interrupt remote input.
      const auto configure = [&] {
        const HWND hwnd = window.win32_hwnd();
        if (!hwnd) return;
        SetWindowLongPtr(hwnd, GWL_EXSTYLE,
            (GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) & ~WS_EX_APPWINDOW);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
      };
      configure();
#endif
#if defined(__APPLE__)
      ShowFileTransferNotification(window.appkit_view(), [&window] { window.show(); });
#else
      component->show();
#endif
#if _WIN32
      configure();
#endif
    }
  }
  if (slot == 0) ui_->transfer_display = 0;
}

bool GuiApplication::ValidateSelfHostedSettingsFromUi(bool gallery_window) {
  auto& main = ui_->Window(gallery_window);
  const auto input = main->get_server_host().empty() ? config_center_->GetDefaultServerHost() : std::string(main->get_server_host());
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(input.data(), input.size(), &address) != 0) {
    main->set_self_host_settings_error(UiText(
        localization::self_hosted_address_invalid[localization_language_index_]));
    return false;
  }
  const auto port = address.port ? std::optional<int>(address.port) : ParsePort(main->get_server_port().empty() ? main->get_default_port() : main->get_server_port());
  if (!port) {
    main->set_self_host_settings_error(UiText(
        localization::self_hosted_port_invalid[localization_language_index_]));
    return false;
  }
  main->set_server_host(UiText(std::string(address.host) + address.target));
  main->set_server_port(UiText(std::to_string(*port)));
  main->set_self_host_settings_error("");
  return true;
}

bool GuiApplication::SaveSettingsFromUi(bool gallery_window) {
#if _WIN32
  if (ui_->Window(gallery_window)->get_receive_folder_pending()) return false;
#endif
  const auto previous_server = GetSignalServerSettings(*config_center_);
  const bool saved = PersistSettingsFromUi(gallery_window);
  const bool server_changed = previous_server != GetSignalServerSettings(*config_center_);
  // Individual settings are committed separately. Even if a later setter
  // fails, the saved endpoint and preview preference already apply.
  if (saved || server_changed) ApplySettingsFromConfig(server_changed);
  else settings_.ApplyPreviewPreference();
  if (saved) {
    ResetSettingsUi(gallery_window);
    ui_->gallery_synced = {};
  }
  return saved;
}

void GuiApplication::StopIdConnections() {
  // Never close or recreate the LAN manager, its sessions, or the local host
  // IPC proxy. The Windows SYSTEM process closes its own network peer.
  if (!managed_host_frontend_) CloseConnectionPeer();
  else announcements_.Reset();
#ifdef _WIN32
  local_reconnect_deadline_ = 0;
  local_reconnect_on_attach_ = false;
#endif
  pending_reconnects_.clear();
  {
    std::lock_guard lock(pending_presence_probe_mutex_);
    pending_presence_probe_ = pending_presence_result_ready_ = pending_presence_online_ = false;
    pending_presence_remote_id_.clear();
    pending_presence_password_.clear();
    pending_presence_remember_password_ = false;
  }
  {
    std::lock_guard lock(password_change_mutex_);
    // The ID password journal remains on disk for recovery when ID is restored.
    password_change_pending_ = password_change_result_ready_ = false;
    credential_recovery_in_progress_ = credential_recovery_attempt_pending_ = false;
    credential_recovery_action_ = CredentialRecoveryAction::Idle;
    pending_password_change_request_id_.clear();
    pending_local_password_.clear();
  }
  if (connection_dialog_target_.rfind("lan/", 0) != 0) {
    connection_dialog_target_.clear();
    show_connection_status_window_ = false;
  }
  RetryFailedIdPeerCloses();
  // The unattended host owns incoming controllers only.
  if (!ui_) return;
  std::vector<std::string> viewers;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_)
      if (!session->lan_session_) viewers.push_back(id);
  }
  for (const auto& id : viewers) DisconnectSession(id);
}

bool GuiApplication::CanChangeIpOnlyPolicy() const {
#if defined(__OHOS__)
  return false;
#elif defined(_WIN32)
  if (managed_host_frontend_)
    return local_host_ && local_host_->Connected() && host_ip_policy_.Ready();
  // A separate persistent installation cannot be controlled from a portable
  // or alternate frontend. Do not claim that a per-user switch stopped it.
  bool enabled = false;
  return QueryUnattendedEnabled(enabled) && !enabled &&
      !SharedHostIdentity::Configured() && !IsSharedIdentityServiceConfigured();
#elif defined(__linux__)
  return !HeadlessConsole::Instance().active() && !std::getenv("CROSSDESK_HEADLESS_ACTIVE");
#else
  return true;
#endif
}

bool GuiApplication::SaveIpOnlyPolicy(bool only) {
  if (only == config_center_->IsIpDirectOnly()) return true;
  if (!CanChangeIpOnlyPolicy()) return false;
#ifdef _WIN32
  if (managed_host_frontend_) {
    const auto request = host_ip_policy_.Begin(only);
    if (!request) return false;
    if (!SendLocalHostCommand({{"op", "ip_policy"}, {"request", *request}, {"only", only}})) {
      host_ip_policy_.Reject(*request);
      return false;
    }
    host_ip_policy_deadline_ = GetTickCount64() + 15000;
    return true;
  }
#endif
  if (config_center_->SetIpDirectOnly(only) != 0) return false;
  if (only) StopIdConnections();
  return true;
}

void GuiApplication::SyncIpOnlyPolicyUi() {
  const bool id_blocked = !IdConnectionsAllowed();
  bool confirmed_only = IdConnectionsStopped();
  bool cleanup_failed = IdPeerCleanupFailed();
  bool host_unconfirmed = false;
#ifdef _WIN32
  if (managed_host_frontend_) {
    const bool attached = local_host_ && local_host_->Connected();
    confirmed_only &= attached && host_ip_policy_.ConfirmedOnly();
    host_unconfirmed = id_blocked && (!attached || !host_ip_policy_.HasReport());
    cleanup_failed |= attached && local_host_status_.values.value("ip_cleanup_failed", false);
  } else if (id_blocked) {
    // The existence of an independently configured host is not evidence it
    // applied this profile's policy (e.g. when launching a portable copy).
    const auto now = GetTickCount64();
    if (now >= next_ip_only_conflict_check_) {
      ip_only_conflict_ = !CanChangeIpOnlyPolicy();
      next_ip_only_conflict_check_ = now + 2000;
    }
    host_unconfirmed = ip_only_conflict_;
    confirmed_only &= !host_unconfirmed;
  }
#endif
  auto& main = ui_->main;
  if (main->get_id_connections_blocked() != id_blocked) {
    main->set_id_connections_blocked(id_blocked);
    main->invoke_set_connection_mode(id_blocked || config_center_->GetConnectionMode() ==
                                                    ConfigCenter::CONNECTION_MODE::DIRECT_IP);
  }
  ui_->wall->set_id_connections_blocked(id_blocked);
  for (const auto& window : {ui_->main, ui_->wall}) {
    const bool saved = config_center_->IsIpDirectOnly();
    if (saved != window->get_ip_only_saved()) {
      // A reply can arrive after settings were reopened or in the other
      // window. Never turn a stale draft into an implicit restore-ID action.
      window->set_ip_only_saved(saved);
      window->set_ip_only_draft(saved);
    }
#ifdef _WIN32
    if (managed_host_frontend_)
      window->set_can_change_ip_only(CanChangeIpOnlyPolicy());
#endif
    window->set_ip_only_status(id_blocked ? UiText((cleanup_failed
        ? localization::ip_only_apply_failed : confirmed_only
        ? localization::ip_only_active : host_unconfirmed
        ? localization::ip_only_host_unconfirmed : localization::ip_only_applying)
            [localization_language_index_]) : slint::SharedString{});
  }
}

bool GuiApplication::PersistSettingsFromUi(bool gallery_window) {
#ifdef _WIN32
  // A later setter can fail after earlier values were persisted. Reconcile
  // with the host on the next status even when no config request was sent.
  if (managed_host_frontend_)
    local_host_status_.config_dirty = local_host_status_.identity_dirty = true;
#endif
  const bool previous_ip_enabled = config_center_->IsIpDirectEnabled();
  const auto previous_connection_mode = config_center_->GetConnectionMode();
  auto& main = ui_->Window(gallery_window);
  main->set_settings_save_error("");
  const bool ip_only = main->get_ip_only_draft();
  const bool saved_ip_only = config_center_->IsIpDirectOnly();
  const bool change_ip_only = ip_only != saved_ip_only;
  if (change_ip_only && !CanChangeIpOnlyPolicy()) {
    main->set_settings_save_error(UiText(localization::ip_only_unavailable[localization_language_index_]));
    return false;
  }
  if (ip_only && !main->get_ip_direct_enabled_draft()) {
    main->set_settings_save_error(UiText(localization::ip_only_requires_ip[localization_language_index_]));
    return false;
  }
  if (change_ip_only && ((saved_ip_only && !main->get_ip_direct_enabled_draft()) ||
                        main->get_autostart_enabled() != config_center_->IsEnableAutostart())) {
    main->set_settings_save_error(UiText(localization::ip_only_save_separately[localization_language_index_]));
    return false;
  }
  if (main->get_trusted_devices_only() && !trusted_devices_) {
    main->set_settings_save_error(UiText(localization::Literal(
        "无法读取设备身份或可信列表，请修复后再启用。", localization_language_index_)));
    return false;
  }
  const bool has_endpoint = main->get_self_hosted_enabled();
  if (has_endpoint && !ValidateSelfHostedSettingsFromUi(gallery_window)) {
    main->set_settings_tab(0);
    main->set_self_host_settings_open(true);
    return false;
  }
  if (change_ip_only && (main->get_self_hosted_enabled() != config_center_->IsSelfHosted() ||
      (has_endpoint && (std::string(main->get_server_host()) != config_center_->GetSignalServerHost() ||
                       *ParsePort(main->get_server_port()) != config_center_->GetSignalServerPort())))) {
    main->set_settings_save_error(UiText(localization::ip_only_save_separately[localization_language_index_]));
    return false;
  }
  const auto wall_settings = gallery::StreamSettings::FromIndices(
      main->get_gallery_resolution_draft(), main->get_gallery_frame_rate_draft(),
      main->get_gallery_bandwidth_draft());
  const bool wall_changed = wall_settings &&
      (wall_settings->resolution != ui_->gallery.stream_settings.resolution ||
       wall_settings->frame_rate != ui_->gallery.stream_settings.frame_rate ||
       wall_settings->bandwidth_mbps != ui_->gallery.stream_settings.bandwidth_mbps);
  const auto shared_wall_path = std::filesystem::path(cache_path_) / "deskhub.json";
  gallery::Workspace previous_wall;
  const bool wall_readable = !wall_changed || previous_wall.Load(shared_wall_path);
  auto updated_wall = previous_wall;
  if (wall_settings) updated_wall.stream_settings = *wall_settings;
  // Persist the draft first, but leave live sessions unchanged until the
  // common save succeeds. Restore the previous wall file if it fails.
  if (!wall_settings || (wall_changed && (!wall_readable || !updated_wall.Save(shared_wall_path)))) {
    main->set_gallery_settings_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    main->set_settings_tab(1);
    return false;
  }
  if ((has_endpoint && config_center_->SetServerEndpoint(
          std::string(main->get_server_host()), *ParsePort(main->get_server_port())) != 0) ||
      config_center_->SetSelfHosted(main->get_self_hosted_enabled()) != 0) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after common save failure");
    main->set_self_host_settings_error(UiText(
        localization::self_hosted_save_failed[localization_language_index_]));
    main->set_settings_tab(0);
    main->set_self_host_settings_open(true);
    return false;
  }
  if (config_center_->SetIpDirectEnabled(main->get_ip_direct_enabled_draft()) != 0) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after IP direct save failure");
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存 IP 连接设置，请重试。", localization_language_index_)));
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (config_center_->SetLockOnDisconnect(main->get_lock_on_disconnect_enabled()) != 0) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after lock preference save failure");
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存断开后锁屏设置，请重试。", localization_language_index_)));
    return false;
  }
#endif
  if (config_center_->SetPrivacyLocalUnlock(main->get_privacy_local_unlock_allowed()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存隐私屏解锁设置，请重试。", localization_language_index_)));
    return false;
  }
#ifdef __APPLE__
  if (config_center_->SetAutoVirtualDisplay(main->get_auto_virtual_display()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
#endif
  if (main->get_swap_macos_ctrl_cmd_edited() &&
      config_center_->SetSwapMacosCtrlCmd(main->get_swap_macos_ctrl_cmd()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  SyncMacosModifierSwapSetting();
  const int mode_index = main->get_privacy_mode_index();
  const auto& modes = kPrivacyScreenModes;
  if (main->get_privacy_setting_available() &&
      (mode_index < 0 || mode_index >= static_cast<int>(std::size(modes)) ||
       config_center_->SetPrivacyScreenMode(modes[mode_index]) != 0)) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetDesktopRealtimeRateControl(main->get_desktop_realtime_rate_control()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetPauseVideoWhenMinimized(main->get_pause_video_when_minimized()) != 0) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after video pause preference save failure");
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  try {
    const bool listen_all = main->get_lan_listen_all_draft();
    if (LanAvailable() && main->get_ip_direct_enabled_draft()) {
      lan_->SetListenAll(listen_all);
    } else if (lan_) {
      // Persist the preference without rebinding a disabled/stopping listener.
      if (listen_all != lan_->identity().listen_all())
        lan_->identity().SaveListenerMode(listen_all, {});
    } else if (listen_all != main->get_lan_listen_all()) {
      // Do not open/create an inactive identity when this preference is unchanged.
      lan::Identity identity(path_manager_->GetConfigPath() / "lan");
      identity.Load();
      if (listen_all != identity.listen_all())
        identity.SaveListenerMode(listen_all, {});
    }
  } catch (const std::exception& error) {
    if (config_center_->IsIpDirectEnabled() != previous_ip_enabled &&
        (config_center_->SetIpDirectEnabled(previous_ip_enabled) != 0 ||
         config_center_->SetConnectionMode(previous_connection_mode) != 0))
      LOG_ERROR("Failed to restore IP availability after listener settings failure");
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after listener settings failure");
    main->set_settings_tab(0);
    main->set_settings_save_error(
        main->global<ui::LanStrings>().invoke_error_message(UiText(error.what())));
    return false;
  }
  language_button_value_ =
      std::clamp(main->get_language_index(), 0, localization::kSystemLanguage);
  video_encode_format_button_value_ = std::clamp(
      main->get_codec_index(), 0, static_cast<int>(ConfigCenter::VIDEO_ENCODE_FORMAT::AV1));
  enable_self_hosted_ = main->get_self_hosted_enabled();
#if !defined(__OHOS__)
  enable_autostart_ = main->get_autostart_enabled();
#endif
  enable_daemon_ = main->get_daemon_enabled();

  localization_language_ =
      static_cast<ConfigCenter::LANGUAGE>(language_button_value_);
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  config_center_->SetLanguage(localization_language_);
  SyncPrivacyScreenSettings();
  if (config_center_->SetVideoEncodeFormat(static_cast<ConfigCenter::VIDEO_ENCODE_FORMAT>(
          video_encode_format_button_value_)) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  config_center_->SetForceRelay(main->get_force_relay_enabled());
  main->set_force_relay_enabled(config_center_->IsForceRelay());
#if !defined(__OHOS__)
  bool identity_ready = true;
#ifdef _WIN32
  identity_ready = !enable_autostart_ || PrepareSharedGuiIdentity(false);
#endif
  if (!identity_ready || config_center_->SetAutostart(enable_autostart_) != 0) {
    enable_autostart_ = config_center_->IsEnableAutostart();
    main->set_autostart_enabled(enable_autostart_);
    main->set_settings_save_error(UiText(
#ifdef _WIN32
        localization::Literal("无法配置无人值守服务，请检查管理员权限和安装文件。", localization_language_index_)));
#else
        localization::Literal("保存失败，请重试", localization_language_index_)));
#endif
    return false;
  }
#endif
  if (config_center_->SetDaemon(enable_daemon_) != 0) {
    enable_daemon_ = config_center_->IsEnableDaemon();
    main->set_daemon_enabled(enable_daemon_);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetSaveRemotePreviews(main->get_save_remote_previews()) != 0) {
    LOG_ERROR("Failed to save remote preview preference");
  }
  reload_recent_connections_ = true;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (main->get_mute_local_audio_available() &&
      config_center_->SetMuteLocalAudio(main->get_mute_local_audio()) != 0) {
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetPrivacyScreen(main->get_privacy_on_connect_enabled()) !=
      0) {
    main->set_privacy_on_connect_enabled(
        config_center_->IsEnablePrivacyScreen());
  }
#endif

  const std::string path(main->get_file_save_path());
  std::memset(file_transfer_save_path_buf_, 0,
              sizeof(file_transfer_save_path_buf_));
  std::strncpy(file_transfer_save_path_buf_, path.c_str(),
               sizeof(file_transfer_save_path_buf_) - 1);
  config_center_->SetFileTransferSavePath(path);

  if (wall_changed) {
    ui_->gallery.stream_settings = *wall_settings;
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_)
      if (props && !props->closing_ && props->wall_managed_)
        props->preview_needs_sync_ = true;
    ui_->gallery_synced = {};
  }
  if (config_center_->SetTrustedDevicesOnly(main->get_trusted_devices_only()) != 0) {
    main->set_settings_save_error(UiText(localization::Literal(
        "无法保存可信设备设置，请重试。", localization_language_index_)));
    return false;
  }
  TickControllerTrust();
  if (!PublishSharedIdentity(true)) {
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (change_ip_only && !SaveIpOnlyPolicy(ip_only)) {
    main->set_settings_save_error(UiText(localization::ip_only_save_failed[localization_language_index_]));
    return false;
  }
  return true;
}

void GuiApplication::LoadHistoryWorkspace() {
  ui_->gallery = {};
  ui_->gallery_path = settings_.HistoryDirectory() / "deskhub.json";
  if (!ui_->gallery.Load(ui_->gallery_path))
    LOG_WARN("Could not load DeskHub workspace; original file retained");
  gallery::Workspace shared;
  if (shared.Load(std::filesystem::path(cache_path_) / "deskhub.json"))
    ui_->gallery.stream_settings = shared.stream_settings;
}

void GuiApplication::ApplySettingsFromConfig(bool reconnect) {
  const bool changed_history = settings_.SelectHistoryServer();
  settings_.ApplyPreviewPreference();
  if (changed_history) {
    if (ui_) ReleaseControl();
    CloseAllRemoteSessions();
    ReloadRecentConnections();
    device_presence_cache_.SetSignalConnected(false);
    gallery_presence_ids_.clear();
    {
      std::lock_guard lock(pending_presence_probe_mutex_);
      pending_presence_probe_ = false;
      pending_presence_result_ready_ = false;
      pending_presence_remote_id_.clear();
      pending_presence_password_.clear();
      pending_presence_remember_password_ = false;
    }
    connection_dialog_target_.clear();
    show_connection_status_window_ = false;
    if (ui_) {
      {
        std::lock_guard lock(account_mutex_);
        pending_account_result_.reset();
      }
      owned_account_devices_.clear();
      account_only_endpoint_.clear();
      password_join_server_ = false;
      ui_->saved_account_binding.clear();
      for (auto window : {ui_->main, ui_->wall}) {
        window->set_account_devices(std::make_shared<slint::VectorModel<ui::AccountDevice>>());
        window->set_account_name("");
        window->set_account_status("");
      }
      ui_->recent_group_filter.reset();
      ui_->recent_preview_images.clear();
      ui_->recent_model_signature.clear();
      ui_->recent_model->set_vector({});
      ui_->gallery_previews.clear();
      ui_->gallery_pending_previews.clear();
      ui_->gallery_ids.clear();
      ui_->gallery_focus.clear();
      ui_->gallery_auth_id.clear();
      ui_->gallery_requested_auth.clear();
      ui_->batch_operations.clear();
      ui_->gallery_hidden_active_ids.clear();
      ui_->gallery_recent_model->set_vector({});
      ui_->gallery_network_model->set_vector({});
      ui_->gallery_model->set_vector({});
      ui_->gallery_selected_model->set_vector({});
      ui_->wall->set_gallery_group_index(0);
      ui_->wall->invoke_reset_gallery_transient();
      for (const auto& window : {ui_->main, ui_->wall})
        window->invoke_reset_history_view();
      LoadHistoryWorkspace();
      ui_->gallery_synced = {};
      SyncMainWindow();
    }
  }
  language_button_value_ = static_cast<int>(config_center_->GetLanguage());
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  localization_language_ = config_center_->GetLanguage();
  video_encode_format_button_value_ = static_cast<int>(config_center_->GetVideoEncodeFormat());
  enable_self_hosted_ = config_center_->IsSelfHosted();
  enable_autostart_ = config_center_->IsEnableAutostart();
  enable_daemon_ = config_center_->IsEnableDaemon();
  SyncPrivacyScreenSettings();
  const auto path = config_center_->GetFileTransferSavePath();
  std::snprintf(file_transfer_save_path_buf_, sizeof(file_transfer_save_path_buf_), "%s", path.c_str());
  const auto host = config_center_->GetSignalServerHost();
  std::snprintf(signal_server_ip_self_, sizeof(signal_server_ip_self_), "%s", host.c_str());
  const int port = config_center_->GetSignalServerPort();
  const auto port_text = port > 0 ? std::to_string(port) : std::string{};
  std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_), "%s", port_text.c_str());
  language_button_value_last_ = language_button_value_;
  video_encode_format_button_value_last_ = video_encode_format_button_value_;
  enable_self_hosted_last_ = enable_self_hosted_;
  enable_autostart_last_ = enable_autostart_;
  enable_daemon_last_ = enable_daemon_;
  file_transfer_save_path_last_ = path;
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().SetLanguage(localization_language_index_);
#endif
  if (ui_) {
    ui_->localized_language = -1;
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_ip_direct_enabled(config_center_->IsIpDirectEnabled());
    if (!ui_->main->get_settings_open()) ResetSettingsUi();
    if (!ui_->wall->get_settings_open()) ResetSettingsUi(true);
  }
  ApplyLanSettings();
  if (changed_history) return;
  if (reconnect && !HasActiveSession()) {
    // Tick recreates the peer after asynchronous cleanup, using the committed
    // configuration. Keep the application and its console running throughout.
    CloseAllRemoteSessions();
  } else {
    MiniRtcConnectionParams params{};
    params.video_codec = config_center_->GetPreferredVideoCodec();
    params.hardware_acceleration = true;
    params.turn_mode = static_cast<MiniRtcTurnMode>(config_center_->GetTurnMode());
    params.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
    if (params.video_codec != preferred_video_codec_ || params.turn_mode != params_.turn_mode ||
        params.desktop_encoding_mode != params_.desktop_encoding_mode) {
      // Keep the outgoing peer template in sync with the listener.
      if (!peer_ || PeerUpdateConnectionParams(peer_, params) == 0) {
        preferred_video_codec_ = params.video_codec;
        params_.turn_mode = params.turn_mode;
        params_.desktop_encoding_mode = params.desktop_encoding_mode;
      } else {
        LOG_ERROR("Failed to apply connection settings without reconnecting");
      }
    }
  }
}

void GuiApplication::ConnectFromUi(const std::string& input) {
  ui_->gallery_auth_id.clear();
  if (input.rfind("lan-", 0) == 0) {
    if (!LanAvailable()) return;
    if (auto existing = FindRemoteSession(input);
        existing && existing->connection_established_) {
      ShowStreamWindow(existing);
      return;
    }
    for (const auto& [_, recent] : recent_connections_)
      if (recent.remote_id == input && !recent.lan.address.empty()) {
        ui_->main->invoke_request_lan_connection(
            UiText(lan::FormatEndpoint(recent.lan.address, recent.lan.port)), "", false);
        return;
      }
    return;
  }
  if (!IdConnectionsAllowed()) {
    ui_->main->set_connection_input_error(UiText(localization::ip_only_id_disabled[localization_language_index_]));
    return;
  }
  const std::string remote_id = CompactPeerId(input);
  if (!gallery::Workspace::ValidId(remote_id)) {
    ui_->main->set_connection_input_error(
        UiText(localization::Literal("请输入有效的 9 位设备 ID", localization_language_index_)));
    return;
  }
  ui_->main->set_connection_input_error("");
  if (auto existing = FindRemoteSession(remote_id);
      existing && !existing->closing_ && existing->connection_established_) {
    ShowStreamWindow(existing);
    return;
  }

  for (const auto& [_, connection] : recent_connections_) {
    if (connection.remote_id == remote_id) {
      ConnectTo(remote_id, connection.password.c_str(),
                connection.remember_password);
      return;
    }
  }
  ConnectTo(remote_id, "", false);
}

void GuiApplication::ShowStreamWindow(const std::shared_ptr<RemoteSession>& session) {
  session->stream_window_open_ = true;
  if (auto* view = FindStreamView(session->remote_id_)) {
    auto& window = view->window->window();
    window.set_minimized(false);
    view->window->show();
#if defined(__APPLE__)
    MacActivateWindow(window.appkit_view());
#elif defined(_WIN32)
    SetForegroundWindow(window.win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
    if (window.wayland_surface()) {
      platform::ActivateWaylandWindow(window.wayland_display(), window.wayland_surface(), {});
    } else {
      if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
      X11ActivateWindow(ui_->x11_focus_display, std::string(view->window->get_session_title()));
    }
#endif
  }
}

#if defined(__APPLE__)
void GuiApplication::ShowWindowForDockReopen() {
  const StreamView* target = nullptr;
  std::uint64_t latest_order = 0;
  for (const auto& [_, view] : ui_->streams) {
    const auto& window = view.window->window();
    if (view.session->closing_ || !view.session->stream_window_open_ ||
        !NativeWindowReady(window) ||
        (!window.is_visible() && !window.is_minimized()))
      continue;

    const auto order = StreamWindowActivationOrder(window.appkit_view());
    if (!target || order > latest_order ||
        (order == latest_order && view.Visible() && !target->Visible())) {
      target = &view;
      latest_order = order;
    }
  }

  if (target) ShowStreamWindow(target->session);
  else ShowMainWindow();
}
#endif

void GuiApplication::CloseDisconnectedSessions() {
  std::vector<std::string> closed;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) {
      if (props && props->remote_close_pending_.exchange(false)) {
        closed.push_back(id);
      }
    }
  }
  // CloseRemoteSession drains transport callbacks and takes the session map
  // lock. Do this on the UI thread, outside both the callback and map lock.
  for (const auto& id : closed) DisconnectSession(id);
}

void GuiApplication::DisconnectSession(const std::string& id) {
  const auto props = FindRemoteSession(id);
  const std::string remote_id = props ? props->remote_id_ : id;
  // A user disconnect also cancels work that could reconnect this device.
  // Mark in place: this can run while SyncGallery is iterating the queue.
  for (auto& operation : ui_->batch_operations) {
    if (operation.id == id || (props && operation.id == props->DeviceRecordId())) {
      operation.state = SlintUi::BatchOperation::State::Finished;
      operation.password.reset();
    }
  }
  CancelPendingConnection(remote_id);
  if (ui_->gallery_requested_auth == remote_id)
    ui_->gallery_requested_auth.clear();
  if (ui_->gallery_auth_id == remote_id) {
    ui_->gallery_auth_id.clear();
    show_connection_status_window_ = false;
  }
  if (!props) {
    return;
  }
  if (controlled_remote_id_ == remote_id)
    ReleaseControl();
  else if (!gallery_group_control_id_.empty())
    ReleasePressedInput();
  keyboard_.ReleaseRemotePressedKeys(remote_id, "stream_window_closed");
  CloseRemoteSession(props);
  ResetRemoteSessionResources(props);
  {
    std::unique_lock lock(remote_sessions_mutex_);
    remote_sessions_.erase(remote_id);
  }
  if (connection_dialog_target_ == remote_id) connection_dialog_target_.clear();
}

bool GuiApplication::PollLockedMouse(StreamView& view, bool starting) {
  const auto& stream = view.window;
  const auto& window = stream->window();
  if (!view.Visible() || !stream->get_window_active() || stream->get_local_input_active() ||
      !stream->get_has_frame() || !stream->get_display_available() || !view.session->control_mouse_ ||
      ui_->focused_stream != &view || !focus_on_stream_window_ || !CanUseGlobalPointerPosition())
    return false;
  const float scale = window.scale_factor();
  const float x = stream->get_video_area_width() / 2;
  const float y = stream->get_video_area_height() / 2;
  const float top = stream->get_video_area_top();
  if (!(scale > 0 && x > 0 && y > 0)) return false;
  VideoPoint delta{};
#ifdef _WIN32
  const POINT center{std::lround(x * scale), std::lround((top + y) * scale)};
  const auto hwnd = window.win32_hwnd();
  if (starting) return ui_->window_shortcut.LockMouse(hwnd, center);
  POINT motion{};
  if (!ui_->window_shortcut.TakeMouseDelta(hwnd, center, &motion)) return false;
  delta = {float(motion.x), float(motion.y)};
#else
  // Consume one displacement per frame. Recentring events have zero delta.
  const auto position = std::exchange(ui_->relative_position, std::nullopt);
  if (starting) return PlaceStreamControlPointer(window, x, top + y);
  if (!position) return true;
  delta = {std::round(position->x * scale) - std::round(x * scale),
           std::round((position->y + top) * scale) - std::round((y + top) * scale)};
  if ((delta.x || delta.y) && !PlaceStreamControlPointer(window, x, top + y)) return false;
#endif
  if (!delta.x && !delta.y) return true;
  const float gain = config_center_->GetMouseSensitivityPercent() / 100.f;
  const auto adjust = [gain](float value, float& remainder) {
    const float scaled = std::clamp(value * gain + remainder, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta);
    const float whole = std::trunc(scaled);
    remainder = scaled - whole;
    return whole;
  };
  RemoteAction motion_packet{};
  motion_packet.type = ControlType::mouse;
  motion_packet.m = {0, 0, 0, MouseFlag::move, true, adjust(delta.x, ui_->relative_remainder.x),
                    adjust(delta.y, ui_->relative_remainder.y)};
  if (motion_packet.m.dx || motion_packet.m.dy) SendRemoteInput(motion_packet);
  return true;
}

void GuiApplication::UnlockMouse() {
  if (!ui_->relative_input) return;
#ifdef _WIN32
  ui_->window_shortcut.UnlockMouse();
#endif
  // Release using the same position-free packets as the corresponding downs.
  ReleasePressedMouseButtons();
  ui_->relative_input = false;
  ui_->relative_position.reset();
  ui_->relative_remainder = {};
  if (!ui_->releasing_input) keyboard_.ForceReleasePressedKeys();
  keyboard_.SetMouseLocked(false);
  if (auto* view = ui_->focused_stream) {
    view->cursor_mode = CursorMode::local;
    view->window->set_cursor_locked(false);
    view->window->set_cursor_mode(int(view->cursor_mode));
    view->window->invoke_reset_pressed_input();
  }
  ResetPointerMotion();
}

void GuiApplication::ResetPointerMotion() {
  ui_->pointer_motion = {};
  ui_->wall->global<ui::RemoteCursor>().invoke_reset();
  if (auto* view = FindStreamView(controlled_remote_id_); view && ui_->gallery_control_id.empty())
    view->window->global<ui::RemoteCursor>().invoke_reset();
}

std::optional<VideoPoint> GuiApplication::MapRemotePointer(
    RemoteSession& session, float x, float y, bool motion) {
  const bool gallery = !ui_->gallery_control_id.empty();
  const auto* view = FindStreamView(session.remote_id_);
  if (!gallery && !view) return std::nullopt;
  const auto width = gallery ? ui_->wall->get_gallery_video_width()
                             : view->window->get_video_area_width();
  const auto height = gallery ? ui_->wall->get_gallery_video_height()
                              : view->window->get_video_area_height();
  int video_width, video_height;
  {
    auto& video = gallery ? session : *view->video;
    std::lock_guard lock(video.video_frame_mutex_);
    video_width = video.video_width_;
    video_height = video.video_height_;
  }
  const auto& cursor = gallery ? ui_->wall->global<ui::RemoteCursor>()
                               : view->window->global<ui::RemoteCursor>();
  if (!std::isfinite(width) || !std::isfinite(height) ||
      !(width > 0 && height > 0 && x >= 0 && x < width && y >= 0 && y < height) ||
      video_width <= 0 || video_height <= 0) {
    cursor.set_adjusted_x(-1);
    cursor.set_outside_video(true);
    return std::nullopt;
  }
  const int percent = config_center_->GetMouseSensitivityPercent();
  if (percent != 100) {
    if (!cursor.get_adjusted()) ui_->pointer_motion = {};
    const auto adjusted = ui_->pointer_motion.Update({x, y}, {width, height}, percent);
    x = adjusted.x;
    y = adjusted.y;
    cursor.set_adjusted_x(x);
    cursor.set_adjusted_y(y);
  }
  const auto point = MapVideoPoint(x, y, width, height, video_width, video_height);
  cursor.set_outside_video(!point);
  // The stream takes over local hover after this callback. Do not send the
  // covered move, press or scroll to the peer.
  if (percent != 100 && !gallery && ui_->pressed_mouse_buttons.empty() &&
      view->window->invoke_is_local_control_area(x, y)) {
    return std::nullopt;
  }
  if (!point) return std::nullopt;
  const auto mode = gallery ? CursorMode::smart : view->cursor_mode;
  if (mode == CursorMode::local) return point;
  std::optional<VideoPoint> held, host;
  if (!ui_->pressed_mouse_buttons.empty()) held = VideoPoint{ui_->pointer_x, ui_->pointer_y};
  // A press or wheel can be the first event at a new position, without a
  // preceding hover. Only stationary smart input may use the shown hotspot.
  if (mode == CursorMode::smart && (motion || !held) && !ui_->pointer_motion.Stationary(*point))
    cursor.set_follow(false);
  if (cursor.get_follow()) host = VideoPoint{cursor.get_host_x(), cursor.get_host_y()};
  return ui_->pointer_motion.Target(*point, motion, held, host);
}

void GuiApplication::SyncPointerShift(bool shift) {
  if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_) {
    // A native Shift edge may already be queued for the next UI tick.
    devices_.DrainCapturedKeyboardInput();
  } else {
    keyboard_.SyncPointerShift(shift);
  }
}

void GuiApplication::SendPointerInput(int button, int kind, float x, float y, bool shift) {
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_) {
    return;
  }
  if (kind == 0) {
    ReleaseControl();
    return;
  }
  if (kind == 2 && !ui_->pressed_mouse_buttons.count(button)) return;
  if (ui_->relative_input && kind == 3) {
#ifndef _WIN32
    if (std::isfinite(x) && std::isfinite(y)) ui_->relative_position = VideoPoint{x, y};
#endif
    return;
  }
  if (ui_->relative_input && (!ui_->focused_stream || !PollLockedMouse(*ui_->focused_stream, false))) {
    UnlockMouse();
    return;
  }
  auto point = ui_->relative_input ? std::optional(VideoPoint{}) : MapRemotePointer(*props, x, y, kind == 3);
  if (!point) {
    if (kind != 2) return;
    point = VideoPoint{ui_->pointer_x, ui_->pointer_y};
  }

  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = point->x;
  action.m.y = point->y;
  action.m.relative = ui_->relative_input;
  // Slint enum order: Cancel=0, Down=1, Up=2, Move=3 and
  // Other=0, Left=1, Right=2, Middle=3.
  if (kind == 3) {
    action.m.flag = MouseFlag::move;
  } else if (kind == 1) {
    if (button == 1)
      action.m.flag = MouseFlag::left_down;
    else if (button == 2)
      action.m.flag = MouseFlag::right_down;
    else if (button == 3)
      action.m.flag = MouseFlag::middle_down;
    else
      return;
  } else if (kind == 2) {
    if (button == 1)
      action.m.flag = MouseFlag::left_up;
    else if (button == 2)
      action.m.flag = MouseFlag::right_up;
    else if (button == 3)
      action.m.flag = MouseFlag::middle_up;
    else
      return;
  } else {
    return;
  }

  if (kind == 1) {
    SyncPointerShift(shift);
    ui_->pressed_mouse_buttons.insert(button);
  }
  if (kind == 2) ui_->pressed_mouse_buttons.erase(button);
  ui_->pointer_x = point->x;
  ui_->pointer_y = point->y;
  SendRemoteInput(action);
}

void GuiApplication::SendScrollInput(float delta_x, float delta_y, float x,
                                     float y, bool shift) {
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_) {
    return;
  }
  if (ui_->relative_input && (!ui_->focused_stream || !PollLockedMouse(*ui_->focused_stream, false))) {
    UnlockMouse();
    return;
  }
  const auto point = ui_->relative_input ? std::optional(VideoPoint{}) : MapRemotePointer(*props, x, y, false);
  if (!point) return;
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.relative = ui_->relative_input;
  action.m.x = point->x;
  action.m.y = point->y;
  const bool vertical = std::abs(delta_y) >= std::abs(delta_x);
  const float delta = vertical ? delta_y : delta_x;
  action.m.flag =
      vertical ? MouseFlag::wheel_vertical : MouseFlag::wheel_horizontal;
  ui_->pointer_x = point->x;
  ui_->pointer_y = point->y;
  SyncPointerShift(shift);
  SendRemoteInput(action, delta);
}

void GuiApplication::SendKeyInput(const std::string& text, bool pressed,
                                  bool control, bool alt, bool shift,
                                  bool meta) {
  (void)control;
  (void)alt;
  (void)meta;
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_ ||
      props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    return;
  }


  // Native capture forwards the event independently. Slint keyboard events
  // are used only by platforms whose native capture backend is unavailable.
  if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_) {
    return;
  }

  const int virtual_key = SlintKeyToWindowsVk(text);
  if (virtual_key >= 0) {
    keyboard_.SendWindowKey(virtual_key, pressed, shift);
  }
}

void GuiApplication::OpenFileDialog(const std::string& title,
                                   std::function<void(std::string)> completion) {
  if (!ui_ || exit_) return;
  if (ui_->file_dialog_open) {
    completion({});
    return;
  }
  ui_->file_dialog_open = true;
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime, completion = std::move(completion)](std::string path) {
    // Native callbacks can arrive after cancellation during application exit.
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    if (!exit_) completion(std::move(path));
  };
#if defined(__APPLE__)
  OpenNativeFileDialog(title, std::move(finished));
#else
  const char* path =
      tinyfd_openFileDialog(title.c_str(), "", 0, nullptr, nullptr, 0);
  finished(path ? path : "");
#endif
}

#if _WIN32
void GuiApplication::CancelReceiveFolderDialog() {
  auto& picker = ui_->receive_folder_dialog;
  if (!picker) return;
  picker->stop.request_stop();
  ui_->Window(picker->gallery)->set_receive_folder_pending(false);
  picker.reset();
  ui_->file_dialog_open = false;
}

void GuiApplication::PollReceiveFolderDialog() {
  auto& picker = ui_->receive_folder_dialog;
  if (!picker || picker->result.wait_for(0ms) != std::future_status::ready) return;

  auto& window = ui_->Window(picker->gallery);
  try {
    const auto path = picker->result.get();
    if (window->get_settings_open() && !path.empty()) {
      window->set_file_save_path(UiText(path));
    }
  } catch (const std::exception& error) {
    LOG_WARN("Windows folder selection failed: {}", error.what());
  }
  window->set_receive_folder_pending(false);
  picker.reset();
  ui_->file_dialog_open = false;
}
#endif

void GuiApplication::ExportDiagnosticLogs() {
  if (!ui_ || exit_ || ui_->file_dialog_open || ui_->diagnostic_export.valid()) return;
  ui_->file_dialog_open = true;
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_feedback_exporting(true);
    window->set_feedback_status("");
    window->set_feedback_saved_path("");
    window->set_feedback_succeeded(false);
  }
  const auto filename = feedback::DiagnosticFileName();
  const auto title = localization::Literal("导出诊断日志", localization_language_index_);
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime](std::string path) {
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    if (exit_) return;
    if (path.empty()) {
      for (const auto& window : {ui_->main, ui_->wall}) window->set_feedback_exporting(false);
      return;
    }
    try {
      auto destination = PathFromUtf8(path);
      auto extension = destination.extension().string();
      std::transform(extension.begin(), extension.end(), extension.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (extension != ".zip") {
        destination += ".zip";
        path += ".zip";
        // The save dialog only confirms replacement of the original path.
        if (std::filesystem::exists(destination)) throw std::runtime_error("Destination exists");
      }
#ifdef __OHOS__
      // The folder picker cannot confirm replacement of an existing archive.
      if (std::filesystem::exists(destination)) throw std::runtime_error("Destination exists");
#endif
      ui_->diagnostic_saved_path = path;
      get_logger()->flush();
      std::optional<std::filesystem::path> host_logs;
#ifdef _WIN32
      if (managed_host_frontend_) {
        host_logs.emplace();
        if (local_host_ && local_host_->Connected()) {
          const auto directory = local_host_status_.values.value(
              "diagnostic_log_directory", std::string{});
          if (!directory.empty()) host_logs = PathFromUtf8(directory);
        }
      }
#endif
      ui_->diagnostic_export = std::async(std::launch::async,
          [logs = path_manager_->GetLogPath(), destination, host_logs] {
            return feedback::ExportDiagnostics(logs, logs, destination, CROSSDESK_VERSION,
                                               std::time(nullptr), host_logs);
          });
    } catch (...) {
      for (const auto& window : {ui_->main, ui_->wall}) {
        window->set_feedback_exporting(false);
        window->set_feedback_status(UiText(localization::Literal(
            "无法保存诊断包，请选择其他位置重试。", localization_language_index_)));
      }
    }
  };
#if defined(__APPLE__)
  SaveNativeFileDialog(title, filename, std::move(finished));
#elif defined(__OHOS__)
  const char* folder = tinyfd_selectFolderDialog(title.c_str(), "");
  finished(folder ? std::string(folder) + "/" + filename : "");
#else
  const char* filters[] = {"*.zip"};
  const char* path = tinyfd_saveFileDialog(title.c_str(), filename.c_str(), 1,
                                         filters, "ZIP archive");
  finished(path ? path : "");
#endif
}

void GuiApplication::ShowTerminalWindow() {
  if (!ui_) return;
  ReleaseControl();
  if (!ui_->terminal) {
    ui_->terminal = ui::TerminalWindow::create();
    auto* window = ui_->terminal->operator->();
    const auto send = [this](const auto& link, auto data) { return SendTerminalFrame(link, data); };
    const auto selected = [this, window]() -> uint64_t {
      const int index = window->get_selected_tab();
      return index >= 0 && size_t(index) < ui_->terminal_tabs.size() ? ui_->terminal_tabs[index] : 0;
    };
    window->on_grant([this, window](bool allowed) {
      const int index = window->get_selected_peer();
      if (index < 0 || size_t(index) >= ui_->terminal_peers.size()) return;
      const auto link = ui_->terminal_peers[index];
      if (!link.host || TcpLink(link.peer, true) != link) return;
      if (allowed && !tool_access_deadlines_.CanGrant(link)) { window->set_notice("此会话的工具授权已暂停，请在敏感工具权限中解除暂停"); return; }
      window->set_notice(terminal_.Grant(link, allowed) ? "" : "无法授权，请确认被控端以管理员身份运行");
      TickTcpForward();
    });
    window->on_new_session([this, window, send](slint::SharedString shell) {
      const int index = window->get_selected_peer();
      if (index < 0 || size_t(index) >= ui_->terminal_peers.size()) return;
      const auto link = ui_->terminal_peers[index];
      if (link.host || TcpLink(link.peer, false) != link) return;
      const auto id = terminal_.Open(link, std::string(shell), window->get_columns(), window->get_rows(), send);
      window->set_notice(id ? "" : "无法新建终端，请检查连接、授权和会话数量");
      SyncTerminalWindow();
      if (id) {
        window->set_selected_tab(int(ui_->terminal_tabs.size()) - 1);
        window->set_history_open(false);
        window->invoke_focus_terminal();
      }
    });
    window->on_resume_session([this, window, selected, send] {
      window->set_notice(terminal_.Resume(selected(), send) ? "" : "恢复失败，请重新连接原设备并在被控端授予终端权限");
      SyncTerminalWindow();
    });
    window->on_close_session([this, selected, send] {
      terminal_.Close(selected(), send); SyncTerminalWindow();
    });
    window->on_key_input([this, window, selected, send](slint::SharedString text, int key, bool ctrl, bool alt, bool shift) {
      if (window->get_history_open()) return;
      const auto id = selected(); auto* screen = terminal_.Screen(id);
      if (!screen) return;
      const auto bytes = screen->Key(std::string(text), key, ctrl, alt, shift);
      if (!bytes.empty() && !terminal_.Input(id, bytes, send)) window->set_notice("输入未发送，请检查终端状态");
    });
    window->on_paste([this, window, selected, send] {
      const auto id = selected(); auto* screen = terminal_.Screen(id);
      if (!screen || !window->get_session_open()) return;
      char* clipboard = SDL_GetClipboardText();
      const std::string text = clipboard ? clipboard : ""; SDL_free(clipboard);
      if (text.size() > 8000) { window->set_notice("每次粘贴最多 8000 字节，请分段粘贴"); return; }
      const auto bytes = screen->Paste(text);
      window->set_notice(bytes.empty() || terminal_.Input(id, bytes, send) ? "" : "粘贴未发送，请检查终端状态");
      window->set_history_open(false); window->invoke_focus_terminal();
    });
    window->window().on_close_requested([] { return slint::CloseRequestResponse::HideWindow; });
  }
  (*ui_->terminal)->show();
  SyncTerminalWindow();
  (*ui_->terminal)->invoke_focus_terminal();
}

void GuiApplication::SyncTerminalWindow() {
  if (!ui_ || !ui_->terminal || !(*ui_->terminal)->window().is_visible()) return;
  auto* window = ui_->terminal->operator->();
  if (ui_->terminal_peers != ui_->tcp_peers) {
    const int old = window->get_selected_peer();
    const auto previous = old >= 0 && size_t(old) < ui_->terminal_peers.size()
        ? std::optional(ui_->terminal_peers[old]) : std::nullopt;
    ui_->terminal_peers = ui_->tcp_peers;
    std::vector<slint::SharedString> peers;
    int selected = 0;
    for (size_t i = 0; i < ui_->terminal_peers.size(); ++i) {
      const auto& link = ui_->terminal_peers[i];
      peers.push_back(UiText(link.peer + (link.host ? " · 控制端" : " · 被控端")));
      if (previous == link) selected = int(i);
    }
    window->set_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(peers));
    window->set_selected_peer(selected);
  }
  const int peer = window->get_selected_peer();
  const bool valid = peer >= 0 && size_t(peer) < ui_->terminal_peers.size();
  const auto status = valid ? terminal_.Snapshot(ui_->terminal_peers[peer]) : DesktopTerminal::Status{};
  const bool hosting = valid && ui_->terminal_peers[peer].host;
  window->set_hosting(hosting);
  window->set_allowed(valid && status.allowed);
  window->set_supported(valid && status.known && status.unavailable.empty());
  std::string description = "请选择已连接的设备";
  if (valid) {
    if (!status.known) description = status.unavailable.empty() ? "正在查询终端能力…" : "对端未响应或不支持远程终端";
    else if (status.unavailable == "admin_required") description = "被控端需要以管理员身份运行 CrossDesk，再授予当前连接终端权限";
    else if (status.unavailable == "windows_required") description = "被控端需要 Windows，其他系统可作为终端控制端";
    else if (!status.unavailable.empty()) description = "被控端需要支持 ConPTY 的 Windows 交互式用户桌面";
    else if (!status.allowed) description = hosting ? "尚未授权；允许后，此控制端可执行本机管理员命令" : "请在被控端为当前连接授予管理员终端权限";
    else description = hosting ? "已允许此控制端使用管理员终端；撤销会结束其所有终端" : "已授权，可新建 PowerShell 或 CMD";
  }
  window->set_status(UiText(description));
  const auto tabs = terminal_.Tabs();
  std::vector<uint64_t> ids;
  std::vector<std::string> labels;
  for (const auto& tab : tabs) { ids.push_back(tab.id); labels.push_back(tab.peer + " · " + tab.shell + " #" + std::to_string(tab.id)); }
  if (ids != ui_->terminal_tabs || labels != ui_->terminal_labels) {
    const int old = window->get_selected_tab();
    const uint64_t previous = old >= 0 && size_t(old) < ui_->terminal_tabs.size() ? ui_->terminal_tabs[old] : 0;
    ui_->terminal_tabs = ids; ui_->terminal_labels = labels;
    std::vector<slint::SharedString> names;
    for (const auto& label : labels) names.push_back(UiText(label));
    window->set_tabs(std::make_shared<slint::VectorModel<slint::SharedString>>(names));
    const auto found = std::find(ids.begin(), ids.end(), previous);
    window->set_selected_tab(found != ids.end() ? int(found - ids.begin()) : 0);
  }
  const int selected = window->get_selected_tab();
  const auto* tab = selected >= 0 && size_t(selected) < tabs.size() ? &tabs[selected] : nullptr;
  const bool open = tab && tab->state == "open";
  window->set_session_open(open);
  std::string state;
  if (tab) {
    state = tab->state == "open" ? "运行中" : tab->state == "opening" ? "正在打开…" :
        tab->state == "detached" ? "连接已断开，可在 60 秒内重新授权并恢复" :
        tab->state == "exited" ? "已退出，退出码 " + std::to_string(tab->exit_code) :
        tab->state == "closed" ? "终端已关闭" : "终端操作失败";
    if (!tab->error.empty()) state += " · " + tab->error;
  }
  window->set_session_status(UiText(state));
  const uint64_t id = tab ? tab->id : 0;
  const int columns = window->get_columns(), rows = window->get_rows();
  if (open && (id != ui_->terminal_resize_id || columns != ui_->terminal_columns || rows != ui_->terminal_rows) &&
      terminal_.Resize(id, columns, rows, [this](const auto& link, auto data) { return SendTerminalFrame(link, data); })) {
    ui_->terminal_resize_id = id; ui_->terminal_columns = columns; ui_->terminal_rows = rows;
  }
  auto* screen = terminal_.Screen(id);
  const auto revision = screen ? screen->Revision() : 0;
  if (id != ui_->terminal_screen_id || revision != ui_->terminal_revision || ui_->terminal_history != window->get_history_open()) {
    std::vector<ui::TerminalSpan> spans;
    if (screen) for (const auto& span : screen->Spans()) {
      ui::TerminalSpan item{}; item.row = span.row; item.column = span.column; item.cells = span.width;
      item.text = UiText(span.text); item.bold = span.bold;
      item.foreground = slint::Color::from_argb_encoded(0xff000000u | span.foreground);
      item.background = slint::Color::from_argb_encoded(0xff000000u | span.background);
      spans.push_back(std::move(item));
    }
    window->set_spans(std::make_shared<slint::VectorModel<ui::TerminalSpan>>(spans));
    window->set_history(UiText(screen && window->get_history_open() ? screen->Text(true) : ""));
    ui_->terminal_screen_id = id; ui_->terminal_revision = revision; ui_->terminal_history = window->get_history_open();
  }
}

void GuiApplication::RevokeSensitiveTools(const DesktopTcpForward::Link& link) {
  if (!link.host) return;
  power_control_.Grant(link, false);
  wake_on_lan_.Grant(link, false, {});
  microphone_.Grant(link, false, 0);
  gamepad_.Grant(link, false);
  terminal_.Grant(link, false);
  for (const auto& rule : tcp_forward_.Rules()) if (rule.link == link)
    tcp_forward_.Remove(rule.id, [this](const auto& peer, auto bytes) { return SendTcpFrame(peer, bytes); });
  LOG_INFO("Revoked sensitive tools for connection {}", link.peer);
}

void GuiApplication::TickTcpForward() {
  std::vector<DesktopTcpForward::Link> links;
  std::vector<std::string> targets;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, _] : remote_sessions_) targets.push_back(id);
  }
  for (const auto& id : targets)
    if (auto link = TcpLink(id, false)) links.push_back(*link);
  for (const auto& id : ConnectedControllers())
    if (auto link = TcpLink(id, true)) links.push_back(*link);
  std::sort(links.begin(), links.end(), [](const auto& a, const auto& b) {
    return std::tie(a.host,a.peer) < std::tie(b.host,b.peer);
  });
  // Revoke before any backend processes queued commands, including scheduled
  // power actions. An event-loop stall never extends the permission deadline.
  for (const auto& link : tool_access_deadlines_.Expire(links)) RevokeSensitiveTools(link);
  tcp_forward_.Tick(links, [this](const auto& link, auto data) { return SendTcpFrame(link,data); });
  power_control_.Tick(links, [this](const auto& link, auto data) { return SendTcpFrame(link,data); });
  wake_on_lan_.Tick(links, [this](const auto& link, auto data) { return SendTcpFrame(link,data); });
  microphone_.Tick(links,
      [this](const auto& link, auto data) { return SendTcpFrame(link, data); },
      [this](const auto& link, auto data) { return SendMicrophoneAudio(link, data); });
  gamepad_.Tick(links,
      [this](const auto& link, auto data) { return SendTcpFrame(link, data); },
      [this](const auto& link, auto data) { return SendGamepadInput(link, data); });
  terminal_.Tick(links, [this](const auto& link, auto data) { return SendTerminalFrame(link, data); });
  if (ui_->tcp_peers != links) {
    std::vector<slint::SharedString> peers;
    std::vector<slint::SharedString> power_peers;
    std::vector<bool> hosting;
    for (const auto& link : links) {
      peers.push_back(UiText(link.peer + (link.host ? " · 共享本机服务" : " · 转发到对端")));
      hosting.push_back(link.host);
      power_peers.push_back(UiText(link.peer + (link.host ? " · 控制端" : " · 被控端")));
    }
    for (auto window : {ui_->main, ui_->wall}) {
      const int old = window->get_tcp_selected();
      const auto previous = old >= 0 && size_t(old) < ui_->tcp_peers.size()
          ? std::optional(ui_->tcp_peers[old]) : std::nullopt;
      int selected = window->get_tcp_edit_preset() >= 0 ? -1 : 0;
      if (previous) for (size_t i = 0; i < links.size(); ++i)
        if (links[i].peer == previous->peer && links[i].host == previous->host) { selected = int(i); break; }
      window->set_tcp_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(peers));
      window->set_tcp_hosting(std::make_shared<slint::VectorModel<bool>>(hosting));
      window->set_tcp_selected(selected);
      window->set_power_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(power_peers));
      window->set_power_selected(0);
      window->set_power_confirm("");
      window->set_wake_selected(-1);
      window->set_tool_access_selected(-1);
      window->set_mic_selected(0);
      window->set_gamepad_selected(0);
    }
    ui_->tcp_peers = links;
  }
  for (auto window : {ui_->main, ui_->wall}) {
    const int access_selected = window->get_tool_access_selected();
    const bool access_valid = access_selected >= 0 && size_t(access_selected) < links.size() && links[access_selected].host;
    window->set_tool_access_hosting(access_valid);
    window->set_tool_access_limited(false);
    window->set_tool_access_summary(""); window->set_tool_access_status("");
    if (access_valid) {
      const auto& link = links[access_selected];
      const auto permission = [](bool allowed) { return allowed ? "已允许" : "未允许"; };
      int forwarding = 0;
      for (const auto& rule : tcp_forward_.Rules()) if (rule.link == link) ++forwarding;
      const std::string summary = std::string("管理员终端：") + permission(terminal_.Snapshot(link).allowed) +
          "\n电源控制：" + permission(power_control_.Snapshot(link).allowed) +
          "\n唤醒代发：" + permission(wake_on_lan_.Snapshot(link).allowed) +
          "\n麦克风输入：" + permission(microphone_.Snapshot(link).allowed) +
          "\n游戏手柄：" + permission(gamepad_.Snapshot(link).allowed) +
          "\n端口共享：" + std::to_string(forwarding) + " 条";
      window->set_tool_access_summary(UiText(summary));
      const auto remaining = tool_access_deadlines_.Remaining(link);
      window->set_tool_access_limited(remaining.has_value());
      window->set_tool_access_status(UiText(!remaining ? "未设置到期时间；终端断线后最多保留 60 秒供恢复" : *remaining == 0
          ? "已暂停工具授权；解除暂停后仍需逐项重新授权"
          : "将在 " + std::to_string((*remaining + 59) / 60) + " 分钟内撤销上述权限"));
    }
    const int gamepad_selected = window->get_gamepad_selected();
    const bool gamepad_valid = gamepad_selected >= 0 && static_cast<size_t>(gamepad_selected) < links.size();
    const auto gamepad = gamepad_valid ? gamepad_.Snapshot(links[gamepad_selected]) : DesktopGamepad::Status{};
    const bool gamepad_host = gamepad_valid && links[gamepad_selected].host;
    window->set_gamepad_hosting(gamepad_host);
    window->set_gamepad_available(gamepad.available);
    window->set_gamepad_allowed(gamepad.allowed);
    window->set_gamepad_waiting(gamepad.waiting);
    window->set_gamepad_active(gamepad_host ? gamepad.receiving : (gamepad.sending || gamepad.starting));
    window->set_gamepad_transmitting(std::any_of(links.begin(), links.end(), [this](const auto& link) {
      const auto status = gamepad_.Snapshot(link); return status.sending || status.starting;
    }));
    std::string gamepad_status;
    if (gamepad_valid) {
      if (!gamepad.known) gamepad_status = gamepad.error == "timeout" ? "对端未响应或不支持虚拟手柄" : "正在查询手柄能力…";
      else if (!gamepad.available) gamepad_status = "被控端需要 Windows 和已安装的 ViGEmBus 驱动";
      else if (!gamepad.allowed) gamepad_status = gamepad_host ? "当前未授权，控制端无法输入手柄操作" : "需要被控端授权当前会话使用虚拟手柄";
      else if (!gamepad.error.empty()) gamepad_status = "手柄已停止：请检查设备与连接后重新开启";
      else if (gamepad.starting) gamepad_status = "正在等待对端创建虚拟手柄…";
      else if (gamepad.sending) gamepad_status = "正在向所选设备发送手柄操作，支持震动回传";
      else if (gamepad.receiving) gamepad_status = "正在接收手柄操作，游戏中可选择 Xbox 360 手柄";
      else gamepad_status = "已授权，手柄尚未开启";
    }
    window->set_gamepad_status(UiText(gamepad_status));
    const int mic_selected = window->get_mic_selected();
    const bool mic_valid = mic_selected >= 0 && static_cast<size_t>(mic_selected) < links.size();
    const auto mic = mic_valid ? microphone_.Snapshot(links[mic_selected]) : DesktopMicrophone::Status{};
    const bool mic_host = mic_valid && links[mic_selected].host;
    window->set_mic_hosting(mic_host);
    window->set_mic_allowed(mic.allowed);
    window->set_mic_available(mic.available);
    window->set_mic_active(mic_host ? mic.receiving : (mic.sending || mic.starting));
    window->set_mic_waiting(mic.waiting);
    window->set_mic_transmitting(std::any_of(links.begin(), links.end(), [this](const auto& link) {
      const auto state = microphone_.Snapshot(link); return state.sending || state.starting;
    }));
    std::string mic_status;
    if (mic_valid) {
      if (!mic.known) mic_status = mic.error == "timeout" ? "对端未响应或不支持麦克风上行" : "正在查询麦克风能力…";
      else if (mic_host && ui_->mic_outputs.empty()) mic_status = "未检测到 VB-CABLE 的 CABLE Input 端点，请安装后刷新设备";
      else if (!mic_host && !mic.available) mic_status = "被控端未提供可用的 VB-CABLE 端点";
      else if (!mic.allowed) mic_status = mic_host ? "当前未授权，控制端无法输入声音" : "需要被控端授权当前会话使用虚拟麦克风";
      else if (!mic.error.empty()) mic_status = "麦克风已停止或未能开启，请检查音频设备和权限";
      else if (mic.starting) mic_status = "正在等待对端开启虚拟麦克风…";
      else if (mic.sending) mic_status = "正在向所选设备发送本机麦克风声音";
      else if (mic.receiving) mic_status = "正在接收控制端声音并输入到虚拟麦克风";
      else mic_status = "已授权，麦克风尚未开启";
    }
    window->set_mic_status(UiText(mic_status));
    const int selected = window->get_power_selected();
    const bool valid = selected >= 0 && static_cast<size_t>(selected) < links.size();
    const auto power = valid ? power_control_.Snapshot(links[selected]) : DesktopPowerControl::Status{};
    window->set_power_hosting(valid && links[selected].host);
    window->set_power_supported(power.known && power.supported);
    window->set_power_allowed(power.allowed);
    window->set_power_waiting(power.waiting);
    window->set_power_scheduled(power.state == "scheduled");
    std::string power_status;
    if (valid) {
      if (!power.known) power_status = power.error == "timeout" ? "对端未响应或不支持电源管理" : "正在查询对端电源能力…";
      else if (!power.supported) power_status = "此端暂不支持电源管理，需要交互式 Windows 桌面会话";
      else if (!power.allowed) power_status = links[selected].host ? "当前未授权，控制端不能操作本机电源" : "需要被控端允许当前会话控制电源";
      else if (power.state == "scheduled")
        power_status = std::string(power.action == "lock" ? "锁定" : power.action == "restart" ? "重启" : "关机") +
            " · 剩余 " + std::to_string(power.remaining_seconds) + " 秒";
      else if (!power.error.empty()) power_status = "操作未完成，请检查被控端权限或取消已有任务后重试";
      else if (power.state == "accepted") power_status = "系统已接受请求；未保存的工作可能阻止关机或重启";
      else if (power.state == "cancelled") power_status = "定时操作已取消";
      else power_status = "已允许当前会话控制电源";
    }
    window->set_power_status(UiText(power_status));
    const int wake_selected = window->get_wake_selected();
    const bool wake_valid = wake_selected >= 0 && size_t(wake_selected) < links.size();
    const auto wake = wake_valid ? wake_on_lan_.Snapshot(links[wake_selected]) : DesktopWakeOnLan::Status{};
    window->set_wake_hosting(wake_valid && links[wake_selected].host);
    window->set_wake_supported(wake.known && wake.supported);
    window->set_wake_allowed(wake.allowed);
    window->set_wake_waiting(wake.waiting);
    std::string wake_status = "请选择已连接的代理设备，或切换到本机发送";
    if (wake_valid) {
      if (!wake.known) wake_status = wake.error == "timeout" ? "对端未响应或不支持唤醒代发" : "正在查询唤醒能力…";
      else if (!wake.supported) wake_status = "对端不支持唤醒代发";
      else if (!wake.allowed) wake_status = links[wake_selected].host ? "请填写目标并为此会话授权" : "请在代理端指定唤醒目标并授权此连接";
      else {
        wake_status = "目标 " + wake.target.mac + " · " + wake.target.broadcast + "\n";
        if (!wake.error.empty()) wake_status += wake.error == "broadcast_not_on_local_network" ? "广播地址不属于代理所在局域网" :
            wake.error == "rate_limited" ? "请求过于频繁，请稍后重试" : "发送未完成，请检查代理网络或重新授权";
        else if (wake.sent) wake_status += "唤醒包已发出，请等待目标上线";
        else wake_status += "已允许当前会话唤醒此目标";
      }
    }
    window->set_wake_status(UiText(wake_status));
  }
  std::vector<std::string> rows;
  std::vector<int> ids;
  for (const auto& rule : tcp_forward_.Rules()) {
    std::string description = rule.link.host ? "共享 " + rule.target + ":" + std::to_string(rule.service)
        : "127.0.0.1:" + std::to_string(rule.local) + " → " + std::to_string(rule.service);
    rows.push_back(description + " · " + rule.link.peer + " · " +
                   (rule.streams ? std::to_string(rule.streams) + " 个连接" : rule.status));
    ids.push_back(rule.id);
  }
  if (rows != ui_->tcp_rows || ids != ui_->tcp_rule_ids) {
    std::vector<slint::SharedString> labels;
    for (const auto& row : rows) labels.push_back(UiText(row));
    for (auto window : {ui_->main, ui_->wall})
      window->set_tcp_rules(std::make_shared<slint::VectorModel<slint::SharedString>>(labels));
    ui_->tcp_rows = std::move(rows);
    ui_->tcp_rule_ids = std::move(ids);
  }
  const auto presets = config_center_->GetTcpForwardPresets();
  if (presets != ui_->tcp_presets) {
    std::vector<slint::SharedString> descriptions;
    for (const auto& preset : presets) descriptions.push_back(UiText(preset.peer + " · " +
        (preset.host ? "共享 " + preset.target + ":" + std::to_string(preset.service) :
         "127.0.0.1:" + std::to_string(preset.local) + " → " + std::to_string(preset.service))));
    for (auto window : {ui_->main, ui_->wall})
      window->set_tcp_presets(std::make_shared<slint::VectorModel<slint::SharedString>>(descriptions));
    ui_->tcp_presets = presets;
  }
  SyncTerminalWindow();
}

void GuiApplication::PollDiagnosticExport() {
  if (!ui_->diagnostic_export.valid() ||
      ui_->diagnostic_export.wait_for(0ms) != std::future_status::ready) return;
  feedback::ExportResult result{feedback::ExportError::write_failed};
  try { result = ui_->diagnostic_export.get(); } catch (...) {}
  const char* message = "无法保存诊断包，请选择其他位置重试。";
  switch (result.error) {
    case feedback::ExportError::none:
      message = "诊断日志已导出，请将 ZIP 附到 GitHub Issue。"; break;
    case feedback::ExportError::no_logs:
      message = "没有找到可导出的日志。"; break;
    case feedback::ExportError::read_failed:
      message = "无法读取日志，请稍后重试。"; break;
    case feedback::ExportError::too_large:
      message = "日志文件过大，无法导出。"; break;
    case feedback::ExportError::write_failed: break;
  }
  const bool succeeded = result.error == feedback::ExportError::none;
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_feedback_exporting(false);
    window->set_feedback_succeeded(succeeded);
    window->set_feedback_status(UiText(localization::Literal(message, localization_language_index_)));
    window->set_feedback_saved_path(UiText(succeeded ? ui_->diagnostic_saved_path : ""));
  }
}

bool GuiApplication::OpenUrl(const std::string& url) {
  return SDL_OpenURL(url.c_str());
}

void GuiApplication::SyncAudioPlayback() {
  const bool wall_open = ui_ && ui_->wall->window().is_visible();

  std::lock_guard delivery_lock(audio_delivery_mutex_);
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [id, props] : remote_sessions_) {
    const bool allowed = !props->closing_ &&
        props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        props->audio_capture_button_pressed_ &&
        (props->stream_window_open_ || (wall_open && props->wall_managed_));
    if (props->audio_allowed_.exchange(allowed) != allowed)
      props->preview_needs_sync_ = true;
    if (!allowed) devices_.ClearAudio(id);
  }
}

void GuiApplication::ReleasePressedInput(bool preserve_local_ui) {
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_) session->scroll_ = {};
  }
  ResetPointerMotion();
  keyboard_.ForceReleasePressedKeys();
  ReleasePressedMouseButtons();
  if (auto* view = FindStreamView(controlled_remote_id_); view && ui_->gallery_control_id.empty()) {
    if (preserve_local_ui) view->window->invoke_reset_pressed_input();
    else view->window->invoke_reset_input_state();
  }
}

void GuiApplication::ReleasePressedMouseButtons() {
  for (int button : ui_->pressed_mouse_buttons) {
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m.x = ui_->pointer_x;
    action.m.y = ui_->pointer_y;
    action.m.relative = ui_->relative_input;
    action.m.flag = button == 1   ? MouseFlag::left_up
                    : button == 2 ? MouseFlag::right_up
                                  : MouseFlag::middle_up;
    SendRemoteInput(action);
  }
  ui_->pressed_mouse_buttons.clear();
}

void GuiApplication::ReleaseControl(bool preserve_local_ui) {
  if (ui_->releasing_input) return;
  ui_->releasing_input = true;
  focus_on_stream_window_ = false;
  const auto gallery_target = ui_->gallery_control_id;
  UnlockMouse();
  devices_.StopKeyboardCapturer();
  ReleasePressedInput(preserve_local_ui);
  gallery_group_control_id_.clear();
  ui_->wall->set_gallery_group_controlling(false);
  ui_->wall->set_gallery_remote_cursor_shape(
      static_cast<int>(RemoteCursorShape::default_cursor));
  if (!ui_->gallery_control_id.empty()) {
    ui_->gallery_control_id.clear();
    ui_->wall->set_gallery_controlling(false);
  }
  if (auto props = FindRemoteSession(controlled_remote_id_)) {
    ++props->input_generation_;
    props->clipboard_allowed_ = false;
    if (props->remote_id_ == gallery_target) {
      props->control_mouse_ = ui_->gallery_previous_mouse_control;
      props->enable_mouse_control_ = props->control_mouse_;
    }
  }
  ui_->focused_stream = nullptr;
  controlled_remote_id_.clear();
  start_keyboard_capturer_ = false;
  ui_->releasing_input = false;
}

void GuiApplication::ShowGalleryWindow() {
  if (!ui_) return;
  auto& window = ui_->wall->window();
  if (!window.is_visible()) {
    ReleaseControl();
    std::vector<std::shared_ptr<RemoteSession>> sessions;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, props] : remote_sessions_)
        if (props && !props->closing_) sessions.push_back(props);
    }
    for (const auto& props : sessions) MuteRemoteAudio(props);
    if (!ui_->gallery_shown) {
      ui_->gallery_window.BeginRestore();
      RestoreWindowGeometry(true, true);
      ui_->gallery_shown = true;
    }
    need_to_send_recent_connections_ = true;
    ui_->wall->show();
    RequestAccountList();
  }
  window.set_minimized(false);
#if defined(__APPLE__)
  ConfigureMainWindowChrome(window.appkit_view(), true);
  MacActivateWindow(window.appkit_view());
  ui_->gallery_native_titlebar_attempts = 30;
#elif defined(_WIN32)
  ConfigureWindowsWindowIcons(window.win32_hwnd());
  SetForegroundWindow(window.win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
  if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
  X11ActivateWindow(ui_->x11_focus_display, std::string(ui_->wall->get_window_title()));
#endif
  ui_->gallery_synced = {};
  SyncGallery();
}

void GuiApplication::CloseGalleryWindow() {
  if (!ui_) return;
  if (ui_->wall->get_lan_open()) {
    ui_->wall->invoke_lan_cancel_connect();
    ui_->wall->set_lan_open(false);
  }
  ReleaseControl();
  // Snapshot all receivers, not just the current wall page/group. Include
  // requests without a live session so no queued work can reconnect on close.
  std::set<std::string> disconnect_ids;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, _] : remote_sessions_) disconnect_ids.insert(id);
  }
  for (const auto& [id, _] : pending_reconnects_) disconnect_ids.insert(id);
  for (const auto& operation : ui_->batch_operations)
    disconnect_ids.insert(operation.id);
  {
    std::lock_guard lock(pending_presence_probe_mutex_);
    if (!pending_presence_remote_id_.empty())
      disconnect_ids.insert(pending_presence_remote_id_);
  }
  // Reuse explicit disconnect: cancel retries, release input/media resources,
  // and queue peer teardown without waiting for the transport on the UI thread.
  for (const auto& id : disconnect_ids) DisconnectSession(id);
  ui_->wall->invoke_reset_gallery_transient();
  ui_->wall->set_alias_open(false);
  ui_->wall->set_rename_group_open(false);
  ui_->wall->set_delete_open(false);
  ui_->wall->set_device_group_open(false);
  ui_->wall->set_self_host_settings_open(false);
  ui_->wall->set_settings_open(false);
  ui_->wall->set_about_open(false);
  ui_->wall->set_messages_open(false);
  ResetSettingsUi(true);
  ui_->gallery_requested_auth.clear();
  ui_->gallery_auth_id.clear();
  show_connection_status_window_ = false;
  SyncConnectionDialog();
  SyncWindowGeometry(true);
  ui_->gallery_transition.Cancel();
  ui_->wall->set_gallery_transitioning(false);
  ui_->window_saved = {};
  SaveGalleryWindowState();
#if defined(__APPLE__)
  // Restore application presentation options while the wall is hidden. Its
  // remembered fullscreen preference is applied again on the next open.
  if (IsGalleryWindowFullscreen()) {
    SetGalleryWindowFullscreen(false);
    ui_->gallery_window.BeginRestore();
  }
#endif
  ui_->wall->hide();
  ui_->gallery_synced = {};
  SyncGallery();
  SyncStreamWindows();
}

void GuiApplication::ToggleGalleryFullscreen() {
  if (!ui_ || !ui_->wall->window().is_visible() ||
      ui_->gallery_transition.Active()) return;
#if defined(__APPLE__)
  const bool fullscreen = IsGalleryWindowFullscreen();
#else
  const bool fullscreen = ui_->wall->window().is_fullscreen();
#endif
  const bool target = !(ui_->gallery_window.Restoring()
                            ? ui_->gallery_window.wall_fullscreen : fullscreen);
  ui_->gallery_transition.Begin(target, std::chrono::steady_clock::now());
  // Fullscreen only changes presentation. End held gestures before blocking
  // input, but retain the controlled session and its keyboard focus.
  if (!ui_->gallery_control_id.empty()) ReleasePressedInput();
  ui_->wall->set_gallery_transitioning(true);
  ui_->gallery_synced = {};
}

void GuiApplication::SaveGalleryWindowState() {
  if (ui_->wall->get_gallery_resizing() || ui_->connection_window.Restoring() ||
      (ui_->wall->window().is_visible() && ui_->gallery_window.Restoring()) ||
      ui_->gallery_transition.Active()) return;
  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->window_saved > 1s || exit_) {
    const float scale = ui_->loaded_window_scale[1] > 0
        ? ui_->loaded_window_scale[1]
        : std::max(ui_->wall->window().scale_factor(), 1.0f);
    const float connection_scale = std::max(ui_->main->window().scale_factor(), 1.0f);
    nlohmann::json state{{"version", 2},
                         {"tile_width", ui_->wall->get_gallery_tile_width()},
                         {"focus_rail_height", ui_->wall->get_gallery_focus_rail_height()},
                         {"fullscreen", ui_->gallery_window.wall_fullscreen},
                         {"maximized", ui_->gallery_window.wall_maximized}};
    if (ui_->gallery_window.wall_size) {
      state["width"] = int(std::lround(ui_->gallery_window.wall_size->width));
      state["height"] = int(std::lround(ui_->gallery_window.wall_size->height));
    }
    if (ui_->gallery_window.wall_position) {
      state["wall_x"] = ui_->gallery_window.wall_position->x / scale;
      state["wall_y"] = ui_->gallery_window.wall_position->y / scale;
    }
    if (ui_->connection_window.connection_position) {
      state["connection_x"] =
          ui_->connection_window.connection_position->x / connection_scale;
      state["connection_y"] =
          ui_->connection_window.connection_position->y / connection_scale;
    }
    const auto text = state.dump();
    if (text != ui_->saved_window_signature &&
        gallery::WriteAtomically(std::filesystem::path(cache_path_) / "deskhub.json.window", text))
      ui_->saved_window_signature = text;
    ui_->window_saved = now;
  }
}

bool GuiApplication::AddGalleryDevice(const std::string& input,
                                      const std::string& password,
                                      const std::string& group,
                                      bool remember_password, bool direct) {
  const auto error = [this](const char* zh) {
    ui_->wall->set_gallery_notice(UiText(
        localization::Literal(zh, localization_language_index_).c_str()));
    return false;
  };
  auto updated = ui_->gallery;
  std::string id;
  if (direct) {
    if (!LanAvailable()) return error("IP 连接未就绪");
    try {
      id = updated.RegisterLanEndpoint(Trim(input));
    } catch (const std::exception& e) {
      ui_->wall->set_gallery_notice(
          ui_->wall->global<ui::LanStrings>().invoke_error_message(UiText(e.what())));
      return false;
    }
    if (!lan::ValidAccessPassword(password))
      return error("访问密码须为 6 至 128 个可打印 ASCII 字符");
  } else {
    id = gallery::Workspace::NormalizeId(input);
    if (!gallery::Workspace::ValidId(id))
      return error("请输入有效的 9 位设备 ID");
    if (!lan::ValidAccessPassword(password)) return error("访问密码须为 6 至 128 个可打印 ASCII 字符");
    if (!signal_connected_ && !DetachedHostFrontend())
      return error("尚未连接服务器，请稍后重试");
  }
  using State = SlintUi::BatchOperation::State;
  for (const auto& operation : ui_->batch_operations)
    if (operation.id == id && operation.action == "connect" &&
        (operation.state == State::Queued || operation.state == State::Running))
      return error("该设备正在连接，请稍候");

  auto target_group = group;
  const auto validation = ui_->gallery.ResolveAssignmentGroup(
      target_group, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) return error(message);
  updated.Add(id, target_group);
  if (!updated.Save(ui_->gallery_path))
    return error("保存失败，请重试");
  ui_->gallery = std::move(updated);
  ui_->gallery_hidden_active_ids.erase(id);
  if (auto props = FindRemoteSession(id)) {
    props->wall_managed_ = true;
    MuteRemoteAudio(props);
  }
  for (auto& operation : ui_->batch_operations)
    if (operation.id == id && operation.action == "connect" &&
        operation.state == State::AwaitingPassword)
      operation.state = State::Finished;
  SlintUi::BatchOperation operation;
  operation.id = id;
  operation.action = "connect";
  operation.password = password;
  operation.remember_password = remember_password;
  ui_->batch_operations.push_back(std::move(operation));
  if (!direct) ui_->gallery_requested_auth = id;
  ui_->gallery_focus.clear();
  ui_->wall->set_gallery_group_index(0);
  const auto ids = ui_->gallery.Ids();
  ui_->gallery.page = (std::find(ids.begin(), ids.end(), id) - ids.begin()) /
                      ui_->gallery.capacity;
  ui_->gallery_synced = {};
  ui_->wall->set_gallery_notice("");
  return true;
}

bool GuiApplication::ImportGalleryRecent(const std::string& input_group) {
  auto updated = ui_->gallery;
  std::vector<std::string> ids;
  for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
    const auto device = ui_->gallery_recent_model->row_data(i);
    if (device && device->selected && !device->added &&
        !ui_->gallery.Contains(std::string(device->id))) {
      if (device->endpoint.empty()) {
        ids.emplace_back(device->id);
      } else {
        try {
          ids.push_back(updated.RegisterLanEndpoint(std::string(device->endpoint)));
        } catch (const std::exception& e) {
          ui_->wall->set_gallery_notice(
              ui_->wall->global<ui::LanStrings>().invoke_error_message(UiText(e.what())));
          return false;
        }
      }
    }
  }
  if (ids.empty()) return false;
  auto group = input_group;
  const auto validation = ui_->gallery.ResolveAssignmentGroup(
      group, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) {
    ui_->wall->set_gallery_notice(
        UiText(localization::Literal(message, localization_language_index_)));
    return false;
  }
  updated.AddMany(ids, group);
  if (!updated.Save(ui_->gallery_path)) {
    ui_->wall->set_gallery_notice(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  ui_->gallery = std::move(updated);
  // Import only membership. Existing recent credentials remain in their own
  // store and are looked up by the normal connect action when requested.
  for (const auto& id : ids) {
    ui_->gallery_hidden_active_ids.erase(id);
    if (auto props = FindRemoteSession(id)) {
      props->wall_managed_ = true;
      MuteRemoteAudio(props);
    }
  }
  ui_->gallery_focus.clear();
  ui_->gallery.selected.clear();
  ui_->wall->set_gallery_batch(false);
  const int group_index = group.empty() ? 0 :
      int(std::find(ui_->gallery.groups.begin(), ui_->gallery.groups.end(), group) -
          ui_->gallery.groups.begin()) + 1;
  ui_->wall->set_gallery_group_index(group_index);
  const auto visible = ui_->gallery.Ids(group);
  ui_->gallery.page = (std::find(visible.begin(), visible.end(), ids.front()) -
                      visible.begin()) / ui_->gallery.capacity;
  ui_->gallery_synced = {};
  ui_->wall->set_gallery_notice("");
  return true;
}

void GuiApplication::DeviceGroupAction(const std::string& action,
                                      const std::string& value,
                                      bool gallery_window) {
  auto& editor = ui_->group_editors[gallery_window];
  auto& main = ui_->Window(gallery_window);
  main->set_device_group_error("");
  if (action == "close") {
    editor.id.clear();
    editor.options->set_vector({});
  } else if (action == "open") {
    editor.id = value;
    std::vector<ui::DeviceGroupOption> options;
    options.push_back({"", true});
    for (const auto& name : ui_->gallery.groups) {
      const bool selected = std::any_of(
          ui_->gallery.members.begin(), ui_->gallery.members.end(),
          [&](const auto& m) { return m.id == value && m.group == name; });
      options.push_back({UiText(name), selected});
      if (selected) options.front().selected = false;
    }
    editor.options->set_vector(options);
    main->set_device_group_options(editor.options);
  } else if (action == "toggle" && !editor.id.empty()) {
    bool grouped = false;
    for (size_t i = 1; i < editor.options->row_count(); ++i) {
      auto option = *editor.options->row_data(i);
      if (value.empty()) option.selected = false;
      else if (std::string(option.name) == value) option.selected = !option.selected;
      grouped |= option.selected;
      editor.options->set_row_data(i, option);
    }
    editor.options->set_row_data(0, {"", !grouped});
    if (value.empty()) main->set_device_group_new_name("");
  }
}

bool GuiApplication::SaveDeviceGroups(const std::string& new_group,
                                      bool gallery_window) {
  auto& editor = ui_->group_editors[gallery_window];
  auto& main = ui_->Window(gallery_window);
  const auto& id = editor.id;
  if (!gallery::Workspace::ValidMemberId(id)) return false;
  std::vector<std::string> names;
  for (size_t i = 0; i < editor.options->row_count(); ++i) {
    const auto option = *editor.options->row_data(i);
    if (option.selected && !option.name.empty()) names.emplace_back(option.name);
  }
  auto name = new_group;
  const auto validation = ui_->gallery.ResolveAssignmentGroup(
      name, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) {
    main->set_device_group_error(
        UiText(localization::Literal(message, localization_language_index_)));
    return false;
  }
  if (!name.empty()) names.push_back(name);

  auto updated = ui_->gallery;
  if (!updated.SetGroups(id, names) || !updated.Save(ui_->gallery_path)) {
    main->set_device_group_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  // Removing an empty group shifts indices. Retain the filter by name instead
  // of accidentally switching to a different group at the old index.
  const int index = ui_->wall->get_gallery_group_index();
  const auto current = index > 0 && index <= int(ui_->gallery.groups.size())
                           ? ui_->gallery.groups[index - 1] : std::string{};
  ui_->gallery = std::move(updated);
  const auto found = std::find(ui_->gallery.groups.begin(),
                               ui_->gallery.groups.end(), current);
  ui_->wall->set_gallery_group_index(
      found == ui_->gallery.groups.end() ? 0
      : int(found - ui_->gallery.groups.begin()) + 1);
  // Group edits never enroll or unhide a device, or take ownership of an
  // existing session. Only the explicit wall-add actions do that.
  ui_->gallery_synced = {};
  main->set_device_group_error("");
  SyncMainWindow();
  SyncGallery();
  return true;
}

bool GuiApplication::RenameGroup(const std::string& old_name,
                                 const std::string& new_name,
                                 bool gallery_window) {
  auto& window = ui_->Window(gallery_window);
  const auto fail = [&](const char* key) {
    window->set_rename_group_error(
        UiText(localization::Literal(key, localization_language_index_)));
    return false;
  };
  const auto trimmed = gallery::Workspace::TrimGroupName(new_name);
  if ((new_name == old_name || trimmed == old_name) && ui_->gallery.HasGroup(old_name)) {
    window->set_rename_group_error("");
    return true;
  }
  const auto validation = ui_->gallery.ValidateRenameGroup(
      old_name, new_name, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) return fail(message);

  auto updated = ui_->gallery;
  if (!updated.RenameGroup(old_name, trimmed) ||
      !updated.Save(ui_->gallery_path)) {
    return fail("保存失败，请重试");
  }

  const int wall_index = ui_->wall->get_gallery_group_index();
  std::string wall_group =
      wall_index > 0 && wall_index <= int(ui_->gallery.groups.size())
          ? ui_->gallery.groups[wall_index - 1]
          : std::string{};
  if (wall_group == old_name) wall_group = trimmed;

  ui_->gallery = std::move(updated);
  if (wall_group.empty()) {
    ui_->wall->set_gallery_group_index(0);
  } else {
    const auto found = std::find(ui_->gallery.groups.begin(),
                                 ui_->gallery.groups.end(), wall_group);
    ui_->wall->set_gallery_group_index(
        found == ui_->gallery.groups.end()
            ? 0
            : int(found - ui_->gallery.groups.begin()) + 1);
  }
  if (ui_->recent_group_filter == old_name)
    ui_->recent_group_filter = trimmed;
  if (std::string(ui_->wall->get_gallery_import_group()) == old_name)
    ui_->wall->set_gallery_import_group(UiText(trimmed));

  // Keep any open device group dialogs in both windows synchronized in place.
  for (auto& editor : ui_->group_editors) {
    for (size_t row = 1; row < editor.options->row_count(); ++row) {
      auto option = *editor.options->row_data(row);
      if (std::string(option.name) == old_name) {
        option.name = UiText(trimmed);
        editor.options->set_row_data(row, option);
      }
    }
  }
  window->set_rename_group_error("");
  ui_->gallery_synced = {};
  SyncMainWindow();
  SyncGallery();
  return true;
}

bool GuiApplication::DeleteGroup(const std::string& name) {
  auto updated = ui_->gallery;
  if (!updated.DeleteGroup(name)) return true;
  if (!updated.Save(ui_->gallery_path)) return false;

  const auto removed = std::find(ui_->gallery.groups.begin(), ui_->gallery.groups.end(), name);
  const int removed_index = int(removed - ui_->gallery.groups.begin()) + 1;
  const int selected = ui_->wall->get_gallery_group_index();
  ui_->gallery = std::move(updated);
  if (selected == removed_index) ui_->wall->set_gallery_group_index(0);
  else if (selected > removed_index) ui_->wall->set_gallery_group_index(selected - 1);
  if (ui_->recent_group_filter == name) ui_->recent_group_filter.reset();

  // A device editor can still be open in the other window.
  for (auto& editor : ui_->group_editors) {
    if (editor.options->row_count() == 0) continue;
    std::vector<ui::DeviceGroupOption> options;
    for (size_t row = 0; row < editor.options->row_count(); ++row) {
      auto option = *editor.options->row_data(row);
      if (std::string(option.name) != name) options.push_back(option);
    }
    options.front().selected = std::none_of(options.begin() + 1, options.end(),
        [](const auto& option) { return option.selected; });
    editor.options->set_vector(options);
  }
  ui_->gallery_synced = {};
  SyncMainWindow();
  SyncGallery();
  return true;
}

void GuiApplication::GalleryAction(const std::string& action,
                                   const std::string& value,
                                   bool gallery_window) {
  using OperationState = SlintUi::BatchOperation::State;
  auto& wall = ui_->gallery;
  ui_->gallery_synced = {};
  if (action == "settings-open") {
    ReleaseControl();
    ResetSettingsUi(gallery_window);
    return;
  }
  if (action == "network-open") {
    ReleaseControl();
    ui_->gallery_network_synced = {};
    return;
  }
  const auto tr = [this](const char* zh) {
    return UiText(localization::Literal(zh, localization_language_index_).c_str());
  };
  if (action == "recent-open") {
    ReleaseControl();
    need_to_send_recent_connections_ = true;
    ui_->wall->set_gallery_notice("");
    const int group_index = ui_->wall->get_gallery_group_index();
    ui_->wall->set_gallery_import_group(UiText(
        group_index > 0 && group_index <= int(wall.groups.size())
            ? wall.groups[group_index - 1] : ""));
    std::vector<ui::GalleryRecentDevice> devices;
    std::set<std::string> seen;
    int available = 0;
    for (const auto& [_, recent] : recent_connections_) {
      if (!recent.controller_id.empty()) continue;
      const bool direct = !recent.lan.address.empty();
      const auto id = direct ? Thumbnail::LanRecordId(recent.lan.address, recent.lan.port)
                             : recent.remote_id;
      if (!gallery::Workspace::ValidMemberId(id) || !seen.insert(id).second) continue;
      ui::GalleryRecentDevice device{};
      device.id = UiText(id);
      if (direct) device.endpoint = UiText(lan::FormatEndpoint(recent.lan.address, recent.lan.port));
      device.name = UiText(settings_.RecentConnectionDisplayName(recent));
      device.online = !direct && device_presence_cache_.IsOnline(id);
      device.added = wall.Contains(id);
      device.selected = device.added;
      if (!device.added) ++available;
      devices.push_back(std::move(device));
    }
    ui_->gallery_recent_model->set_vector(std::move(devices));
    ui_->wall->set_gallery_recent_devices(ui_->gallery_recent_model);
    ui_->wall->set_gallery_recent_selected(0);
    ui_->wall->set_gallery_recent_available(available);
    return;
  }
  if (action == "recent-close") {
    ui_->gallery_recent_model->set_vector({});
    ui_->wall->set_gallery_recent_selected(0);
    ui_->wall->set_gallery_recent_available(0);
    ui_->wall->set_gallery_notice("");
    return;
  }
  if (action == "recent-select" || action == "recent-all") {
    const bool select_all = ui_->wall->get_gallery_recent_selected() <
                           ui_->wall->get_gallery_recent_available();
    int count = 0;
    for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
      auto device = *ui_->gallery_recent_model->row_data(i);
      if (device.added) continue;
      if (action == "recent-all" || std::string(device.id) == value) {
        device.selected = action == "recent-all" ? select_all : !device.selected;
        ui_->gallery_recent_model->set_row_data(i, device);
      }
      if (device.selected) ++count;
    }
    ui_->wall->set_gallery_recent_selected(count);
    return;
  }
  if (action == "add-open") {
    ui_->wall->set_gallery_notice("");
    return;
  } else if (action == "group") {
    ReleaseControl();
    wall.page = 0;
    wall.selected.clear();
    ui_->gallery_focus.clear();
  } else if (action == "selection" || action == "view-mode") {
    ReleaseControl();
    wall.selected.clear();
    ui_->gallery_focus.clear();
  } else if (action == "select") {
    if (!wall.selected.erase(value)) wall.selected.insert(value);
  } else if (action == "all-select") {
    wall.ToggleSelectAll(ui_->gallery_ids);
  } else if (action == "page") {
    ReleaseControl();
    wall.page += value == "next" ? 1 : -1;
    ui_->gallery_focus.clear();
  } else if (action == "focus") {
    ReleaseControl();
    ui_->gallery_focus = value;
  } else if (action == "group-release") {
    // Flush releases to the old group before returning to single-device input.
    ReleasePressedInput();
    gallery_group_control_id_.clear();
    ui_->wall->set_gallery_group_controlling(false);
  } else if (action == "control" || action == "group-control") {
    ReleaseControl();
    auto props = FindRemoteSession(value);
    if (value != ui_->gallery_focus || !props || !props->peer_ ||
        props->closing_ ||
        props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
      return;
    {
      std::lock_guard lock(props->gallery_frame_mutex_);
      if (!props->gallery_rgba_ ||
          std::chrono::steady_clock::now() - props->gallery_frame_at_ > 5s)
        return;
    }
    ui_->gallery_previous_mouse_control = props->control_mouse_;
    props->input_display_ = props->selected_display_.load();
    ui_->gallery_control_id = props->remote_id_;
    controlled_remote_id_ = props->remote_id_;
    if (action == "group-control") gallery_group_control_id_ = props->remote_id_;
    ui_->wall->set_gallery_group_controlling(!gallery_group_control_id_.empty());
    props->control_mouse_ = true;
    props->enable_mouse_control_ = true;
    props->clipboard_allowed_ = true;
    // The gallery window FocusScope owns keyboard input. Native capture stays
    // off so local toolbar/menu events never leak into this remote session.
    start_keyboard_capturer_ = false;
    ui_->wall->set_gallery_controlling(true);
  } else if (action == "remove") {
    ReleaseControl();
    auto updated = wall;
    const int group_index = ui_->wall->get_gallery_group_index();
    const std::string group =
        group_index > 0 && group_index <= int(wall.groups.size())
            ? wall.groups[group_index - 1]
            : "";
    updated.Remove(value, group);
    if (updated.Save(ui_->gallery_path)) {
      wall = std::move(updated);
      const auto retained =
          std::find(wall.groups.begin(), wall.groups.end(), group);
      ui_->wall->set_gallery_group_index(
          retained == wall.groups.end() ? 0
          : int(retained - wall.groups.begin()) + 1);
      // Only removing from All devices hides an active session. Removing a
      // group assignment still leaves the device enrolled in the wall.
      if (group.empty())
        ui_->gallery_hidden_active_ids.insert(value);
      ui_->gallery_focus.clear();
    }
  } else if (action == "release") {
    ReleaseControl();
  } else if (action == "connect" || action == "disconnect" || action == "mute" ||
             action == "unmute" || action == "file") {
    std::vector<std::string> ids;
    if (!value.empty())
      ids.push_back(value);
    else
      for (const auto& id : ui_->gallery_ids)
        if (wall.selected.count(id)) ids.push_back(id);
    if (ids.empty()) return;
    if (action == "mute" || action == "unmute") {
      for (const auto& id : ids) {
        if (auto props = FindRemoteSession(id);
            props && !props->closing_ &&
            props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
          if (action == "mute") {
            MuteRemoteAudio(props);
          } else {
            UnmuteRemoteAudio(props);
          }
        }
      }
      SyncGallery();
      return;
    }
    if (action == "connect" && gallery::Workspace::ValidId(value))
      ui_->gallery_requested_auth = value;
    ReleaseControl();
    if (action == "disconnect") {
      // Disconnect must not wait for long-running file transfers to finish.
      for (const auto& id : ids) DisconnectSession(id);
      SyncGallery();
      return;
    }
    // Capture the selection before the asynchronous file picker opens.
    const auto enqueue = [this, ids, action, value](const std::string& file) {
      RemoteSession::FileTransferInfo queued_file;
      if (action == "file") {
        queued_file.file_path = PathFromUtf8(file);
        const auto name = queued_file.file_path.filename().u8string();
        queued_file.file_name.assign(name.begin(), name.end());
        std::error_code ec;
        if (std::filesystem::is_regular_file(queued_file.file_path, ec)) {
          const auto size = std::filesystem::file_size(queued_file.file_path, ec);
          if (!ec) queued_file.file_size = size;
        } else {
          queued_file.status = RemoteSession::FileTransferStatus::Failed;
        }
        if (ec) queued_file.status = RemoteSession::FileTransferStatus::Failed;
      }
      for (const auto& id : ids) {
        if (action == "connect" && !value.empty()) {
          if (auto props = FindRemoteSession(id);
              props && props->connection_auth_.Get().password_required) {
            ui_->gallery_auth_id = id;
            show_connection_status_window_ = true;
          }
        }
        const bool pending =
            std::any_of(ui_->batch_operations.begin(),
                        ui_->batch_operations.end(), [&](const auto& t) {
                          return t.id == id && t.action == action &&
                                 (t.state == OperationState::Queued ||
                                  t.state == OperationState::Running ||
                                  t.state == OperationState::AwaitingPassword);
                        });
        // Repeated file selections are distinct transfers, even to a busy peer.
        if (pending && action != "file") continue;
        SlintUi::BatchOperation operation;
        operation.id = id;
        operation.action = action;
        operation.file = file;
        if (action == "file") {
          operation.file_id = file_transfer::Session::NextFileId();
          auto& notification = ui_->transfer_notifications[operation.file_id];
          notification.info = queued_file;
          notification.info.file_id = operation.file_id;
          notification.info.remote_id = id;
          if (queued_file.status == RemoteSession::FileTransferStatus::Failed)
            operation.state = OperationState::Finished;
        }
        ui_->batch_operations.push_back(std::move(operation));
      }
      SyncGallery();
    };
    if (action == "file") {
      OpenFileDialog(std::string(tr("选择分发文件")),
          [enqueue](std::string file) {
            if (!file.empty()) enqueue(file);
          });
    } else {
      enqueue({});
    }
    return;
  }
  SyncGallery();
}

void GuiApplication::RestoreWindowGeometry(bool before_show,
                                           bool gallery_window) {
  if (!ui_) return;
  auto& placement = gallery_window ? ui_->gallery_window : ui_->connection_window;
  if (!placement.RestoringNormal()) return;
  auto& component = ui_->Window(gallery_window);
  auto& window = component->window();
  const auto current_size = window.size();
  const bool wall_mode = gallery_window;
  const float compact_width = component->get_minimum_window_width();
  const float compact_height = component->get_minimum_window_height();
  if (!before_show && ui_->loaded_window_scale[gallery_window] > 0) {
    const float ratio = window.scale_factor() / ui_->loaded_window_scale[gallery_window];
    if (placement.wall_position) {
      placement.wall_position->x *= ratio;
      placement.wall_position->y *= ratio;
    }
    if (placement.connection_position) {
      placement.connection_position->x *= ratio;
      placement.connection_position->y *= ratio;
    }
    ui_->loaded_window_scale[gallery_window] = 0;
  }
  auto target_size = placement.RestoreSize(wall_mode, window.scale_factor(),
                                         compact_height, compact_width);
  const auto& position = gallery_window
                             ? placement.wall_position
                             : placement.connection_position;
  auto restore_position = position;
  if (position) {
    auto safe_position = *position;
    // Clamp the requested geometry, never a stale size read immediately
    // after set_size while the compositor is still applying constraints.
    auto safe_size = target_size;
    SDL_Rect available{};
    int display_count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&display_count);
    bool found = false;
    for (int i = 0; displays && i < display_count; ++i) {
      SDL_Rect bounds{};
      if (!SDL_GetDisplayUsableBounds(displays[i], &bounds)) continue;
#if defined(__APPLE__)
      const float scale = window.scale_factor();
      bounds.x *= scale;
      bounds.y *= scale;
      bounds.w *= scale;
      bounds.h *= scale;
#endif
      if (i == 0) available = bounds;
      if (position->x < bounds.x + bounds.w - 60 &&
          position->x + int(safe_size.width) > bounds.x + 60 &&
          position->y >= bounds.y && position->y < bounds.y + bounds.h - 60) {
        available = bounds;
        found = true;
        break;
      }
    }
    SDL_free(displays);
    // Preserve a reachable window's anchor, including intentional edge
    // placement. Only recover coordinates when its display is unavailable.
    if (!found && available.w > 0 && available.h > 0) {
      const auto margin = uint32_t(32 * window.scale_factor());
      const auto minimum = placement.RestoreSize(false, window.scale_factor(),
                                               compact_height, compact_width);
      safe_size.width = std::max(minimum.width,
          std::min(safe_size.width, uint32_t(available.w)));
      safe_size.height = std::max(minimum.height, std::min(
          safe_size.height, uint32_t(std::max(1, available.h - int(margin)))));
      safe_position.x = std::clamp(
          safe_position.x, available.x,
          available.x + std::max(0, available.w - int(safe_size.width)));
      safe_position.y = std::clamp(
          safe_position.y, available.y,
          available.y +
              std::max(0, available.h - int(safe_size.height) - int(margin)));
      if (wall_mode) target_size = safe_size;
    }
    restore_position = safe_position;
  }
  if (before_show) {
    float initial_y_offset = 0;
#if defined(__APPLE__)
    initial_y_offset = MainWindowInitialPositionYOffset();
#endif
    placement.PrepareForShow(window, wall_mode, target_size, restore_position,
                            initial_y_offset);
    return;
  }
  const bool normal_restored = placement.NormalSizeRestored(current_size, target_size);
  if (!normal_restored) window.set_size(target_size);
  if (restore_position) window.set_position(*restore_position);
  if (normal_restored && wall_mode) {
    if (placement.wall_maximized &&
        !placement.wall_fullscreen) {
#if defined(__APPLE__)
      MaximizeGalleryWindowWithoutAnimation();
#else
      window.set_maximized(true);
#endif
    }
    if (placement.wall_fullscreen) {
#if defined(__APPLE__)
      ConfigureMainWindowChrome(window.appkit_view(), true);
      SetGalleryWindowFullscreen(true);
#else
      window.set_fullscreen(true);
#endif
    }
  }
}

void GuiApplication::SyncWindowGeometry(bool gallery_window) {
  auto& component = ui_->Window(gallery_window);
  auto& window = component->window();
  if (!window.is_visible() || window.is_minimized()) return;
  const auto current_size = window.size();
  auto& placement = gallery_window ? ui_->gallery_window : ui_->connection_window;
  const bool wall_mode = gallery_window;
  const bool transitioning = gallery_window && ui_->gallery_transition.Active();
  const float compact_width = component->get_minimum_window_width();
  const float compact_height = component->get_minimum_window_height();
#if defined(__APPLE__)
  const bool fullscreen = gallery_window && IsGalleryWindowFullscreen();
  const bool maximized = gallery_window && IsGalleryWindowMaximized();
#else
  const bool fullscreen = window.is_fullscreen();
  const bool maximized = window.is_maximized();
#endif
  if (!transitioning && placement.RecoverSizeMismatch(wall_mode, window.position(), current_size,
                                 window.scale_factor(), window.is_visible(),
                                 window.is_minimized(), fullscreen, maximized,
                                 compact_height, compact_width)) {
    ui_->restore_ticks[gallery_window] = 0;
    const auto target = placement.RestoreSize(wall_mode, window.scale_factor(),
                                               compact_height, compact_width);
    LOG_WARN("DeskHub window size mismatch: wall={} client={}x{} scale={}; restoring={}x{}",
             wall_mode, current_size.width, current_size.height,
             window.scale_factor(), target.width, target.height);
  }
  if (placement.Restoring() && ++ui_->restore_ticks[gallery_window] == 120) {
    const auto target = placement.RestoreSize(wall_mode, window.scale_factor(),
                                            compact_height, compact_width);
    LOG_WARN("DeskHub window restore delayed: wall={} client={}x{} target={}x{} scale={} fullscreen={} maximized={}",
             wall_mode, current_size.width, current_size.height, target.width,
             target.height, window.scale_factor(), fullscreen, maximized);
  }
  if (placement.RestoringNormal()) {
    RestoreWindowGeometry(false, gallery_window);
  } else if (placement.Restoring()) {
    if (placement.FinishRestore(wall_mode, current_size, fullscreen, maximized))
      LOG_INFO("DeskHub window restored: {}; client={}x{} scale={} fullscreen={} maximized={}",
               wall_mode ? "wall" : "connection", current_size.width,
               current_size.height, window.scale_factor(), fullscreen, maximized);
  } else if (window.is_visible() && !window.is_minimized() && !transitioning) {
    placement.Observe(wall_mode, window.position(), current_size, window.scale_factor(),
                      fullscreen, maximized, compact_height, compact_width);
  }
}

void GuiApplication::SyncGallery() {
  using OperationState = SlintUi::BatchOperation::State;
  if (!ui_) return;
  SyncAudioPlayback();
  SyncWindowGeometry(false);
  SyncWindowGeometry(true);
  auto& window = ui_->wall->window();
  const auto current_size = window.size();
  if (ui_->observed_gallery_size &&
      (current_size.width != ui_->observed_gallery_size->width ||
       current_size.height != ui_->observed_gallery_size->height)) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      ReleaseControl();
    // Native resize can redraw before the usual 200ms preview refresh.
    ui_->gallery_synced = {};
  }
  ui_->observed_gallery_size = current_size;
  const bool wall_mode = window.is_visible();
  const bool visible = wall_mode && !window.is_minimized();
  auto& placement = ui_->gallery_window;
  auto& transition = ui_->gallery_transition;
  if (!visible) transition.Cancel();
#if defined(__APPLE__)
  const bool fullscreen = IsGalleryWindowFullscreen();
#else
  const bool fullscreen = window.is_fullscreen();
#endif
  // Apply publishes the requested layout once. A resize notification can
  // still describe the old native state while the fullscreen switch is pending.
  if (wall_mode && !placement.Restoring() && !transition.Active() &&
      fullscreen != ui_->wall->get_gallery_fullscreen()) {
    ReleaseControl();
    ui_->wall->set_gallery_fullscreen(fullscreen);
  }
  auto cursor_shape = RemoteCursorShape::default_cursor;
  if (!ui_->gallery_control_id.empty()) {
    // Only the selected control source owns the wall cursor, including group
    // control. Followers can report different shapes without replacing it.
    auto controlled = FindRemoteSession(ui_->gallery_control_id);
    if (!visible || !controlled || controlled->closing_ ||
        controlled->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      ReleaseControl();
    } else {
      HostPlatform platform;
      {
        std::lock_guard lock(controlled->remote_version_mutex_);
        platform = controlled->remote_platform_;
      }
      ui_->gallery_cursor.Sync(ui_->wall->global<ui::RemoteCursor>(), *controlled, *controlled,
                               controlled->selected_display_, platform, CursorMode::smart,
                               !ui_->pressed_mouse_buttons.empty(), true);
      cursor_shape = ui_->gallery_cursor.shape;
    }
  }
  ui_->wall->set_gallery_remote_cursor_shape(static_cast<int>(cursor_shape));
  const auto now = std::chrono::steady_clock::now();
  const float scale = window.scale_factor();
  // A native fullscreen exit can briefly report an icon-sized client. Keep
  // normal geometry recovery out of the transition until that size settles.
  const bool undersized_normal =
      transition.Active() && !fullscreen && !window.is_maximized() &&
      gallery::WindowState::IsUndersized(current_size, scale,
          ui_->wall->get_minimum_window_height(), ui_->wall->get_minimum_window_width());
  const bool size_valid = current_size.width && current_size.height && !undersized_normal;
  const auto action = transition.Advance(now, current_size.width, current_size.height,
                                         scale, fullscreen, placement.Restoring(), size_valid);
  if (action == gallery::FullscreenTransition::Action::Apply) {
    // Keep previews visible while native resizing and the gallery model catch
    // up. Only input and geometry persistence wait for the window to settle.
    ui_->wall->set_gallery_fullscreen(transition.Target());
#if defined(__APPLE__)
    if (!SetGalleryWindowFullscreen(transition.Target())) {
      ui_->wall->set_gallery_fullscreen(fullscreen);
      transition.Cancel();
    } else
#else
    window.set_fullscreen(transition.Target());
#endif
    {
      placement.wall_fullscreen = transition.Target();
    }
    ui_->gallery_synced = {};
  } else if (action == gallery::FullscreenTransition::Action::TimedOut) {
    LOG_WARN("DeskHub fullscreen transition timed out: target={} fullscreen={} client={}x{} scale={}",
             transition.Target(), fullscreen, current_size.width, current_size.height, scale);
    if (!transition.Target() && undersized_normal && !placement.Restoring()) {
      // Recover with the last valid normal position as well as its size.
      placement.wall_fullscreen = false;
      placement.wall_maximized = false;
      placement.BeginRestore();
      ui_->restore_ticks[true] = 0;
    }
  }
  ui_->wall->set_gallery_transitioning(transition.Active());
  if (!transition.Active() && now - ui_->gallery_synced <
      (visible ? 16ms : 200ms))
    return;
  ui_->gallery_synced = now;
  // Track every group, including devices that have never connected, without
  // replacing the recent-device subscription or starting an interactive probe.
  auto presence_ids = ui_->gallery.Ids();
  for (const auto& [id, _] : owned_account_devices_)
    if (id != client_id_ && !ui_->gallery.Contains(id)) presence_ids.push_back(id);
  std::erase_if(presence_ids, [](const auto& id) { return !gallery::Workspace::ValidId(id); });
  if (gallery_presence_ids_ != presence_ids) {
    gallery_presence_ids_ = presence_ids;
    need_to_send_recent_connections_ = true;
  }
  if (ui_->wall->get_gallery_importing()) {
    // Keep the picker selection and ordering stable when presence changes.
    int available = 0, selected = 0;
    for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
      auto device = *ui_->gallery_recent_model->row_data(i);
      const auto props = device.endpoint.empty() ? nullptr : FindRemoteSession(std::string(device.id));
      const bool online = device.endpoint.empty()
          ? device_presence_cache_.IsOnline(std::string(device.id))
          : props && props->connection_status_ == MiniRtcConnectionConnected && !props->closing_;
      const bool added = ui_->gallery.Contains(std::string(device.id));
      if (device.online != online || device.added != added) {
        device.online = online;
        if (device.added != added) device.selected = added;
        device.added = added;
        ui_->gallery_recent_model->set_row_data(i, device);
      }
      if (!device.added) {
        ++available;
        if (device.selected) ++selected;
      }
    }
    ui_->wall->set_gallery_recent_available(available);
    ui_->wall->set_gallery_recent_selected(selected);
  }
  const auto tr = [this](const char* zh) -> std::string {
    return localization::Literal(zh, localization_language_index_).c_str();
  };
  const auto endpoint = [this](const std::string& id, const std::shared_ptr<RemoteSession>& props) {
    const auto found = ui_->gallery.lan_endpoints.find(id);
    if (found != ui_->gallery.lan_endpoints.end()) return found->second;
    if (props && props->lan_session_) {
      const auto& target = props->lan_session_->target;
      return lan::FormatEndpoint(target.address, target.port);
    }
    return std::string{};
  };
  const auto name = [this, &endpoint](const std::string& id) {
    const auto member = owned_account_devices_.find(id);
    if (member != owned_account_devices_.end() && !member->second.name.empty())
      return member->second.name;
    for (const auto& [_, recent] : recent_connections_)
      if (recent.remote_id == id)
        return settings_.RecentConnectionDisplayName(recent);
    Thumbnail::RecentConnection device{};
    device.remote_id = id;
    const auto props = FindRemoteSession(id);
    if (props) {
      std::lock_guard lock(props->remote_version_mutex_);
      device.remote_host_name = props->remote_host_name_;
    }
    const auto label = settings_.RecentConnectionDisplayName(device);
    return label == id && Thumbnail::IsLanRecordId(id) ? endpoint(id, props) : label;
  };
  if (visible && ui_->wall->get_gallery_network_open() &&
      now - ui_->gallery_network_synced >= 1s) {
    ui_->gallery_network_synced = now;
    // This list follows live connections, independently of the wall's current
    // group and page. Never show saved, queued or still-connecting devices.
    std::vector<std::string> connected_ids;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [id, props] : remote_sessions_)
        if (props && !props->closing_ &&
            props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
          connected_ids.push_back(id);
    }
    std::sort(connected_ids.begin(), connected_ids.end());
    std::vector<ui::GalleryNetworkDevice> devices;
    for (const auto& id : connected_ids) {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ ||
          props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        continue;
      ui::GalleryNetworkDevice device{};
      device.name = UiText(name(props->DeviceRecordId()));
      device.id = UiText(props->lan_session_ ? endpoint(props->DeviceRecordId(), props)
                                             : FormatPeerId(id.c_str()));
      const auto mode = props->lan_session_ ? MiniRtcTraversalP2P : props->traversal_mode_.load();
      device.mode = UiText(mode == MiniRtcTraversalMode::MiniRtcTraversalP2P
          ? tr("直连")
          : mode == MiniRtcTraversalMode::MiniRtcTraversalUnknown
              ? tr("等待统计")
              : tr("中继"));
      device.inbound = device.outbound = device.loss = "—";
      device.video_latency = "—";
      // Prefer the wall's own frame path. An independently displayed stream
      // may still supply a measurement for a device outside the current page.
      auto video_latency = props->gallery_video_latency_->Get(now);
      if (!video_latency) video_latency = props->video_latency_->Get(now);
      if (video_latency) {
        const auto ms = video_latency->average_ms;
        device.video_latency = UiText(ms < 1 ? "<1 ms"
            : std::to_string(static_cast<int>(std::lround(ms))) + " ms");
      }
      const auto video = props->received_video_stats_.Get(now);
      device.resolution = video.width > 0 && video.height > 0
          ? UiText(FormatResolution(video.width, video.height))
          : UiText("—");
      device.fps = video.fps ? UiText(std::to_string(*video.fps) + " FPS") : UiText("—");
      const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
      device.encoder = UiText(codecs.remote_encoder.empty() ? "—" : codecs.remote_encoder);
      device.decoder = UiText(codecs.local_decoder.empty() ? "—" : codecs.local_decoder);
      const bool has_report = props->net_traffic_stats_.HasRecentReport(now);
      const auto stats = props->net_traffic_stats_.Load();
      if (mode == MiniRtcTraversalP2P && has_report) {
        device.local_endpoint = UiText(stats.local_endpoint);
        device.remote_endpoint = UiText(stats.remote_endpoint);
      }
      // Use negotiated transport state, never the local encryption preference.
      // Missing/stale reports cannot confirm either encrypted or plaintext.
      device.encryption_known = has_report;
      device.encryption_enabled = has_report && stats.srtp_active;
      if (mode != MiniRtcTraversalMode::MiniRtcTraversalUnknown && has_report) {
        device.inbound = UiText(FormatBitrate(stats.total_inbound_stats.bitrate));
        device.outbound = UiText(FormatBitrate(stats.total_outbound_stats.bitrate));
        // MiniRTC's total loss is a sum of media fractions, not an aggregate.
        // Report video loss explicitly, and only after receiving video packets.
        if (stats.video_inbound_stats.rtp_packet_count > 0 &&
            std::isfinite(stats.video_inbound_stats.loss_rate)) {
          char loss[24];
          std::snprintf(loss, sizeof(loss), "%.1f%%",
              std::clamp(stats.video_inbound_stats.loss_rate, 0.0f, 1.0f) * 100.0f);
          device.loss = UiText(loss);
        }
      }
      devices.push_back(std::move(device));
    }
    if (ui_->gallery_network_model->row_count() != devices.size())
      ui_->gallery_network_model->set_vector(std::move(devices));
    else
      for (size_t i = 0; i < devices.size(); ++i)
        ui_->gallery_network_model->set_row_data(i, devices[i]);
  }
  // Limit simultaneous operations without keeping a user-facing operation list
  // or operation history. Targets stay fixed when the selection changes.
  int running = std::count_if(
      ui_->batch_operations.begin(), ui_->batch_operations.end(),
      [](const auto& t) { return t.state == OperationState::Running; });
  std::string next_lan_endpoint, next_lan_password;
  bool remember_lan_password = false;
  for (auto& operation : ui_->batch_operations) {
    if (!IdConnectionsAllowed() && operation.action == "connect" &&
        !Thumbnail::IsLanRecordId(operation.id) && operation.state != OperationState::Finished) {
      if (config_center_->IsIpDirectOnly()) {
        operation.state = OperationState::Finished;
        operation.password.reset();
        ui_->wall->set_gallery_notice(UiText(localization::ip_only_id_disabled[localization_language_index_]));
        continue;
      }
      // Keep queued requests intact until the host accepts or rejects the change.
      if (operation.state == OperationState::Queued) continue;
    }
    if (operation.state == OperationState::Queued && running < 4) {
      if (operation.action == "connect" && Thumbnail::IsLanRecordId(operation.id)) {
        if (const auto active = FindRemoteSession(operation.id)) {
          active->wall_managed_ = true;
          MuteRemoteAudio(active);
        } else {
          if (!next_lan_endpoint.empty() || lan_connecting_ || ui_->main->get_lan_open() ||
              ui_->wall->get_lan_open() || ui_->wall->get_connection_pending() ||
              ui_->wall->get_connection_dialog_open())
            continue;
          if (LanAvailable()) {
            if (const auto found = ui_->gallery.lan_endpoints.find(operation.id);
                found != ui_->gallery.lan_endpoints.end()) {
              next_lan_endpoint = found->second;
              if (operation.password) next_lan_password = std::move(*operation.password);
              remember_lan_password = operation.remember_password;
            }
          } else {
            ui_->wall->set_offline_warning(UiText(tr("IP 连接未就绪")));
          }
        }
        operation.state = OperationState::Finished;
        continue;
      }
      if (operation.action == "connect" &&
          session_cleanup_tasks_.count(operation.id))
        continue;
      operation.started = now;
      operation.state = OperationState::Running;
      ++running;
      auto props = FindRemoteSession(operation.id);
      if (operation.action == "connect") {
        if (props && !props->closing_) {
          // A wall connect can reuse an already connected/connecting peer.
          props->wall_managed_ = true;
          MuteRemoteAudio(props);
        }
        const auto status = props ? props->connection_status_.load()
                                  : MiniRtcConnectionStatus::MiniRtcConnectionClosed;
        const bool usable = props && props->peer_ && !props->closing_;
        const bool connecting = usable &&
            (status == MiniRtcConnectionStatus::MiniRtcConnectionConnecting ||
             status == MiniRtcConnectionStatus::MiniRtcConnectionGathering);
        if (!signal_connected_ && !DetachedHostFrontend())
          operation.state = OperationState::Finished;
        else if (!(usable && status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) &&
                 (!connecting || operation.password)) {
          std::string password = operation.password.value_or("");
          bool remember = operation.remember_password;
          if (!operation.password && !owned_account_devices_.count(operation.id))
            for (const auto& [_, recent] : recent_connections_)
              if (recent.lan.address.empty())
                if (recent.remote_id == operation.id) {
                  password = recent.password;
                  remember = recent.remember_password;
                  break;
                }
          // Join itself determines availability. Background probes must never
          // overwrite the interactive page's single pending presence probe.
          ConnectTo(operation.id, password.c_str(), remember, true, true);
          props = FindRemoteSession(operation.id);
          if (props && props->closing_) {
            // ConnectTo retained these credentials in pending_reconnects_.
            operation.password.reset();
            operation.state = OperationState::Queued;
            --running;
            continue;
          }
          operation.password.reset();
        }
      } else if (!props || !props->peer_ ||
                 props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        operation.state = OperationState::Finished;
      } else if (operation.action == "file") {
        if (!transfers_.ProcessSelectedFile(operation.file, props,
                                            props->file_label_, {}, operation.file_id))
          operation.state = OperationState::Finished;
      }
      operation.session = props;
    }
    auto props = operation.session.lock();
    if (props && ui_->gallery_requested_auth == operation.id &&
        props->connection_auth_.Get().password_required) {
      ui_->gallery_auth_id = operation.id;
      ui_->gallery_requested_auth.clear();
      show_connection_status_window_ = true;
    }
    if (operation.state == OperationState::Running ||
        operation.state == OperationState::AwaitingPassword) {
      if (!props || props->closing_)
        operation.state = OperationState::Finished;
      else if (operation.action == "connect") {
        const auto status = props->connection_status_.load();
        const auto auth = props->connection_auth_.Get();
        if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
          operation.state = OperationState::Finished;
        else if (auth.password_required && !auth.validating)
          operation.state = OperationState::AwaitingPassword;
        else if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnecting &&
                 status != MiniRtcConnectionStatus::MiniRtcConnectionGathering && !auth.validating)
          operation.state = OperationState::Finished;
        else if (operation.state == OperationState::AwaitingPassword) {
          operation.state = OperationState::Running;
          operation.started = now;
        } else if (now - operation.started > 30s) {
          operation.state = OperationState::Finished;
          DisconnectSession(operation.id);
        }
      } else if (props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        operation.state = OperationState::Finished;
      else if (operation.action == "file") {
        std::lock_guard lock(props->file_transfer_.file_transfer_list_mutex_);
        const auto& files = props->file_transfer_.file_transfer_list_;
        const auto file = std::find_if(files.begin(), files.end(), [&](const auto& info) {
          return info.file_id == operation.file_id;
        });
        if (file == files.end() ||
            file->status == RemoteSession::FileTransferStatus::Completed ||
            file->status == RemoteSession::FileTransferStatus::Failed ||
            file->status == RemoteSession::FileTransferStatus::Cancelled)
          operation.state = OperationState::Finished;
      }
    }
  }
  std::erase_if(ui_->batch_operations, [](const auto& operation) {
    return operation.state == OperationState::Finished;
  });
  // Opening the shared password dialog can re-enter the UI. Dispatch after
  // removing the queued request, outside iteration over batch_operations.
  if (!next_lan_endpoint.empty())
    ui_->wall->invoke_request_lan_connection(UiText(next_lan_endpoint), UiText(next_lan_password),
                                             remember_lan_password);
  SaveGalleryWindowState();

  auto& wall = ui_->gallery;
  std::unordered_map<std::string, std::string> group_labels;
  for (const auto& member : wall.members) {
    if (member.group.empty()) continue;
    auto& label = group_labels[member.id];
    if (!label.empty()) label += " · ";
    label += member.group;
  }
  std::vector<slint::SharedString> groups{
      UiText(tr("全部设备"))};
  for (const auto& group : wall.groups) groups.push_back(UiText(group));
  const auto old_groups = ui_->wall->get_gallery_groups();
  bool changed_groups = !old_groups || old_groups->row_count() != groups.size();
  if (!changed_groups)
    for (size_t i = 0; i < groups.size(); ++i)
      changed_groups |= old_groups->row_data(i) != groups[i];
  if (changed_groups)
    ui_->wall->set_gallery_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(groups));
  const int group_index = std::clamp(ui_->wall->get_gallery_group_index(), 0,
                                     int(wall.groups.size()));
  auto ids = wall.Ids(group_index == 0 ? "" : wall.groups[group_index - 1]);
  for (const auto& [id, _] : owned_account_devices_) {
    if (id != client_id_ && !ui_->gallery_hidden_active_ids.count(id) && !wall.Contains(id) &&
        (group_index == 0 || wall.MatchesGroup(id, wall.groups[group_index - 1])))
      ids.push_back(id);
  }
  if (group_index == 0) {
    std::shared_lock lock(remote_sessions_mutex_);
    std::vector<std::string> active;
    std::set<std::string> seen(ids.begin(), ids.end());
    for (const auto& [_, props] : remote_sessions_) {
      if (!props || props->closing_) continue;
      const auto& id = props->DeviceRecordId();
      if (!ui_->gallery_hidden_active_ids.count(id) && seen.insert(id).second)
        active.push_back(id);
    }
    std::sort(active.begin(), active.end());
    ids.insert(ids.end(), active.begin(), active.end());
  }
  ids = wall.OrderIds(ids);
  ui_->gallery_ids = ids;
  std::erase_if(wall.selected, [&](const auto& id) {
    return std::find(ids.begin(), ids.end(), id) == ids.end();
  });
  const int columns = std::max(1, ui_->wall->get_gallery_columns());
  const int rows = std::max(1, ui_->wall->get_gallery_rows());
  wall.ResizePage(columns * rows, ids.size());
  // Resizing/fullscreen changes page capacity. Keep the focused device in
  // the page model so the rail shows the other devices on the same page.
  if (!ui_->gallery_focus.empty()) {
    const auto focused = std::find(ids.begin(), ids.end(), ui_->gallery_focus);
    if (focused != ids.end())
      wall.page = std::distance(ids.begin(), focused) / wall.capacity;
    else {
      ReleaseControl();
      ui_->gallery_focus.clear();
    }
  }
  ui_->wall->set_gallery_page(wall.page);
  ui_->wall->set_gallery_pages(
      std::max(1, (int(ids.size()) + wall.capacity - 1) / wall.capacity));
  ui_->wall->set_gallery_count(ids.size());
  int connected = 0, selected_on_page = 0;
  const auto gallery_viewport = visible && !ui_->gallery_focus.empty()
      ? gallery::PreviewResolution::Viewport(
            ui_->wall->get_gallery_video_width(),
            ui_->wall->get_gallery_video_height(), window.scale_factor())
      : gallery::PreviewResolution{};
  const auto gallery_preview_viewport = visible
      ? gallery::PreviewResolution::Viewport(
            ui_->wall->get_gallery_preview_width(),
            ui_->wall->get_gallery_preview_height(), window.scale_factor())
      : gallery::PreviewResolution{};
  std::set<std::string> preview_ids;
  std::vector<ui::GalleryTile> tiles;
  std::vector<VideoLatencyFrame> submitted_previews;
  const auto make_tile = [&](const std::string& id, bool preview) {
    ui::GalleryTile tile{};
    tile.id = UiText(id);
    tile.name = UiText(name(id));
    tile.group_names = UiText(group_labels[id]);
    tile.selected = wall.selected.count(id);
    auto props = FindRemoteSession(id);
    tile.endpoint = UiText(endpoint(id, props));
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id != id) continue;
      tile.host_name = UiText(recent.remote_host_name);
      break;
    }
    if (props && tile.host_name.empty()) {
      std::lock_guard lock(props->remote_version_mutex_);
      tile.host_name = UiText(props->remote_host_name_);
    }
    tile.connected = props &&
                     props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                     !props->closing_;
    const auto online = device_presence_cache_.GetOnline(id);
    const auto member = owned_account_devices_.find(id);
    tile.online = tile.connected || online.value_or(member != owned_account_devices_.end() && member->second.online);
    tile.presence_known = tile.connected || online.has_value() || member != owned_account_devices_.end();
    tile.status = UiText(
        tile.connected ? tr("等待画面")
                       : tr("未连接"));
    const bool queued = !tile.connected && std::any_of(
        ui_->batch_operations.begin(), ui_->batch_operations.end(),
        [&](const auto& operation) {
          return operation.id == id && operation.action == "connect" &&
                 operation.state == OperationState::Queued;
        });
    // A queued retry takes precedence over errors from the previous session.
    if (queued)
      tile.status = UiText(tr("队列中"));
    else if (props && props->connection_auth_.Get().password_required)
      tile.status = UiText(tr("需要密码"));
    else if (props && !tile.connected)
      tile.status = UiText(ConnectionStatusText(
          props->connection_status_.load(), localization_language_index_));
    if (preview && visible && tile.connected) {
      preview_ids.insert(id);
      const auto viewport = ui_->gallery_focus == id
          ? gallery_viewport : gallery_preview_viewport;
      props->gallery_preview_width_ =
          std::max({320, viewport.width, viewport.height});
      std::lock_guard lock(props->gallery_frame_mutex_);
      if (props->gallery_rgba_) {
        auto& cached = ui_->gallery_previews[id];
        if (cached.sequence != props->gallery_sequence_ ||
            cached.session.lock() != props) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(
              props->gallery_width_, props->gallery_height_);
          std::memcpy(pixels.begin(), props->gallery_rgba_->data(),
                      props->gallery_rgba_->size());
          cached.image = slint::Image(std::move(pixels));
          cached.sequence = props->gallery_sequence_;
          cached.session = props;
          submitted_previews.push_back(props->gallery_frame_timing_);
        }
        tile.frame = cached.image;
        tile.has_frame = true;
        tile.stale = now - props->gallery_frame_at_ > 5s;
        tile.status =
            UiText(tile.stale ? tr("画面已停留")
                              : tr("只读预览"));
      }
    }
    return tile;
  };
  for (size_t i = 0; i < ids.size(); ++i) {
    const auto props = FindRemoteSession(ids[i]);
    if (props && props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        !props->closing_) {
      ++connected;
    }
    if (i >= size_t(wall.page * wall.capacity) &&
        i < size_t((wall.page + 1) * wall.capacity)) {
      if (wall.selected.count(ids[i])) ++selected_on_page;
      tiles.push_back(make_tile(ids[i], true));
    }
  }
  if (ui_->gallery_model->row_count() != tiles.size())
    ui_->gallery_model->set_vector(std::move(tiles));
  else
    for (size_t i = 0; i < tiles.size(); ++i)
      ui_->gallery_model->set_row_data(i, tiles[i]);
  ui_->wall->set_gallery_focused(ui_->gallery_focus.empty()
                                     ? ui::GalleryTile{}
                                     : make_tile(ui_->gallery_focus, true));
  // Count each newly submitted image once, including conversion and UI queue
  // time. Slint image submission does not confirm physical screen presentation.
  for (const auto& timing : submitted_previews) timing.MarkSubmitted();
  ui_->wall->set_gallery_connected(connected);
  if (!ui_->wall->get_gallery_adding() && !ui_->wall->get_gallery_importing())
    ui_->wall->set_gallery_notice("");
  ui_->wall->set_gallery_selected(wall.selected.size());
  ui_->wall->set_gallery_hidden_selected(wall.selected.size() -
                                         selected_on_page);
  std::vector<ui::GalleryActionDevice> selected_devices;
  bool selected_audio_available = false, selected_audio_muted = true;
  for (const auto& id : ids)
    if (wall.selected.count(id)) {
      ui::GalleryActionDevice device{};
      device.id = UiText(id);
      device.name = UiText(name(id));
      const auto props = FindRemoteSession(id);
      device.endpoint = UiText(endpoint(id, props));
      device.connected = props && !props->closing_ &&
                         props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
      if (device.connected) {
        selected_audio_available = true;
        selected_audio_muted &= !props->audio_capture_button_pressed_;
      }
      selected_devices.push_back(std::move(device));
    }
  ui_->wall->set_gallery_selected_audio_available(selected_audio_available);
  ui_->wall->set_gallery_selected_audio_muted(selected_audio_available &&
                                             selected_audio_muted);
  if (ui_->gallery_selected_model->row_count() != selected_devices.size())
    ui_->gallery_selected_model->set_vector(std::move(selected_devices));
  else
    for (size_t i = 0; i < selected_devices.size(); ++i) {
      const auto old = *ui_->gallery_selected_model->row_data(i);
      const auto& device = selected_devices[i];
      if (old.id != device.id || old.name != device.name ||
          old.connected != device.connected)
        ui_->gallery_selected_model->set_row_data(i, device);
    }
  auto& pending_previews = ui_->gallery_pending_previews;
  auto& bandwidth_demands = ui_->gallery_bandwidth_demands;
  pending_previews.clear();
  bandwidth_demands.clear();
  {
    std::shared_lock lock(remote_sessions_mutex_);
    pending_previews.reserve(remote_sessions_.size());
    bandwidth_demands.reserve(remote_sessions_.size());
    for (const auto& [id, props] : remote_sessions_) {
      if (!props || props->closing_) continue;
      const auto& gallery_id = props->DeviceRecordId();
      if (!preview_ids.count(gallery_id)) {
        props->gallery_preview_width_ = 0;
        std::unique_lock conversion_lock(props->gallery_conversion_mutex_,
                                         std::try_to_lock);
        if (conversion_lock.owns_lock()) {
          std::vector<unsigned char>().swap(props->gallery_nv12_);
          std::vector<unsigned char>().swap(props->gallery_scaled_);
          std::vector<unsigned char>().swap(props->gallery_scratch_);
        }
        std::lock_guard frame_lock(props->gallery_frame_mutex_);
        props->gallery_rgba_.reset();
      }
      if (props->preview_subscription_supported_ &&
          props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        if (wall_mode && !ui_->gallery_hidden_active_ids.count(gallery_id))
          props->wall_managed_ = true;
        // Keep session quality and audio; wall bandwidth, resolution and
        // cadence requests never overwrite session preferences.
        PreviewSubscription demand;
        {
          std::lock_guard settings_lock(props->video_settings_mutex_);
          demand = PreviewSubscription::Interactive(
              props->video_settings_.quality, props->video_settings_.frame_rate,
              props->video_settings_.preference, props->audio_allowed_.load());
        }
        const bool needs_sync = props->preview_needs_sync_.exchange(false);
        const auto* view = FindStreamView(id);
        const bool stream_visible = std::any_of(ui_->streams.begin(), ui_->streams.end(),
            [&](const auto& item) { return item.second.session == props && item.second.Visible(); });
        const bool stream_needs_video = view && props->stream_window_open_ &&
            (stream_visible || !config_center_->IsPauseVideoWhenMinimized());
        if (props->wall_managed_ && !stream_needs_video)
          wall.stream_settings.ApplyFrameRate(demand, props->preview_fps15_supported_);
        if (!props->high_frame_rate_supported_) demand.frame_rate = std::min(demand.frame_rate, 60);
        if (props->preview_resolution_supported_) {
          const auto wall_viewport = !preview_ids.count(gallery_id)
              ? gallery::PreviewResolution{}
              : ui_->gallery_focus == gallery_id ? gallery_viewport
                                        : gallery_preview_viewport;
          const auto resolution = props->preview_resolution_.Update(
              wall.stream_settings.Resolution(
                  props->wall_managed_, wall_viewport,
                  [&] {
                    gallery::PreviewResolution largest;
                    for (const auto& [_, window] : ui_->streams) {
                      if (window.session != props || !window.Visible()) continue;
                      const auto size = gallery::PreviewResolution::Viewport(
                          window.window->get_video_area_width(), window.window->get_video_area_height(),
                          window.window->window().scale_factor());
                      largest.width = std::max(largest.width, size.width);
                      largest.height = std::max(largest.height, size.height);
                    }
                    return largest;
                  }()),
              now, needs_sync);
          demand.version = 2;
          if (demand.quality != kVideoQualityOriginal || !stream_needs_video) {
            demand.width = resolution.width;
            demand.height = resolution.height;
          }
        }
        if (!preview_ids.count(gallery_id) && !stream_needs_video)
          demand.fps = 0;
        gallery::PreviewBandwidthDemand bandwidth;
        if (props->preview_bandwidth_supported_) {
          const auto profiles = config_center_->GetVideoProfiles(props->device_preference_key_);
          demand.max_bitrate_bps = profiles.bitrate_mbps[demand.preference] * 1'000'000;
          if (props->wall_managed_ && demand.fps > 0) {
            bandwidth = {
                gallery::PreviewBandwidthDemand::Estimate(
                    demand.width, demand.height,
                    demand.fps == 60 ? demand.frame_rate : demand.fps),
                stream_visible || (visible && ui_->gallery_focus == gallery_id)};
            if (*demand.max_bitrate_bps > 0)
              bandwidth.desired_bps = std::min(bandwidth.desired_bps, *demand.max_bitrate_bps);
          }
        }
        bandwidth_demands.push_back(bandwidth);
        pending_previews.push_back({props, demand, needs_sync});
      }
    }
  }
  const auto& allocations = ui_->gallery_bandwidth_allocator.Allocate(
      bandwidth_demands, wall.stream_settings.bandwidth_mbps * 1'000'000);
  for (size_t i = 0; i < pending_previews.size(); ++i) {
    if (bandwidth_demands[i].desired_bps == 0) continue;
    auto& demand = pending_previews[i].demand;
    // Quantize down to avoid resending subscriptions for sub-kbit rounding.
    const int bitrate = allocations[i] / 1000 * 1000;
    const int user_ceiling = demand.max_bitrate_bps.value_or(0);
    demand.max_bitrate_bps = bitrate;
    demand.LimitBitrate(user_ceiling);
    if (!bitrate) demand.fps = 0;
  }
  for (auto& pending : pending_previews) {
    auto& props = pending.props;
    auto& demand = pending.demand;
    std::lock_guard lock(props->video_settings_mutex_);
    const bool acknowledged = props->confirmed_frame_rate_.PreviewAcknowledged(props->preview_request_);
    if (pending.needs_sync || !demand.SameSettings(props->preview_requested_) ||
        (!acknowledged && now - props->preview_request_at_ > 5s)) {
      demand.request_id = ++props->preview_request_;
      if (!demand.request_id) demand.request_id = ++props->preview_request_;
      const auto message = demand.ToJson().dump();
      if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                props->control_data_label_.c_str()) == 0) {
        props->preview_requested_ = demand;
        props->confirmed_frame_rate_.PreviewSent(demand);
      }
      props->preview_request_at_ = now;
    }
  }
  // Reuse capacity without retaining disconnected sessions between refreshes.
  pending_previews.clear();
  std::erase_if(ui_->gallery_previews, [&](const auto& item) {
    return !preview_ids.count(item.first);
  });
}

void GuiApplication::Cleanup() {
  // Deactivate queued presentation work before sessions/renderers are released.
  // This covers every platform: the wakeup may be invoked from a decoder thread
  // that outlives the window.
  video_present_enabled_.store(false, std::memory_order_relaxed);
  std::atomic_store_explicit(&captured_keyboard_wakeup_,
      std::shared_ptr<const std::function<void()>>{}, std::memory_order_release);
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::shared_ptr<const std::function<void()>>{}, std::memory_order_release);
#if defined(__APPLE__)
  if (ui_) ui_->video_scheduler.Stop();
#endif
  BeginShutdown();
  while (!ShutdownDrained())
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  virtual_microphone_.Close();
  remote_input_.Stop();
#if _WIN32
  windows_rdp_handoff_allowed_->store(false, std::memory_order_relaxed);
  windows_rdp_handoff_connected_->store(false, std::memory_order_relaxed);
  if (windows_service_worker_) windows_service_worker_->Reset();
#endif
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().BindSettings(nullptr, {}, {});
#endif
  if (!ui_) {
    SDL_Quit();
    return;
  }
  ui_->file_dialog_lifetime.reset();
#if _WIN32
  CancelReceiveFolderDialog();
#endif
#if defined(__APPLE__)
  CancelNativeFileDialog();
#endif
  SaveGalleryWindowState();
#if defined(__APPLE__)
  SetGalleryWindowFullscreen(false);
#endif
  ui_->wall->hide();
  for (auto& [_, notification] : ui_->transfer_notifications)
    if (notification.window) (*notification.window)->hide();
  ui_->transfer_notifications.clear();
  if (ui_->clipboard_notification) (*ui_->clipboard_notification)->hide();
  ui_->clipboard_notification.reset();
  ui_->timer.stop();
  ui_->video_timer.stop();
#if _WIN32 && CROSSDESK_PORTABLE
  JoinPortableWindowsServiceInstallThread();
#endif
  privacy_.Disable();
  clipboard_.Shutdown();
  ReleaseControl();
  keyboard_.ReleaseAllRemotePressedKeys("application_exit");
  devices_.DestroyDevices();
  privacy_.Shutdown();
  HandleScreenLock();
  devices_.DestroyFactories();
  CloseAllRemoteSessions();
  WaitForSessionCleanup();
  devices_.DestroyAudioOutput();
  for (auto& [_, view] : ui_->streams) view.SaveSize(*config_center_);
  ui_->streams.clear();
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  if (ui_->tray) {
    ui_->tray->RemoveTrayIcon();
    ui_->tray.reset();
  }
#endif
  ui_.reset();
  if (update_checker_) {
    update_checker_->Stop();
  }
#if CROSSDESK_HAS_UPDATER
  updater_.reset();
#endif
  SDL_Quit();
}

}  // namespace crossdesk
