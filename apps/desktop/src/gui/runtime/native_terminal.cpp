#include "runtime/terminal_process.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#endif

namespace crossdesk {
namespace {
#ifdef _WIN32
struct ConPty {
  using Create = HRESULT(WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
  using Resize = HRESULT(WINAPI*)(HPCON, COORD);
  using Close = void(WINAPI*)(HPCON);
  HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
  Create create = reinterpret_cast<Create>(GetProcAddress(kernel, "CreatePseudoConsole"));
  Resize resize = reinterpret_cast<Resize>(GetProcAddress(kernel, "ResizePseudoConsole"));
  Close close = reinterpret_cast<Close>(GetProcAddress(kernel, "ClosePseudoConsole"));
};
const ConPty& Api() { static const ConPty api; return api; }
void CloseHandleIf(HANDLE& handle) { if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle); handle = nullptr; }

class Process final : public TerminalProcess {
 public:
  ~Process() override {
    closing_ = true; ready_.notify_all();
    // Closing the job terminates the complete process tree, not just the shell.
    CloseHandleIf(job_);
    if (writer_.joinable()) { CancelSynchronousIo(writer_.native_handle()); writer_.join(); }
    if (monitor_.joinable()) monitor_.join();
    else if (pty_) { Api().close(pty_); pty_ = nullptr; }
    if (reader_.joinable()) { CancelSynchronousIo(reader_.native_handle()); reader_.join(); }
    CloseHandleIf(input_); CloseHandleIf(output_); CloseHandleIf(process_); CloseHandleIf(primary_thread_);
  }
  bool Start(std::string_view shell, int columns, int rows) {
    HANDLE child_input = nullptr, child_output = nullptr;
    if (!CreatePipe(&child_input, &input_, nullptr, 0)) return false;
    if (!CreatePipe(&output_, &child_output, nullptr, 0)) { CloseHandleIf(child_input); return false; }
    const auto created = Api().create({SHORT(columns), SHORT(rows)}, child_input, child_output, 0, &pty_);
    CloseHandleIf(child_input); CloseHandleIf(child_output);
    if (FAILED(created)) return false;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) return false;
    const bool configured = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
        pty_, sizeof(pty_), nullptr, nullptr) != FALSE;
    std::array<wchar_t, 32768> system{};
    const auto length = GetSystemDirectoryW(system.data(), DWORD(system.size()));
    const std::wstring directory = length && length < system.size() ? std::wstring(system.data(), length) : L"";
    const std::wstring executable = directory + (shell == "cmd" ? L"\\cmd.exe" : L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    std::wstring command = L"\"" + executable + (shell == "cmd" ? L"\" /d /q" : L"\" -NoLogo -NoProfile");
    STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup); startup.lpAttributeList = attributes;
    PROCESS_INFORMATION info{};
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    const bool launched = configured && !directory.empty() && job_ &&
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
            nullptr, directory.c_str(), &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(attributes);
    if (!launched) return false;
    process_ = info.hProcess; primary_thread_ = info.hThread;
    if (!AssignProcessToJobObject(job_, process_)) {
      TerminateProcess(process_, 1); return false;
    }
    // Drain before resuming: ConPTY can block closing if its output is unread.
    reader_ = std::thread([this] {
      std::array<char, 8192> buffer;
      DWORD count = 0;
      while (ReadFile(output_, buffer.data(), DWORD(buffer.size()), &count, nullptr) && count) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [&] { return closing_ || output_bytes_.size() + count <= kBufferLimit; });
        if (!closing_) output_bytes_.append(buffer.data(), count);
      }
      output_done_ = true;
    });
    writer_ = std::thread([this] {
      for (;;) {
        std::string bytes;
        {
          std::unique_lock lock(mutex_);
          ready_.wait(lock, [&] { return closing_ || ended_ || !input_bytes_.empty(); });
          if (closing_ || ended_) break;
          bytes.swap(input_bytes_);
        }
        size_t offset = 0;
        while (offset < bytes.size() && !closing_) {
          DWORD count = 0;
          if (!WriteFile(input_, bytes.data() + offset, DWORD(bytes.size() - offset), &count, nullptr) || !count) {
            io_failed_ = true; return;
          }
          offset += count;
        }
      }
    });
    monitor_ = std::thread([this] {
      WaitForSingleObject(process_, INFINITE);
      DWORD code = 1; GetExitCodeProcess(process_, &code); exit_code_ = int(code); ended_ = true;
      ready_.notify_all();
      std::lock_guard lock(pty_mutex_);
      Api().close(pty_); pty_ = nullptr;
    });
    const auto resumed = ResumeThread(primary_thread_);
    CloseHandleIf(primary_thread_);
    return resumed != DWORD(-1);
  }
  bool Write(std::string_view bytes) override {
    std::lock_guard lock(mutex_);
    if (closing_ || ended_ || io_failed_ || bytes.size() > kBufferLimit - input_bytes_.size()) return false;
    input_bytes_.append(bytes); ready_.notify_all(); return true;
  }
  std::string Read(size_t limit) override {
    std::lock_guard lock(mutex_);
    const auto count = std::min(limit, output_bytes_.size());
    auto bytes = output_bytes_.substr(0, count); output_bytes_.erase(0, count); ready_.notify_all(); return bytes;
  }
  bool Resize(int columns, int rows) override {
    std::unique_lock lock(pty_mutex_, std::try_to_lock);
    return lock.owns_lock() && !ended_ && pty_ && SUCCEEDED(Api().resize(pty_, {SHORT(columns), SHORT(rows)}));
  }
  std::optional<int> Exited() override {
    std::lock_guard lock(mutex_);
    if (ended_ && output_done_ && output_bytes_.empty()) return exit_code_.load();
    return std::nullopt;
  }
 private:
  static constexpr size_t kBufferLimit = 256 * 1024;
  HPCON pty_ = nullptr;
  HANDLE input_ = nullptr, output_ = nullptr, process_ = nullptr, job_ = nullptr;
  HANDLE primary_thread_ = nullptr;
  std::thread reader_, writer_, monitor_;
  std::mutex mutex_, pty_mutex_;
  std::condition_variable ready_;
  std::string input_bytes_, output_bytes_;
  std::atomic<bool> closing_{false}, ended_{false}, output_done_{false}, io_failed_{false};
  std::atomic<int> exit_code_{1};
};
#endif
class Processes final : public TerminalProcesses {
 public:
  std::string UnavailableReason() override {
#ifdef _WIN32
    if (!Api().create || !Api().resize || !Api().close) return "conpty_unavailable";
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0) return "interactive_user_required";
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return "admin_required";
    DWORD size = 0;
    TOKEN_ELEVATION elevation{};
    alignas(TOKEN_USER) unsigned char buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    const bool user = GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size) &&
        !IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, WinLocalSystemSid);
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID admins = nullptr; BOOL member = FALSE;
    if (AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
        0, 0, 0, 0, 0, 0, &admins)) {
      CheckTokenMembership(nullptr, admins, &member); FreeSid(admins);
    }
    const bool admin = member && GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) && elevation.TokenIsElevated;
    CloseHandle(token);
    if (!user) return "interactive_user_required";
    return admin ? "" : "admin_required";
#else
    return "windows_required";
#endif
  }
  std::unique_ptr<TerminalProcess> Open(std::string_view shell, int columns, int rows) override {
    if ((shell != "powershell" && shell != "cmd") || columns < 20 || columns > 240 || rows < 5 || rows > 100 ||
        !UnavailableReason().empty()) return {};
#ifdef _WIN32
    auto process = std::make_unique<Process>();
    try { if (process->Start(shell, columns, rows)) return process; }
    catch (const std::exception&) { return {}; }
#endif
    return {};
  }
};
}
std::unique_ptr<TerminalProcesses> CreateTerminalProcesses() { return std::make_unique<Processes>(); }
}  // namespace crossdesk
