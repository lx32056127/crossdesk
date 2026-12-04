#include <rich_clipboard.h>
#include "platform/windows/clipboard_rich_formats.h"
#include <deque>
#include <iostream>
#include <stdexcept>

using namespace crossdesk::rich_clipboard;
namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Pair {
  Channel a, b;
  std::deque<std::string> ab, ba;
  std::vector<Bundle> received;
  int64_t now = 1;
  bool allowed = true;
  Channel::Send from_a = [&](const std::string& data) { ab.push_back(data); return true; };
  Channel::Send from_b = [&](const std::string& data) { ba.push_back(data); return true; };
  void Drain() {
    while (!ab.empty()) {
      auto data = std::move(ab.front()); ab.pop_front();
      auto result = b.Receive(data, now, allowed, from_b);
      if (result) received.push_back(std::move(*result));
    }
    while (!ba.empty()) { a.Receive(ba.front(), now, true, from_a); ba.pop_front(); }
  }
  void Run() { for (int i = 0; i < 2000 && a.Sending(); ++i) { now += 10; a.Pump(now, from_a); Drain(); } }
};
}
int main() {
  try {
    Bundle original{{Format::Text, "中文 clipboard"}, {Format::Html, "<b>中文</b>"}, {Format::Rtf, "{\\rtf1 \\b hello}"}};
    const auto encoded = Encode(original);
    Check(!encoded.empty() && Decode(encoded) == original, "multi-format round trip failed");
    auto duplicate = original; duplicate.push_back(original[0]);
    Check(Encode(duplicate).empty(), "duplicate format accepted");
    Check(!Decode(encoded + "trailing"), "trailing data accepted");
    auto corrupt = encoded; Write32(corrupt.data() + 4, 99);
    Check(!Decode(corrupt), "unknown format accepted");
    Write32(corrupt.data() + 4, 1); Write32(corrupt.data() + 8, UINT32_MAX);
    Check(!Decode(corrupt), "oversized format accepted");
    Check(Encode({{Format::Text, std::string("abc\0def", 7)}}).empty() &&
          Encode({{Format::Text, "\xc0\x80"}}).empty() && Encode({{Format::Text, "\xed\xa0\x80"}}).empty(), "invalid UTF-8 accepted");
    Check(Encode({{Format::Text, std::string(kMaxTextBytes + 1, 'x')}}).empty(), "text cap ignored");
    const auto html = crossdesk::windows_clipboard::HtmlClipboard(original[1].bytes);
    Check(crossdesk::windows_clipboard::HtmlFragment(html) == original[1].bytes, "CF_HTML offsets counted characters instead of UTF-8 bytes");
    Check(crossdesk::windows_clipboard::HtmlFragment("StartFragment:999999999999999999999\r\nEndFragment:0\r\n").empty(), "overflowing CF_HTML offset accepted");

    Bundle large{{Format::Html, "<p>" + std::string(1024 * 1024, 'x') + "</p>"}, original[0]};
    auto payload = std::make_shared<const std::string>(Encode(large));
    Pair p; p.a.Start(payload, p.now, p.from_a); p.a.Pump(p.now, p.from_a);
    Check(p.ab.size() == 4 && p.a.PendingBytes() == kWindowBytes, "unbounded initial send window");
    for (int i = 0; i < 100; ++i) p.a.Pump(++p.now, p.from_a);
    Check(p.ab.size() == 4, "sent beyond unacknowledged window");
    auto old_first = p.ab.front();
    p.Drain(); p.Run();
    Check(!p.a.Sending() && p.received.size() == 1 && p.received[0] == large, "chunked rich clipboard changed content");
    Check(!p.b.Receive(old_first, ++p.now, true, p.from_b) && p.b.ReceivingBytes() == 0, "completed revision replayed");

    Pair revoked; revoked.a.Start(payload, revoked.now, revoked.from_a);
    revoked.a.Pump(revoked.now, revoked.from_a); revoked.Drain();
    Check(revoked.b.ReceivingBytes() > 0, "partial receive missing");
    revoked.allowed = false; revoked.a.Pump(++revoked.now, revoked.from_a); revoked.Drain();
    Check(revoked.b.ReceivingBytes() == 0 && revoked.received.empty(), "revocation kept private clipboard data");
    revoked.allowed = true; revoked.now += 10001; revoked.a.Pump(revoked.now, revoked.from_a); revoked.Drain();
    Check(!revoked.a.Sending() && revoked.received.empty(), "missing ACK did not expire");

    Pair replace; replace.a.Start(payload, replace.now, replace.from_a);
    replace.a.Pump(replace.now, replace.from_a); replace.Drain();
    replace.a.Start(std::make_shared<const std::string>(encoded), ++replace.now, replace.from_a);
    replace.Run();
    Check(replace.received.size() == 1 && replace.received[0] == original, "old image overwrote newer text");
    Check(!replace.b.Receive(old_first, ++replace.now, true, replace.from_b), "stale revision accepted after replacement");

    Channel malformed; auto send = [](const std::string&) { return true; };
    Check(!malformed.Receive(Frame(Kind::Data, 1, UINT32_MAX, 0, "x"), 0, true, send) && malformed.ReceivingBytes() == 0, "oversized allocation allowed");
    Check(!malformed.Receive(Frame(Kind::Data, 1, uint32_t(payload->size()), 16, "x"), 0, true, send), "out-of-order first chunk accepted");
    malformed.Receive(old_first, 0, true, send); malformed.Pump(10001, send);
    Check(malformed.ReceivingBytes() == 0, "partial receive did not expire");
    Pair failed; failed.a.Start(payload, 0, failed.from_a);
    failed.a.Pump(1, [](const std::string&) { return false; });
    Check(!failed.a.Sending(), "failed transport kept sending");

    std::string png(33, '\0'); png.replace(0, 8, "\x89PNG\r\n\x1a\n", 8); png.replace(8, 8, "\0\0\0\x0dIHDR", 8);
    png[19] = png[23] = 1;
    Check(PngSize(png), "valid PNG dimensions rejected");
    png[16] = 0x7f;
    Check(!PngSize(png), "oversized PNG dimensions accepted");
    std::cout << "Rich clipboard formats, UTF-8, CF_HTML, ACK window, supersession, revocation, timeout and bounds passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
