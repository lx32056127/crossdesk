#pragma once

#include "runtime/desktop_terminal.h"
#include <nlohmann/json.hpp>
#include <vterm.h>

namespace crossdesk::mobile_controller {
// This provider cannot create a process on the phone, even if a peer sends
// host-side protocol messages. All registered links are controller links.
class NoTerminalProcesses final : public crossdesk::TerminalProcesses {
 public:
  std::string UnavailableReason() override { return "windows_required"; }
  std::unique_ptr<crossdesk::TerminalProcess> Open(std::string_view, int, int) override { return {}; }
};

inline nlohmann::json TerminalSnapshot(crossdesk::DesktopTerminal& terminal,
    const crossdesk::DesktopTerminal::Link& link, uint64_t epoch, uint64_t selected, uint64_t revision) {
  const auto status = terminal.Snapshot(link);
  nlohmann::json result{{"epoch", epoch}, {"known", status.known}, {"allowed", status.allowed},
                        {"unavailable", status.unavailable}, {"tabs", nlohmann::json::array()}};
  for (const auto& tab : terminal.Tabs()) if (tab.peer == link.peer) {
    result["tabs"].push_back({{"id", tab.id}, {"shell", tab.shell}, {"state", tab.state},
                              {"error", tab.error}, {"exit", tab.exit_code}});
    if (tab.id != selected) continue;
    const auto* screen = terminal.Screen(selected);
    if (!screen || screen->Revision() == revision) continue;
    nlohmann::json spans = nlohmann::json::array();
    for (const auto& s : screen->Spans())
      spans.push_back({s.row, s.column, s.width, s.text, s.foreground, s.background, s.bold});
    result["frame"] = {{"id", selected}, {"revision", screen->Revision()},
        {"columns", screen->Columns()}, {"rows", screen->Rows()}, {"spans", std::move(spans)}};
  }
  return result;
}

// Values are internal mobile operation IDs, never arbitrary shell commands.
inline uint64_t TerminalOperation(crossdesk::DesktopTerminal& terminal,
    const crossdesk::DesktopTerminal::Link& link, int operation, uint64_t tab,
    int a, int b, std::string_view text, const crossdesk::DesktopTerminal::Send& send) {
  if (link.host || text.size() > 8000 || text.find('\0') != std::string_view::npos) return 0;
  bool exists = false;
  for (const auto& value : terminal.Tabs()) if (value.id == tab && value.peer == link.peer) exists = true;
  if (operation == 2) { // Closing is still possible after permission revocation.
    if (!exists) return 0;
    terminal.Close(tab, send); return 1;
  }
  const auto status = terminal.Snapshot(link);
  if (!status.known || !status.allowed || !status.unavailable.empty()) return 0;
  if (operation == 1)
    return a == 0 || a == 1 ? terminal.Open(link, a == 0 ? "powershell" : "cmd", 80, 24, send) : 0;
  if (!exists) return 0;
  if (operation == 5) return terminal.Resize(tab, a, b, send);
  if (operation == 6) return terminal.Resume(tab, send);
  auto* screen = terminal.Screen(tab);
  if (!screen) return 0;
  if (operation == 3) {
    auto bytes = screen->Paste(text);
    // The UI explicitly distinguishes send-text from execute-with-Enter.
    if (a == 1) bytes += screen->Key({}, VTERM_KEY_ENTER, false, false, false);
    else if (a != 0) return 0;
    return !bytes.empty() && terminal.Input(tab, bytes, send);
  }
  if (operation == 4) {
    static constexpr VTermKey keys[] = {VTERM_KEY_ENTER, VTERM_KEY_TAB, VTERM_KEY_ESCAPE,
        VTERM_KEY_BACKSPACE, VTERM_KEY_UP, VTERM_KEY_DOWN, VTERM_KEY_LEFT, VTERM_KEY_RIGHT,
        VTERM_KEY_HOME, VTERM_KEY_END, VTERM_KEY_DEL, VTERM_KEY_PAGEUP, VTERM_KEY_PAGEDOWN};
    std::string bytes;
    if (a == 13) bytes = screen->Key("c", 0, true, false, false);
    else if (a >= 0 && a < int(sizeof(keys) / sizeof(keys[0])))
      bytes = screen->Key({}, keys[a], false, false, false);
    return !bytes.empty() && terminal.Input(tab, bytes, send);
  }
  return 0;
}
}  // namespace crossdesk::mobile_controller
