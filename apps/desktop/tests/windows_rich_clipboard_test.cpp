#include "clipboard.h"
#include "platform/windows/clipboard_rich_formats.h"
#include <windows.h>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace crossdesk;
using namespace crossdesk::rich_clipboard;
namespace {
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::string Screenshot() {
  BITMAPINFOHEADER header{};
  header.biSize = sizeof(header); header.biWidth = 3; header.biHeight = -2;
  header.biPlanes = 1; header.biBitCount = 24; header.biCompression = BI_RGB;
  std::string result(sizeof(header) + 24, '\0');
  memcpy(result.data(), &header, sizeof(header));
  unsigned char pixels[24] = {0, 0, 255, 0, 255, 0, 255, 0, 0, 0, 0, 0,
                            255, 255, 255, 0, 0, 0, 127, 127, 127, 0, 0, 0};
  memcpy(result.data() + sizeof(header), pixels, sizeof(pixels)); return result;
}
Bundle Formats() {
  const auto png = windows_clipboard::PngFromDib(Screenshot());
  Check(PngSize(png), "WIC screenshot to PNG failed");
  const auto dib = windows_clipboard::DibFromPng(png);
  Check(dib.size() == sizeof(BITMAPV5HEADER) + 24, "WIC PNG to DIB failed");
  const auto* pixel = reinterpret_cast<const unsigned char*>(dib.data() + sizeof(BITMAPV5HEADER));
  Check(pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 255 && pixel[3] == 255 && pixel[6] == 0 && pixel[5] == 255,
        "screenshot colors, row orientation or alpha changed");
  auto invalid = Screenshot();
  reinterpret_cast<BITMAPINFOHEADER*>(invalid.data())->biWidth = LONG_MAX;
  Check(windows_clipboard::PngFromDib(invalid).empty() && windows_clipboard::PngFromDib("short").empty(), "invalid DIB accepted");
  Check(windows_clipboard::PngFromDib(Screenshot().substr(0, sizeof(BITMAPINFOHEADER) + 2)).empty(), "truncated pixels accepted");

  return {{Format::Text, "中文 clipboard"}, {Format::Html, "<b>中文</b>"},
      {Format::Rtf, "{\\rtf1 \\b hello}"}, {Format::Png, png}};
}
void CopyImage(UINT format, const std::string& source) {
  HWND window = CreateWindowExW(0, L"STATIC", L"test", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
  Check(window && OpenClipboard(window), "private screenshot clipboard unavailable");
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, source.size());
  Check(memory != nullptr, "test allocation failed");
  auto* data = GlobalLock(memory); Check(data != nullptr, "test lock failed");
  memcpy(data, source.data(), source.size()); GlobalUnlock(memory);
  const bool written = EmptyClipboard() && SetClipboardData(format, memory);
  if (!written) GlobalFree(memory);
  CloseClipboard(); DestroyWindow(window); Check(written, "screenshot clipboard failed");
}
void Run() {
  const auto original = Formats();
  const auto dib = windows_clipboard::DibFromPng(original.back().bytes);
  Check(Clipboard::SetRich(original), "private clipboard write failed");
  Check(IsClipboardFormatAvailable(CF_DIBV5), "image was offered only as PNG, without native DIB");
  Check(Clipboard::GetRich() == original, "Windows clipboard multi-format round trip changed data");
  Check(!Clipboard::SetRich({{Format::Png, "invalid"}}) && Clipboard::GetRich() == original, "invalid write destroyed previous clipboard");

  const auto baseline = GetClipboardSequenceNumber();
  Check(!windows_clipboard::PendingImage(baseline), "own image write treated as a new local copy");
  // Two different screenshot tools copy before the viewer regains focus.
  CopyImage(RegisterClipboardFormatW(L"PNG"), original.back().bytes);
  Check(windows_clipboard::ShouldDeferImageRead(baseline, false), "PNG-only copy was not deferred");
  CopyImage(CF_DIB, Screenshot());
  const auto copied = GetClipboardSequenceNumber();
  Check(windows_clipboard::ShouldDeferImageRead(baseline, false), "background viewer sampled a screenshot");
  // The private worker has no active foreground window, even if a focus-loss
  // callback hasn't been processed yet. Polling must leave the copy pending.
  Check(windows_clipboard::ShouldDeferImageRead(baseline, true) &&
        windows_clipboard::PendingImage(baseline) && GetClipboardSequenceNumber() == copied,
        "stale stream focus consumed the pending local paste");
  auto screenshot = Clipboard::GetRich();
  Check(screenshot && screenshot->size() == 1 && screenshot->front().format == Format::Png &&
        windows_clipboard::DibFromPng(screenshot->front().bytes) == dib, "screenshot clipboard did not preserve pixels");
  Check(!windows_clipboard::ShouldDeferImageRead(GetClipboardSequenceNumber(), false),
        "sampled image kept blocking remote writes");
  Check(Clipboard::SetRich({{Format::Text, "new text"}}) &&
        !windows_clipboard::ShouldDeferImageRead(copied, false), "text replacing a screenshot was deferred");
}
}
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--formats-only") {
    try { Formats(); std::cout << "Windows WIC PNG/DIB formats, pixels, alpha and malformed input passed (no clipboard access)\n"; return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  // A private window station has its own clipboard. Never read or replace the
  // logged-in user's clipboard, including on failure paths.
  HWINSTA original = GetProcessWindowStation();
  const auto name = L"CrossDeskClipboardTest-" + std::to_wstring(GetCurrentProcessId());
  HWINSTA station = CreateWindowStationW(name.c_str(), 0,
      WINSTA_ACCESSCLIPBOARD | WINSTA_CREATEDESKTOP | WINSTA_READATTRIBUTES | WINSTA_ENUMDESKTOPS, nullptr);
  if (!station || !SetProcessWindowStation(station)) {
    const auto code = GetLastError();
    std::cerr << (station ? "Cannot select" : "Cannot create") << " private clipboard station: " << code << '\n';
    if (station) CloseWindowStation(station);
    return 1;
  }
  HDESK desktop = CreateDesktopW(L"ClipboardTest", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  std::string error;
  if (desktop) {
    std::thread worker([&] {
      try { Check(SetThreadDesktop(desktop) != FALSE, "private desktop switch failed"); Run(); }
      catch (const std::exception& failure) { error = failure.what(); }
    }); worker.join();
  } else error = "Cannot create private test desktop";
  SetProcessWindowStation(original);
  if (desktop) CloseDesktop(desktop);
  CloseWindowStation(station);
  if (!error.empty()) { std::cerr << error << '\n'; return 1; }
  std::cout << "Windows private clipboard: background paste, PNG/DIB pixels, UTF-8/HTML/RTF and failed-write preservation passed\n";
}
