#include "updater/update_platform.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <sddl.h>
#include <aclapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace crossdesk::updater {
namespace {
bool resume_service = false;
using ScopedHandle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr DWORD kInstallerTimeoutMs = 5 * 60 * 1000;
constexpr DWORD kElevatedHelperTimeoutMs = 15 * 60 * 1000;

std::wstring Wide(const std::string& text) { return fs::u8path(text).wstring(); }

std::wstring Quote(const std::wstring& value) {
  std::wstring result = L"\"";
  unsigned slashes = 0;
  for (wchar_t c : value) {
    if (c == L'\\') { ++slashes; continue; }
    result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
    slashes = 0;
    result += c;
  }
  result.append(slashes * 2, L'\\');
  return result + L"\"";
}

std::wstring Arguments(const std::vector<std::string>& args) {
  std::wstring result;
  for (const auto& argument : args) {
    if (!result.empty()) result += L' ';
    result += Quote(Wide(argument));
  }
  return result;
}

std::wstring Normalized(const fs::path& path) {
  auto value = fs::weakly_canonical(path).wstring();
  std::transform(value.begin(), value.end(), value.begin(), towlower);
  return value;
}

std::wstring LockName(const fs::path& app) {
  return L"Global\\CrossDeskUpdate-" + Wide(Sha256(fs::path(Normalized(app)).u8string()));
}

bool ServiceMatches(SC_HANDLE service, const SERVICE_STATUS_PROCESS& status,
                    const fs::path& directory) {
  // CrossDeskService is machine-wide, but the session markers are scoped to
  // the installation. Check both SCM configuration and the actual image: the
  // registration may have changed since this service process was started.
  const auto expected = Normalized(directory / L"crossdesk_service.exe");
  alignas(QUERY_SERVICE_CONFIGW) BYTE buffer[8192];
  auto config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer);
  DWORD bytes = 0;
  if (!QueryServiceConfigW(service, config, sizeof(buffer), &bytes)) return false;
  int argc = 0;
  auto args = CommandLineToArgvW(config->lpBinaryPathName, &argc);
  if (!args) return false;
  const fs::path registered = argc ? args[0] : L"";
  LocalFree(args);
  if (registered.empty() || Normalized(registered) != expected) return false;
  if (status.dwCurrentState == SERVICE_STOPPED) return true;
  if (!status.dwProcessId) return false;
  ScopedHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, status.dwProcessId),
                       CloseHandle);
  wchar_t path[32768];
  DWORD length = 32768;
  return process && QueryFullProcessImageNameW(process.get(), 0, path, &length) &&
         Normalized(fs::path(std::wstring(path, length))) == expected;
}

void CheckOrStopService(const fs::path& directory, bool stop) {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) throw std::runtime_error("Cannot query CrossDesk service");
  SC_HANDLE service = OpenServiceW(manager, L"CrossDeskService",
      SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  const DWORD error = GetLastError();
  CloseServiceHandle(manager);
  if (!service) {
    if (error == ERROR_SERVICE_DOES_NOT_EXIST) return;
    throw std::runtime_error("Cannot open CrossDesk service");
  }
  std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)>
      guard(service, CloseServiceHandle);
  SERVICE_STATUS_PROCESS status{};
  DWORD bytes = 0;
  if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
      reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes))
    throw std::runtime_error("Cannot query CrossDesk service state");
  if (!ServiceMatches(service, status, directory))
    throw std::runtime_error("CrossDesk service does not match this installation");
  if (!stop) return;
  DWORD enabled = 0;
  DWORD size = sizeof(enabled);
  const bool unattended = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\CrossDesk\\Unattended",
      L"Enabled", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &enabled, &size) == ERROR_SUCCESS &&
      enabled == 1;
  // A failed installer may have restarted the service. A second stop for
  // rollback must not forget that the original installation was running.
  resume_service = resume_service || unattended || status.dwCurrentState == SERVICE_RUNNING ||
                   status.dwCurrentState == SERVICE_START_PENDING;
  SERVICE_STATUS ignored{};
  if (status.dwCurrentState != SERVICE_STOPPED && status.dwCurrentState != SERVICE_STOP_PENDING &&
      !ControlService(service, SERVICE_CONTROL_STOP, &ignored)) {
    throw std::runtime_error("Cannot stop CrossDesk service");
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (std::chrono::steady_clock::now() < deadline) {
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes)) break;
    if (status.dwCurrentState == SERVICE_STOPPED) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  throw std::runtime_error("CrossDesk service did not stop");
}
}  // namespace

fs::path ExecutablePath() {
  wchar_t buffer[32768];
  const DWORD size = GetModuleFileNameW(nullptr, buffer, 32768);
  if (!size || size >= 32768) throw std::runtime_error("Cannot locate executable");
  return fs::path(std::wstring(buffer, size));
}

fs::path HelperPath(const fs::path& application) {
  return application.parent_path() / L"crossdesk_updater.exe";
}

bool SupportedInstallation(const fs::path& application) {
  // Only the installer owns this value. Portable/development directories cannot
  // become destinations for an elevated update.
  wchar_t directory[32768];
  DWORD bytes = sizeof(directory);
  if (RegGetValueW(HKEY_LOCAL_MACHINE,
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\CrossDesk",
      L"InstallLocation", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr,
      directory, &bytes) != ERROR_SUCCESS) return false;
  return Normalized(fs::path(directory) / L"CrossDesk.exe") == Normalized(application) &&
         fs::is_regular_file(HelperPath(application));
}

bool IsPrivileged() {
  SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
  PSID admins = nullptr;
  BOOL member = FALSE;
  if (AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
      DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins)) {
    CheckTokenMembership(nullptr, admins, &member);
    FreeSid(admins);
  }
  return member != FALSE;
}

fs::path PrivateDirectory() {
  PWSTR base = nullptr;
  if (FAILED(SHGetKnownFolderPath(IsPrivileged() ? FOLDERID_ProgramData : FOLDERID_LocalAppData,
      0, nullptr, &base))) throw std::runtime_error("Cannot locate update storage");
  const fs::path directory = fs::path(base) / (L"CrossDesk-update-" + Wide(RandomId()));
  CoTaskMemFree(base);
  std::wstring acl = IsPrivileged() ? L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
                                    : L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
  if (!IsPrivileged()) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
      throw std::runtime_error("Cannot read update owner");
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> data(bytes);
    const BOOL ok = GetTokenInformation(token, TokenUser, data.data(), bytes, &bytes);
    CloseHandle(token);
    if (!ok) throw std::runtime_error("Cannot read update owner");
    PWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid))
      throw std::runtime_error("Cannot format update owner");
    acl += L"(A;OICI;FA;;;" + std::wstring(sid) + L")";
    LocalFree(sid);
  }
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1,
      &descriptor, nullptr)) throw std::runtime_error("Cannot protect update storage");
  SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
  const BOOL created = CreateDirectoryW(directory.c_str(), &attributes);
  LocalFree(descriptor);
  if (!created) throw std::runtime_error("Cannot create private update directory");
  return directory;
}

bool OwnedJobDirectory(const fs::path& job) {
  if (!IsPrivileged()) return true;
  // Elevated coordinators only write to a directory owned by Administrators,
  // never a caller-controlled directory with reparse points or writable ACLs.
  PSID owner = nullptr;
  PACL acl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (GetNamedSecurityInfoW(job.c_str(), SE_FILE_OBJECT,
      OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
      &owner, nullptr, &acl, nullptr, &descriptor) != ERROR_SUCCESS) return false;
  bool safe = owner && IsWellKnownSid(owner, WinBuiltinAdministratorsSid) && acl;
  for (DWORD i = 0; safe && i < acl->AceCount; ++i) {
    void* raw = nullptr;
    if (!GetAce(acl, i, &raw)) { safe = false; break; }
    const auto ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
        (!IsWellKnownSid(&ace->SidStart, WinBuiltinAdministratorsSid) &&
         !IsWellKnownSid(&ace->SidStart, WinLocalSystemSid))) safe = false;
  }
  LocalFree(descriptor);
  return safe;
}

static std::shared_ptr<void> LaunchProcess(const fs::path& executable,
                                           const std::vector<std::string>& arguments) {
  auto command = Quote(executable.wstring()) + L" " + Arguments(arguments);
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  const auto cwd = executable.parent_path();
  if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
      CREATE_NO_WINDOW, nullptr, cwd.c_str(), &startup, &process))
    throw std::runtime_error("Cannot start update process");
  CloseHandle(process.hThread);
  return {process.hProcess, [](void* value) { CloseHandle(value); }};
}

void Launch(const fs::path& executable, const std::vector<std::string>& arguments) {
  LaunchProcess(executable, arguments);
}

int Run(const fs::path& executable, const std::vector<std::string>& arguments, bool elevate) {
  const auto parameters = Arguments(arguments);
  const auto cwd = executable.parent_path();
  SHELLEXECUTEINFOW execution{sizeof(execution)};
  execution.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  execution.lpVerb = elevate ? L"runas" : L"open";
  execution.lpFile = executable.c_str();
  execution.lpParameters = parameters.c_str();
  execution.lpDirectory = cwd.c_str();
  execution.nShow = SW_HIDE;
  if (!ShellExecuteExW(&execution) || !execution.hProcess)
    throw std::runtime_error("Installation authorization was cancelled or could not start");
  ScopedHandle helper(execution.hProcess, CloseHandle);
  // Only the elevated helper owns the installer job and SCM recovery. Never
  // abandon it and launch another GUI over a potentially active file writer.
  if (WaitForSingleObject(helper.get(), kElevatedHelperTimeoutMs) != WAIT_OBJECT_0)
    return kInstallerNotStopped;
  DWORD code = 1;
  if (!GetExitCodeProcess(helper.get(), &code)) return kInstallerNotStopped;
  return static_cast<int>(code);
}

int RunElevated(const fs::path& executable, const fs::path& job) {
  return Run(executable, {"--install", job.u8string()}, true);
}

void WaitForApplicationExit(const fs::path& application) {
  // Independent last check in the privileged process, before touching SCM.
  if (!MaintenanceActive(application) || RemoteSessionActive(application))
    throw std::runtime_error("Cannot stop the host without exclusive update access");
  CheckOrStopService(application.parent_path(), true);
  const auto expected = Normalized(application);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
  do {
    bool running = false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot enumerate application processes");
    PROCESSENTRY32W entry{sizeof(entry)};
    if (Process32FirstW(snapshot, &entry)) do {
      if (_wcsicmp(entry.szExeFile, application.filename().c_str()) != 0) continue;
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                   FALSE, entry.th32ProcessID);
      if (!process) { running = true; continue; }
      wchar_t image[32768];
      DWORD size = 32768;
      if (!QueryFullProcessImageNameW(process, 0, image, &size)) running = true;
      else if (Normalized(fs::path(std::wstring(image, size))) == expected &&
               WaitForSingleObject(process, 0) == WAIT_TIMEOUT) running = true;
      CloseHandle(process);
    } while (Process32NextW(snapshot, &entry));
    CloseHandle(snapshot);
    if (!running) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  } while (std::chrono::steady_clock::now() < deadline);
  throw std::runtime_error("CrossDesk is still running in this or another session");
}

void BackupRuntime(const fs::path& stage, const fs::path& application) {
  // NSIS overwrites files in place. Take a private snapshot while the GUI
  // and host are still available; do not copy profiles, credentials or logs.
  CheckOrStopService(application.parent_path(), false);
  const auto backup = stage / L"runtime";
  if (!fs::create_directory(backup)) throw std::runtime_error("Cannot prepare runtime backup");
  for (const auto& entry : fs::directory_iterator(application.parent_path())) {
    const auto file = entry.path().filename();
    if (_wcsicmp(file.extension().c_str(), L".dll") != 0 &&
        _wcsicmp(file.c_str(), L"CrossDesk.exe") != 0 &&
        _wcsicmp(file.c_str(), L"crossdesk_updater.exe") != 0 &&
        _wcsicmp(file.c_str(), L"crossdesk_service.exe") != 0 &&
        _wcsicmp(file.c_str(), L"crossdesk_session_helper.exe") != 0 &&
        _wcsicmp(file.c_str(), L"crossdesk_privacy_cursor_helper.exe") != 0) continue;
    const auto attributes = GetFileAttributesW(entry.path().c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
      throw std::runtime_error("Invalid installed runtime file");
    fs::copy_file(entry.path(), backup / file);
  }
  if (!fs::is_regular_file(backup / application.filename()))
    throw std::runtime_error("Missing application backup");
}

static void RestoreRuntime(const fs::path& backup, const fs::path& directory) {
  CheckOrStopService(directory, true);  // NSIS may already have restarted it.
  bool restored = true;
  for (const auto& entry : fs::directory_iterator(backup)) {
    const auto target = directory / entry.path().filename();
    // Unmodified DLLs may still be mapped by other programs. Comparing the
    // full contents avoids replacing them or treating a sharing lock as damage.
    if (SameFileContents(entry.path(), target)) continue;
    // Stage beside the destination, including on installations outside C:.
    // ReplaceFile preserves the installed ACL. Keep the full private snapshot
    // until all replacements have succeeded, even if one target remains busy.
    const auto temporary = directory / (L".restore-" + Wide(RandomId()));
    if (!CopyFileW(entry.path().c_str(), temporary.c_str(), TRUE)) {
      restored = false;
      continue;
    }
    bool replaced = false;
    for (int attempt = 0; attempt < 3 && !replaced; ++attempt) {
      if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(250));
      replaced = ReplaceFileW(target.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr) ||
                 (GetLastError() == ERROR_FILE_NOT_FOUND &&
                  MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH));
    }
    if (!replaced) {
      DeleteFileW(temporary.c_str());
      restored = false;
    }
  }
  if (!restored) throw std::runtime_error("Cannot restore CrossDesk runtime files");
}

static bool JobEmpty(HANDLE job) {
  JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
  return QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info,
                                   sizeof(info), nullptr) && info.ActiveProcesses == 0;
}

void InstallPackage(const fs::path& package, const fs::path& application) {
  // Scope the watchdog to our own NSIS process tree, including ExecWait
  // children. The SCM service is not a child and is restored separately.
  ScopedHandle job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                       &limits, sizeof(limits)))
    throw std::runtime_error("Cannot supervise CrossDesk installer");
  // NSIS requires /D to be the final argument, without quotes around its value.
  std::wstring command = Quote(package.wstring()) + L" /S /CROSSDESK_UPDATE /D=" +
                         application.parent_path().wstring();
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  const auto cwd = package.parent_path();
  if (!CreateProcessW(package.c_str(), command.data(), nullptr, nullptr, FALSE,
      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, cwd.c_str(), &startup, &process))
    throw std::runtime_error("Cannot start CrossDesk installer");
  ScopedHandle installer(process.hProcess, CloseHandle);
  ScopedHandle thread(process.hThread, CloseHandle);
  if (!AssignProcessToJobObject(job.get(), installer.get()) ||
      ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
    TerminateProcess(installer.get(), 1);  // No installer code has run.
    throw std::runtime_error("Cannot supervise CrossDesk installer");
  }
  const auto wait = WaitForSingleObject(installer.get(), kInstallerTimeoutMs);
  DWORD code = 1;
  if (wait == WAIT_OBJECT_0 && GetExitCodeProcess(installer.get(), &code) && code == 0) {
    // Some ExecWait children may still be completing process teardown.
    const auto grace = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < grace) {
      if (JobEmpty(job.get())) {
        // A package whose service cannot start is not a usable upgrade.
        // Fall back while we still hold maintenance and the private snapshot.
        try { RestoreServices(); return; } catch (const std::exception&) { break; }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  // Termination is asynchronous. Do not touch the installation until even
  // the installer's last child has actually exited.
  RecoverFailedInstaller({
      [&] {
        if (!JobEmpty(job.get())) TerminateJobObject(job.get(), ERROR_TIMEOUT);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!JobEmpty(job.get())) {
          if (std::chrono::steady_clock::now() >= deadline) return false;
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return true;
      },
      [&] { RestoreRuntime(package.parent_path() / L"runtime", application.parent_path()); }});
}

void RestoreServices() {
  if (!resume_service) return;
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) throw std::runtime_error("Cannot reopen service manager after update");
  SC_HANDLE service = OpenServiceW(manager, L"CrossDeskService", SERVICE_START | SERVICE_QUERY_STATUS);
  CloseServiceHandle(manager);
  if (!service) throw std::runtime_error("Cannot reopen CrossDesk service after update");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  SERVICE_STATUS status{};
  int attempts = 0;
  while (std::chrono::steady_clock::now() < deadline && QueryServiceStatus(service, &status)) {
    if (status.dwCurrentState == SERVICE_RUNNING) {
      CloseServiceHandle(service);
      resume_service = false;
      return;
    }
    if (status.dwCurrentState == SERVICE_STOPPED) {
      if (++attempts > 3) break;
      if (!StartServiceW(service, 0, nullptr)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING && error != ERROR_SERVICE_DATABASE_LOCKED &&
            error != ERROR_SERVICE_REQUEST_TIMEOUT) break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
  CloseServiceHandle(service);
  throw std::runtime_error("CrossDesk service did not resume after update");
}

std::vector<std::string> RestartArguments() {
  int count = 0;
  auto args = CommandLineToArgvW(GetCommandLineW(), &count);
  if (!args) throw std::runtime_error("Cannot determine CrossDesk launch mode");
  bool tray = false;
  for (int i = 1; i < count; ++i)
    if (wcscmp(args[i], L"--autostart") == 0) tray = true;
  LocalFree(args);
  if (tray) return {"--autostart"};
  return {};
}

void Restart(const fs::path& application, const std::vector<std::string>& arguments) {
  // Never turn the service account into an interactive GUI. The SCM and
  // service monitor relaunch the host with fresh stop/lifetime handles.
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    throw std::runtime_error("Cannot determine update account");
  alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
  DWORD bytes = 0;
  const BOOL queried = GetTokenInformation(token, TokenUser, user, sizeof(user), &bytes);
  CloseHandle(token);
  if (!queried) throw std::runtime_error("Cannot determine update account");
  if (IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, WinLocalSystemSid)) return;
  if (!arguments.empty() && (arguments.size() != 1 || arguments.front() != "--autostart"))
    throw std::runtime_error("Invalid update restart arguments");
  // Retry a transient launch failure or an early crash, never start a second
  // instance over a slow startup, a locked desktop, or an intentional exit.
  for (int attempt = 1; ; ++attempt) {
    try {
      const auto process = LaunchProcess(application, arguments);
      if (WaitForSingleObject(process.get(), 3000) != WAIT_OBJECT_0) return;
      DWORD code = 0;
      if (GetExitCodeProcess(process.get(), &code) && !code) return;
      throw std::runtime_error("CrossDesk exited during startup: " + std::to_string(code));
    } catch (const std::runtime_error&) {
      if (attempt >= 3) throw;
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
  }
}

std::shared_ptr<void> PinHelper(const fs::path& helper) {
  HANDLE handle = CreateFileW(helper.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock update helper");
  return {handle, [](void* value) { CloseHandle(value); }};
}

MaintenanceLock::MaintenanceLock(const fs::path& application) {
  HANDLE mutex = CreateMutexExW(nullptr, LockName(application).c_str(), 0, SYNCHRONIZE);
  const DWORD error = GetLastError();
  if (!mutex || error == ERROR_ALREADY_EXISTS) {
    if (mutex) CloseHandle(mutex);
    throw std::runtime_error("An update is already running");
  }
  handle_ = reinterpret_cast<std::intptr_t>(mutex);
}
MaintenanceLock::~MaintenanceLock() {
  if (handle_ != -1) CloseHandle(reinterpret_cast<HANDLE>(handle_));
}
static bool MarkerExists(const std::wstring& name) {
  HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
  if (mutex) { CloseHandle(mutex); return true; }
  return GetLastError() != ERROR_FILE_NOT_FOUND;
}

bool MaintenanceActive(const fs::path& application) {
  return MarkerExists(LockName(application));
}

std::shared_ptr<void> PinMaintenance(const fs::path& application) {
  // The optional elevated helper must keep admissions blocked even if its
  // coordinator crashes or times out during installation.
  HANDLE handle = OpenMutexW(SYNCHRONIZE, FALSE, LockName(application).c_str());
  if (!handle) throw std::runtime_error("Cannot retain update maintenance");
  return {handle, [](void* value) { CloseHandle(value); }};
}

bool RemoteSessionActive(const fs::path& application) {
  return MarkerExists(LockName(application) + L"-sessions");
}

std::shared_ptr<void> TryHoldRemoteSession(const fs::path& application) {
  // Publish first, then check maintenance. The coordinator acquires maintenance
  // before the GUI's last session check, so at least one side sees the other.
  const auto name = LockName(application);
  HANDLE handle = CreateMutexExW(nullptr, (name + L"-sessions").c_str(), 0, SYNCHRONIZE);
  if (!handle) throw std::runtime_error("Cannot publish remote session activity");
  std::shared_ptr<void> lease(handle, [](void* value) { CloseHandle(value); });
  if (MarkerExists(name)) return {};
  return lease;
}
}  // namespace crossdesk::updater
