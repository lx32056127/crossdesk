#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace crossdesk {
class TerminalProcess {
 public:
  virtual ~TerminalProcess() = default;
  virtual bool Write(std::string_view) = 0;
  virtual std::string Read(size_t limit) = 0;
  virtual bool Resize(int columns, int rows) = 0;
  // Report exit only after the output reader drained its final bytes.
  virtual std::optional<int> Exited() = 0;
};
class TerminalProcesses {
 public:
  virtual ~TerminalProcesses() = default;
  // Empty means an interactive, elevated, non-SYSTEM token and ConPTY exist.
  virtual std::string UnavailableReason() = 0;
  virtual std::unique_ptr<TerminalProcess> Open(std::string_view shell, int columns, int rows) = 0;
};
std::unique_ptr<TerminalProcesses> CreateTerminalProcesses();
}  // namespace crossdesk
