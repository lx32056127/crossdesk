#include "runtime/terminal_process.h"
#include "runtime/terminal_screen.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <windows.h>

using namespace std::chrono_literals;
namespace {
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
}
int main() {
  std::atomic<bool> finished = false;
  std::thread watchdog([&] {
    for (int i = 0; i < 600 && !finished; ++i) std::this_thread::sleep_for(100ms);
    if (!finished) { std::cerr << "NATIVE_TERMINAL_TIMEOUT\n"; ExitProcess(2); }
  });
  int result = 0;
  try {
    auto processes = crossdesk::CreateTerminalProcesses();
    const auto reason = processes->UnavailableReason();
    if (!reason.empty()) {
      Check(!processes->Open("cmd", 80, 24), "ordinary token started administrator shell");
      std::cout << "NATIVE_TERMINAL_REJECTED " << reason << '\n';
    } else {
      Check(!processes->Open("other.exe", 80, 24), "arbitrary shell accepted");
      Check(!processes->Open("cmd", 0, 0), "invalid dimensions accepted");
      for (auto shell : {"cmd", "powershell"}) {
        auto process = processes->Open(shell, 80, 24);
        Check(bool(process), "ConPTY start failed");
        crossdesk::TerminalScreen screen(100, 30);
        Check(process->Resize(100, 30), "ConPTY resize failed");
        const bool cmd = std::string_view(shell) == "cmd";
        Check(process->Write(cmd ? "echo UU_TERMINAL_CMD_OK\r\nexit 0\r\n" :
            "Write-Output ('UU_TERMINAL_' + 'PS_OK'); exit 0\r"), "ConPTY write failed");
        std::optional<int> exited;
        const auto deadline = std::chrono::steady_clock::now() + 15s;
        while (std::chrono::steady_clock::now() < deadline) {
          const auto bytes = process->Read(16384);
          if (!bytes.empty()) {
            const auto reply = screen.Feed(bytes);
            if (!reply.empty()) process->Write(reply);
          }
          if ((exited = process->Exited())) break;
          std::this_thread::sleep_for(5ms);
        }
        Check(exited && *exited == 0, "ConPTY exit did not drain");
        Check(screen.Text(true).find(cmd ? "UU_TERMINAL_CMD_OK" : "UU_TERMINAL_PS_OK") != std::string::npos,
            "ConPTY output not received");
      }
      // Destroy while the shell is producing more output than our bounded queue.
      for (int i = 0; i < 8; ++i) {
        auto process = processes->Open("cmd", 80, 24);
        Check(bool(process), "ConPTY repeated start failed");
        Check(process->Write("for /L %i in (1,1,100000) do @echo xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\r\n"), "write failed");
        std::this_thread::sleep_for(100ms);
        process.reset();
      }
      std::cout << "NATIVE_TERMINAL_PASSED CMD PowerShell resize output exit and cancellation\n";
    }
  } catch (const std::exception& error) { std::cerr << "NATIVE_TERMINAL_FAILED " << error.what() << '\n'; result = 1; }
  finished = true; watchdog.join(); return result;
}
