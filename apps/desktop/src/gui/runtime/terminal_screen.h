#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk {
class TerminalScreen {
 public:
  struct Span {
    int row, column, width;
    std::string text;
    uint32_t foreground, background;
    bool bold;
  };
  TerminalScreen(int columns, int rows);
  ~TerminalScreen();
  TerminalScreen(const TerminalScreen&) = delete;
  TerminalScreen& operator=(const TerminalScreen&) = delete;
  std::string Feed(std::string_view bytes);
  void Resize(int columns, int rows);
  std::string Key(std::string_view text, int special_key, bool control, bool alt, bool shift);
  std::string Paste(std::string_view text);
  std::vector<Span> Spans() const;
  std::string Text(bool history = false) const;
  uint64_t Revision() const;
  int Columns() const;
  int Rows() const;
 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace crossdesk
