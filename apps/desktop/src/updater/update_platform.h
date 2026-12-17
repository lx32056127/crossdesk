/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UPDATE_PLATFORM_H_
#define _UPDATE_PLATFORM_H_

#include "updater/update_core.h"
#include <memory>
#include <stdexcept>
#include <vector>

namespace crossdesk::updater {
fs::path ExecutablePath();
fs::path HelperPath(const fs::path& application);
bool SupportedInstallation(const fs::path& application);
bool IsPrivileged();
bool OwnedJobDirectory(const fs::path& job);
void Launch(const fs::path& executable, const std::vector<std::string>& arguments);
int Run(const fs::path& executable, const std::vector<std::string>& arguments,
        bool elevate = false);
int RunElevated(const fs::path& executable, const fs::path& job);
void WaitForApplicationExit(const fs::path& application);
void InstallPackage(const fs::path& package, const fs::path& application);
std::vector<std::string> RestartArguments();
void Restart(const fs::path& application, const std::vector<std::string>& arguments);
void RestoreServices();
// Pin relocated helper files against changes during elevation (Windows).
std::shared_ptr<void> PinHelper(const fs::path& helper);

class MaintenanceLock {
 public:
  explicit MaintenanceLock(const fs::path& application);
  ~MaintenanceLock();
  MaintenanceLock(const MaintenanceLock&) = delete;
  MaintenanceLock& operator=(const MaintenanceLock&) = delete;
 private:
  std::intptr_t handle_ = -1;
#ifndef _WIN32
  int status_reader_ = -1;
#endif
};
bool MaintenanceActive(const fs::path& application);

// These codes also cross the optional Windows UAC process boundary.
constexpr int kInstallerNotStopped = 3;
constexpr int kRuntimeRestoreFailed = 4;
constexpr int kRuntimeRestored = 5;
struct WindowsInstallError : std::runtime_error {
  WindowsInstallError(int status, const char* message) : std::runtime_error(message), code(status) {}
  int code;
};
// Keep the safety decision separate from the Win32 operations, so tests can
// exercise timeouts without executing an installer or touching SCM.
struct InstallerRecovery {
  std::function<bool()> stop_and_drain;
  std::function<void()> restore_runtime;
};
[[noreturn]] inline void RecoverFailedInstaller(const InstallerRecovery& recovery) {
  if (!recovery.stop_and_drain())
    throw WindowsInstallError(kInstallerNotStopped, "Cannot confirm installer shutdown");
  try {
    recovery.restore_runtime();
  } catch (const std::exception&) {
    throw WindowsInstallError(kRuntimeRestoreFailed, "Cannot restore the previous CrossDesk runtime");
  }
  throw WindowsInstallError(kRuntimeRestored, "Installation failed; previous runtime restored");
}
#ifdef _WIN32
void BackupRuntime(const fs::path& stage, const fs::path& application);
std::shared_ptr<void> PinMaintenance(const fs::path& application);
// The persistent host may own sessions that are not mirrored to this GUI.
std::shared_ptr<void> TryHoldRemoteSession(const fs::path& application);
bool RemoteSessionActive(const fs::path& application);
#endif
}  // namespace crossdesk::updater

#endif
