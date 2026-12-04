#include "runtime/terminal_screen.h"
#include <vterm.h>
#include <algorithm>
#include <deque>
#include <stdexcept>

namespace crossdesk {
namespace {
std::string Utf8(uint32_t c) {
  std::string text;
  if (c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) c = 0xfffd;
  if (c < 0x80) text += char(c);
  else if (c < 0x800) { text += char(0xc0 | (c >> 6)); text += char(0x80 | (c & 63)); }
  else if (c < 0x10000) { text += char(0xe0 | (c >> 12)); text += char(0x80 | ((c >> 6) & 63)); text += char(0x80 | (c & 63)); }
  else { text += char(0xf0 | (c >> 18)); text += char(0x80 | ((c >> 12) & 63)); text += char(0x80 | ((c >> 6) & 63)); text += char(0x80 | (c & 63)); }
  return text;
}
std::string CellText(const VTermScreenCell& cell) {
  if (cell.chars[0] == UINT32_MAX) return {};
  std::string text;
  for (auto c : cell.chars) { if (!c) break; text += Utf8(c); }
  return text.empty() ? " " : text;
}
uint32_t Color(VTermScreen* screen, VTermColor color) {
  vterm_screen_convert_color_to_rgb(screen, &color);
  return (uint32_t(color.rgb.red) << 16) | (uint32_t(color.rgb.green) << 8) | color.rgb.blue;
}
}
struct TerminalScreen::State {
  VTerm* term = nullptr;
  VTermScreen* screen = nullptr;
  int columns, rows;
  bool cursor_visible = true;
  uint64_t revision = 1;
  std::string reply;
  std::deque<std::string> history;
  static int PushLine(int columns, const VTermScreenCell* cells, void* data) {
    auto& self = *static_cast<State*>(data);
    std::string line;
    for (int i = 0; i < columns; ++i) line += CellText(cells[i]);
    while (!line.empty() && line.back() == ' ') line.pop_back();
    self.history.push_back(std::move(line));
    if (self.history.size() > 2000) self.history.pop_front();
    return 1;
  }
};
TerminalScreen::TerminalScreen(int columns, int rows) : state_(std::make_unique<State>()) {
  auto& s = *state_;
  s.columns = std::clamp(columns, 20, 240); s.rows = std::clamp(rows, 5, 100);
  s.term = vterm_new(s.rows, s.columns);
  if (!s.term) throw std::bad_alloc();
  vterm_set_utf8(s.term, 1);
  vterm_output_set_callback(s.term, [](const char* data, size_t size, void* user) {
    auto& reply = static_cast<State*>(user)->reply;
    if (size <= 8192 - reply.size()) reply.append(data, size);
  }, &s);
  s.screen = vterm_obtain_screen(s.term);
  vterm_screen_enable_altscreen(s.screen, 1);
  static const VTermScreenCallbacks callbacks = [] {
    VTermScreenCallbacks cb{};
    cb.sb_pushline = State::PushLine;
    cb.settermprop = [](VTermProp prop, VTermValue* value, void* user) -> int {
      if (prop == VTERM_PROP_CURSORVISIBLE) static_cast<State*>(user)->cursor_visible = value->boolean;
      return 1;
    };
    return cb;
  }();
  vterm_screen_set_callbacks(s.screen, &callbacks, &s);
  VTermColor foreground{}, background{};
  vterm_color_rgb(&foreground, 230, 234, 240); vterm_color_rgb(&background, 18, 24, 34);
  vterm_state_set_default_colors(vterm_obtain_state(s.term), &foreground, &background);
  vterm_screen_reset(s.screen, 1);
}
TerminalScreen::~TerminalScreen() { if (state_->term) vterm_free(state_->term); }
std::string TerminalScreen::Feed(std::string_view bytes) {
  auto& s = *state_; s.reply.clear();
  vterm_input_write(s.term, bytes.data(), bytes.size()); vterm_screen_flush_damage(s.screen); ++s.revision;
  return std::move(s.reply);
}
void TerminalScreen::Resize(int columns, int rows) {
  auto& s = *state_;
  columns = std::clamp(columns, 20, 240); rows = std::clamp(rows, 5, 100);
  if (columns == s.columns && rows == s.rows) return;
  s.columns = columns; s.rows = rows; vterm_set_size(s.term, rows, columns); ++s.revision;
}
std::string TerminalScreen::Key(std::string_view text, int special, bool control, bool alt, bool shift) {
  auto& s = *state_; s.reply.clear();
  const auto modifiers = VTermModifier((control ? VTERM_MOD_CTRL : 0) | (alt ? VTERM_MOD_ALT : 0) | (shift ? VTERM_MOD_SHIFT : 0));
  if (special > 0 && special < VTERM_KEY_MAX) vterm_keyboard_key(s.term, VTermKey(special), modifiers);
  else {
    for (size_t i = 0; i < text.size();) {
      const uint8_t first = text[i++]; uint32_t code = first; unsigned continuation = 0;
      if ((first & 0xe0) == 0xc0) { code = first & 31; continuation = 1; }
      else if ((first & 0xf0) == 0xe0) { code = first & 15; continuation = 2; }
      else if ((first & 0xf8) == 0xf0) { code = first & 7; continuation = 3; }
      else if (first >= 128) continue;
      bool valid = i + continuation <= text.size();
      for (unsigned n = 0; valid && n < continuation; ++n) {
        const uint8_t next = text[i++]; valid = (next & 0xc0) == 0x80; code = (code << 6) | (next & 63);
      }
      if (valid && code <= 0x10ffff && !(code >= 0xd800 && code <= 0xdfff)) vterm_keyboard_unichar(s.term, code, modifiers);
    }
  }
  return std::move(s.reply);
}
std::string TerminalScreen::Paste(std::string_view text) {
  if (text.empty() || text.size() > 8000) return {};
  auto& s = *state_; s.reply.clear();
  vterm_keyboard_start_paste(s.term);
  // Never allow pasted control sequences to escape bracketed-paste mode.
  for (const unsigned char c : text)
    if (c >= 32 || c == '\n' || c == '\r' || c == '\t')
      if (c != 127) s.reply += char(c);
  vterm_keyboard_end_paste(s.term);
  return std::move(s.reply);
}
std::vector<TerminalScreen::Span> TerminalScreen::Spans() const {
  const auto& s = *state_; std::vector<Span> spans;
  VTermPos cursor{}; vterm_state_get_cursorpos(vterm_obtain_state(s.term), &cursor);
  for (int row = 0; row < s.rows; ++row) for (int column = 0; column < s.columns; ++column) {
    VTermScreenCell cell{};
    if (!vterm_screen_get_cell(s.screen, {row, column}, &cell) || cell.chars[0] == UINT32_MAX) continue;
    auto foreground = Color(s.screen, cell.fg), background = Color(s.screen, cell.bg);
    if (cell.attrs.reverse) std::swap(foreground, background);
    if (s.cursor_visible && row == cursor.row && column == cursor.col) std::swap(foreground, background);
    const int width = std::max(1, int(cell.width));
    if (!spans.empty() && spans.back().row == row && spans.back().column + spans.back().width == column &&
        spans.back().foreground == foreground && spans.back().background == background && spans.back().bold == bool(cell.attrs.bold)) {
      spans.back().text += CellText(cell); spans.back().width += width;
    } else spans.push_back({row, column, width, CellText(cell), foreground, background, bool(cell.attrs.bold)});
  }
  return spans;
}
std::string TerminalScreen::Text(bool history) const {
  const auto& s = *state_; std::string text;
  if (history) for (const auto& line : s.history) text += line + '\n';
  for (int row = 0; row < s.rows; ++row) {
    std::string line;
    for (int col = 0; col < s.columns; ++col) {
      VTermScreenCell cell{}; if (vterm_screen_get_cell(s.screen, {row, col}, &cell)) line += CellText(cell);
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    text += line + '\n';
  }
  return text;
}
uint64_t TerminalScreen::Revision() const { return state_->revision; }
int TerminalScreen::Columns() const { return state_->columns; }
int TerminalScreen::Rows() const { return state_->rows; }
}  // namespace crossdesk
