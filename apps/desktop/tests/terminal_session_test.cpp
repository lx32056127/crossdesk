#include "runtime/desktop_terminal.h"
#include "../../android/native/terminal_controller.h"
#include <nlohmann/json.hpp>
#include <vterm_keycodes.h>
#include <iostream>
#include <stdexcept>

using crossdesk::DesktopTerminal;
using crossdesk::TerminalScreen;
namespace android_controller = crossdesk::android_controller;
using Json = nlohmann::json;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Record { std::string input, output; int columns = 80, rows = 24; bool closed = false; std::optional<int> exit; };
class Process final : public crossdesk::TerminalProcess {
 public:
  explicit Process(std::shared_ptr<Record> record) : record_(std::move(record)) {}
  ~Process() override { record_->closed = true; }
  bool Write(std::string_view data) override { record_->input += data; return true; }
  std::string Read(size_t limit) override { auto result = record_->output.substr(0, limit); record_->output.erase(0, result.size()); return result; }
  bool Resize(int columns, int rows) override { record_->columns = columns; record_->rows = rows; return true; }
  std::optional<int> Exited() override { return record_->output.empty() ? record_->exit : std::nullopt; }
 private:
  std::shared_ptr<Record> record_;
};
class Processes final : public crossdesk::TerminalProcesses {
 public:
  std::string reason;
  std::vector<std::shared_ptr<Record>> opened;
  std::string UnavailableReason() override { return reason; }
  std::unique_ptr<crossdesk::TerminalProcess> Open(std::string_view, int columns, int rows) override {
    auto record = std::make_shared<Record>(); record->columns = columns; record->rows = rows;
    opened.push_back(record); return std::make_unique<Process>(record);
  }
};
std::string Packet(Json p) { const auto bytes = Json::to_cbor(p); return "CDTR1" + std::string(bytes.begin(), bytes.end()); }
Json Decode(std::string_view bytes) { return Json::from_cbor(bytes.begin() + 5, bytes.end()); }
struct Pair {
  Processes *source = new Processes, *destination = new Processes;
  DesktopTerminal client{std::unique_ptr<Processes>(source)}, host{std::unique_ptr<Processes>(destination)};
  DesktopTerminal::Link controller{"host", "viewer-1", false}, sharing{"viewer", "host-1", true};
  DesktopTerminal::Clock::time_point now = DesktopTerminal::Clock::now();
  bool drop_output = false;
  uint64_t output_bytes = 0;
  std::string last_open, last_input, token, error;
  DesktopTerminal::Send control = [this](const auto& link, std::string_view bytes) {
    Check(link == controller, "terminal sent to wrong target");
    const auto packet = Decode(bytes);
    if (packet["op"] == "open") last_open = bytes;
    if (packet["op"] == "input") last_input = bytes;
    host.Receive(sharing, bytes.data(), bytes.size(), now); return true;
  };
  DesktopTerminal::Send reply = [this](const auto&, std::string_view bytes) {
    const auto packet = Decode(bytes);
    if (packet["op"] == "result") { token = packet.value("sid", ""); error = packet.value("error", ""); }
    if (packet["op"] == "output") { output_bytes += packet["bytes"].get_binary().size(); if (drop_output) return true; }
    client.Receive(controller, bytes.data(), bytes.size(), now); return true;
  };
  void Pump(int ticks = 5) {
    for (int i = 0; i < ticks; ++i) { host.Tick({sharing}, reply, now); client.Tick({controller}, control, now); }
  }
  void Grant() { Check(host.Grant(sharing, true), "grant failed"); now += 2s; Pump(); }
  uint64_t Open() { auto id = client.Open(controller, "powershell", 80, 24, control, now); Pump(); return id; }
  void Inject(Json packet) { const auto bytes = Packet(packet); host.Receive(sharing, bytes.data(), bytes.size(), now); Pump(); }
};
}
int main() {
  try {
    {
      Pair mobile; mobile.Pump();
      const auto op = [&](int operation, uint64_t tab = 0, int a = 0, int b = 0, std::string_view text = {}) {
        return android_controller::TerminalOperation(mobile.client, mobile.controller, operation, tab, a, b, text, mobile.control);
      };
      Check(!op(1) && mobile.destination->opened.empty(), "Android opened without authorization");
      mobile.Grant(); const auto tab = op(1); mobile.Pump();
      Check(tab && mobile.destination->opened.size() == 1, "Android did not open PowerShell");
      auto process = mobile.destination->opened.front();
      process->output = "中文 😀\r\n\033[31mred\033[0m"; mobile.Pump();
      auto snapshot = android_controller::TerminalSnapshot(mobile.client, mobile.controller, 7, tab, 0);
      Check(snapshot["tabs"].size() == 1 && snapshot["frame"]["columns"] == 80 && snapshot["frame"]["rows"] == 24,
            "Android terminal snapshot geometry missing");
      const auto revision = snapshot["frame"]["revision"].get<uint64_t>();
      Check(snapshot.dump().find("中文 😀") != std::string::npos, "Android snapshot damaged UTF-8");
      Check(!android_controller::TerminalSnapshot(mobile.client, mobile.controller, 7, tab, revision).contains("frame"),
            "Android repeated unchanged terminal screen");
      Check(op(3, tab, 1, 0, "echo 中文"), "Android command rejected"); mobile.Pump();
      Check(process->input == "echo 中文\r", "Android Enter or Unicode input was incorrect");
      Check(op(4, tab, 13), "Android interrupt rejected"); mobile.Pump();
      Check(process->input.back() == '\3', "Android interrupt lost Ctrl+C");
      const auto before = process->input;
      Check(!op(3, tab + 100, 1, 0, "wrong") && !op(3, tab, 1, 0, std::string(8001, 'x')) &&
            !op(3, tab, 0, 0, std::string("x\0y", 3)) && !op(4, tab, 99), "Android invalid input accepted");
      mobile.Pump(); Check(process->input == before, "Android rejected input was delivered");
      Check(op(5, tab, 44, 12), "Android resize rejected"); mobile.Pump();
      Check(process->columns == 44 && process->rows == 12, "Android resize did not reach host");
      snapshot = android_controller::TerminalSnapshot(mobile.client, mobile.controller, 7, tab, revision);
      Check(snapshot["frame"]["columns"] == 44 && snapshot["frame"]["rows"] == 12, "Android resize snapshot stale");
      for (int i = 0; i < 4; ++i) { Check(op(1, 0, 1), "Android additional CMD rejected"); mobile.Pump(); }
      Check(!op(1) && mobile.destination->opened.size() == 5, "Android exceeded five terminals");
      mobile.host.Grant(mobile.sharing, false); mobile.now += 2s; mobile.Pump();
      Check(!op(3, tab, 1, 0, "revoked") && process->closed, "Android revoked terminal still accepts commands");
      Check(op(2, tab), "Android could not remove revoked tab");
      Check(!android_controller::TerminalSnapshot(mobile.client, mobile.controller, 7, tab, 0).contains("frame"),
            "Android retained removed tab screen");
      android_controller::NoTerminalProcesses local;
      Check(!local.UnavailableReason().empty() && !local.Open("cmd", 80, 24), "Android created a local shell");
    }
    TerminalScreen screen(80, 24);
    const std::string chinese = "终端中文";
    screen.Feed(chinese.substr(0, 2)); screen.Feed(chinese.substr(2));
    Check(screen.Text().rfind(chinese, 0) == 0, "split UTF-8 was corrupted");
    screen.Feed("\r\033[2Khello\rH");
    Check(screen.Text().rfind("Hello", 0) == 0, "cursor/erase handling failed");
    screen.Feed("\033[2;1H\033[31mred\033[0m");
    bool red = false;
    for (const auto& span : screen.Spans()) if (span.text.find("red") != std::string::npos) red |= span.foreground != 0xe6eaf0;
    Check(red, "ANSI color was lost");
    Check(screen.Key("c", 0, true, false, false) == "\3", "Ctrl+C did not encode interrupt");
    Check(screen.Key("", VTERM_KEY_UP, false, false, false) == "\033[A", "arrow sequence incorrect");
    screen.Feed("\033[?2004h");
    Check(screen.Paste("hello\nworld") == "\033[200~hello\nworld\033[201~", "bracketed paste missing");
    Check(screen.Paste("\033[201~danger") == "\033[200~[201~danger\033[201~", "paste escaped bracketed mode");
    Check(screen.Paste(std::string(8001, 'x')).empty(), "oversized paste accepted");
    screen.Feed("\033[?1049hnew\033[?1049l");
    Check(screen.Text().rfind("Hello", 0) == 0, "alternate screen lost primary content");
    screen.Resize(100, 30);
    Check(screen.Text().rfind("Hello", 0) == 0, "resize lost primary content");
    screen.Feed("\033]52;c;YXR0YWNr\7"); // Clipboard OSC is deliberately not wired to the OS.

    Pair pair; pair.Pump();
    Check(!pair.Open() && pair.destination->opened.empty(), "default terminal permission was enabled");
    pair.Inject({{"op", "open"}, {"id", 50u}, {"shell", "cmd"}, {"columns", 80u}, {"rows", 24u}});
    Check(pair.destination->opened.empty(), "forged unapproved open executed a shell");
    Pair live; live.Pump(); live.Grant(); const auto id = live.Open();
    Check(id && live.client.Tabs().front().state == "open" && live.destination->opened.size() == 1, "open handshake failed");
    live.host.Receive(live.sharing, live.last_open.data(), live.last_open.size(), live.now); live.Pump();
    Check(live.destination->opened.size() == 1, "duplicate open created a second shell");
    auto process = live.destination->opened.front(); process->output = "remote output\r\n"; live.Pump();
    Check(live.client.Screen(id)->Text().find("remote output") != std::string::npos, "terminal output missing");
    Check(live.client.Input(id, "echo test\r", live.control), "input rejected"); live.Pump();
    live.host.Receive(live.sharing, live.last_input.data(), live.last_input.size(), live.now); live.Pump();
    Check(process->input == "echo test\r", "input duplicated or corrupted");
    Check(live.client.Resize(id, 120, 40, live.control), "resize request rejected"); live.Pump();
    Check(process->columns == 120 && process->rows == 40, "resize did not reach PTY");
    Check(!live.client.Resize(id, 100000, 0, live.control), "unbounded size accepted");

    live.drop_output = true; process->output = std::string(2 * 1024 * 1024, 'x');
    const auto previous = live.output_bytes; live.Pump(100);
    Check(live.output_bytes - previous == 64 * 1024, "unacknowledged output exceeded flow-control window");
    Check(!process->output.empty(), "slow viewer did not backpressure PTY");
    live.host.Tick({}, live.reply, live.now); live.client.Tick({}, live.control, live.now);
    Check(!process->closed && live.client.Tabs().front().state == "detached", "disconnect did not retain resumable session");
    live.controller.session = "viewer-2"; live.sharing.session = "host-2"; live.drop_output = false; live.Pump();
    Check(!live.client.Resume(id, live.control, live.now), "resume retained permission across reconnection");
    live.Grant(); Check(live.client.Resume(id, live.control, live.now), "authorized resume rejected"); live.Pump(160);
    Check(live.client.Tabs().front().state == "open" && live.destination->opened.size() == 1 && process->output.empty(),
          "resume lost output or spawned a new shell");
    process->exit = 7; live.Pump();
    Check(live.client.Tabs().front().state == "exited" && live.client.Tabs().front().exit_code == 7 && process->closed,
          "exit status or process cleanup missing");
    live.client.Close(id, live.control); live.Pump();
    Check(live.client.Tabs().empty(), "tab close failed");

    Pair limit; limit.Pump(); limit.Grant();
    for (int i = 0; i < 5; ++i) Check(limit.Open() != 0, "could not open five sessions");
    Check(!limit.Open(), "client allowed a sixth session");
    limit.Inject({{"op", "open"}, {"id", 1000u}, {"shell", "cmd"}, {"columns", 80u}, {"rows", 24u}});
    Check(limit.destination->opened.size() == 5 && limit.error == "session_limit", "host allowed sixth session");
    limit.host.Grant(limit.sharing, false);
    for (const auto& record : limit.destination->opened) Check(record->closed, "revocation kept administrator shell alive");

    Pair expired; expired.Pump(); expired.Grant(); expired.Open();
    auto orphan = expired.destination->opened.front();
    expired.host.Tick({}, expired.reply, expired.now); expired.now += 61s;
    expired.host.Tick({}, expired.reply, expired.now);
    Check(orphan->closed, "orphan shell survived resume grace period");
    Pair isolated; isolated.Pump(); isolated.Grant(); isolated.Open();
    const auto secret = isolated.token;
    auto isolated_process = isolated.destination->opened.front();
    const DesktopTerminal::Link other{"different-viewer", "other-session", true};
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.now);
    Check(isolated.host.Grant(other, true), "second peer grant failed");
    auto takeover = Packet({{"op", "resume"}, {"id", 500u}, {"sid", secret}, {"offset", 0u}});
    isolated.host.Receive(other, takeover.data(), takeover.size(), isolated.now);
    isolated.host.Tick({isolated.sharing, other}, isolated.reply, isolated.now);
    Check(isolated.error == "session_expired" && !isolated_process->closed,
          "another authorized peer took over the terminal with a stolen token");
    const auto old_link = isolated.sharing;
    isolated.host.Tick({}, isolated.reply, isolated.now);
    isolated.sharing.session = "new-session";
    isolated.host.Tick({isolated.sharing}, isolated.reply, isolated.now);
    Check(isolated.host.Grant(isolated.sharing, true), "reconnected grant failed");
    takeover = Packet({{"op", "resume"}, {"id", 600u}, {"sid", secret}, {"offset", 1000000u}});
    isolated.host.Receive(isolated.sharing, takeover.data(), takeover.size(), isolated.now);
    isolated.host.Tick({isolated.sharing}, isolated.reply, isolated.now);
    Check(isolated.error == "history_unavailable", "resume accepted an unsent offset");
    const auto stale_close = Packet({{"op", "close"}, {"sid", secret}});
    isolated.host.Receive(old_link, stale_close.data(), stale_close.size(), isolated.now);
    isolated.host.Tick({isolated.sharing}, isolated.reply, isolated.now);
    Check(!isolated_process->closed, "old connection epoch closed a retained terminal");
    Pair pending; pending.Pump(); pending.Grant();
    const auto pending_id = pending.client.Open(pending.controller, "cmd", 80, 24, pending.control, pending.now);
    pending.client.Close(pending_id, pending.control); pending.Pump();
    Check(pending.client.Tabs().empty() && pending.destination->opened.size() == 1 &&
          pending.destination->opened.front()->closed, "closing a pending request orphaned a shell");
    Pair stale; stale.Pump(); stale.Grant();
    const auto packet = Packet({{"op", "open"}, {"id", 99u}, {"shell", "cmd"}, {"columns", 80u}, {"rows", 24u}});
    stale.host.Receive(stale.sharing, packet.data(), packet.size(), stale.now); stale.now += 6s; stale.Pump();
    Check(stale.destination->opened.empty(), "stale queued open spawned administrator shell");
    Pair unavailable; unavailable.destination->reason = "admin_required"; unavailable.Pump();
    Check(!unavailable.host.Grant(unavailable.sharing, true) && !unavailable.Open(), "ordinary token was accepted");
    std::cout << "Terminal VT/Unicode, grants, five-session limit, exact input, flow control, resize, reconnect and expiry passed (fake PTY)\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
