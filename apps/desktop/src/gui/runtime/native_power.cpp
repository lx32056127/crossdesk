#include "runtime/desktop_power_control.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace crossdesk {
bool NativePowerSupported() {
#ifdef _WIN32
  DWORD session = 0;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !session) return false;
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  alignas(TOKEN_USER) unsigned char user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
  DWORD length = 0;
  const bool interactive = GetTokenInformation(token, TokenUser, user, sizeof(user), &length) &&
      !IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, WinLocalSystemSid);
  CloseHandle(token);
  return interactive;
#else
  return false;
#endif
}
std::string ExecuteNativePower(std::string_view action) {
  if (!NativePowerSupported()) return "interactive_windows_required";
#ifdef _WIN32
  if (action == "lock") return LockWorkStation() ? "" : "lock_failed";
  if (action != "shutdown" && action != "restart") return "invalid_action";
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return "privilege_required";
  TOKEN_PRIVILEGES request{}, previous{};
  DWORD length = sizeof(previous);
  bool accepted = false;
  if (LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege", &request.Privileges[0].Luid)) {
    request.PrivilegeCount = 1;
    request.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    const bool adjusted = AdjustTokenPrivileges(token, FALSE, &request, sizeof(previous), &previous, &length);
    if (adjusted && GetLastError() == ERROR_SUCCESS) {
      // Do not force applications closed: unsaved work may veto shutdown.
      accepted = ExitWindowsEx(action == "restart" ? EWX_REBOOT : EWX_POWEROFF,
          SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
    }
    if (adjusted) AdjustTokenPrivileges(token, FALSE, &previous, 0, nullptr, nullptr);
  }
  CloseHandle(token);
  return accepted ? "" : "power_request_failed";
#else
  return "unsupported";
#endif
}
}  // namespace crossdesk
