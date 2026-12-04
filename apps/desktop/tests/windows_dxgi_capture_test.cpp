// Explicit desktop capture smoke test. It counts frame descriptors only;
// pixels are never saved, encoded or sent to another process. A small test
// window repaints without taking keyboard focus, then closes on exit.
#include "screen_capturer_dxgi.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
void Check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
struct TestWindow {
  HWND window = nullptr;
  unsigned phase = 0;
  explicit TestWindow(const crossdesk::DisplayInfo& display) {
    window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        L"STATIC", L"CrossDesk capture test", WS_POPUP | SS_BLACKRECT,
        display.left + 16, display.top + 16, 96, 64, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    Check(window != nullptr, "cannot create capture test window");
    ShowWindow(window, SW_SHOWNOACTIVATE);
  }
  ~TestWindow() { if (window) DestroyWindow(window); }
  void Paint() {
    MSG message{};
    while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    const auto dc = GetDC(window);
    RECT rect{0, 0, 96, 64};
    const auto brush = CreateSolidBrush((++phase & 1) ? RGB(255, 32, 32) : RGB(32, 32, 255));
    FillRect(dc, &rect, brush);
    DeleteObject(brush); ReleaseDC(window, dc); GdiFlush();
  }
};
}

int main(int argc, char** argv) {
  if (argc != 2 || std::string(argv[1]) != "--capture-desktop") {
    std::cout << "SKIP: pass --capture-desktop to inspect local frame descriptors\n";
    return 0;
  }
  try {
    std::atomic<int> fps{60};
    std::atomic<unsigned> frames{0}, native{0}, malformed{0};
    crossdesk::ScreenCapturerDxgi capture(&fps);
    Check(capture.Init(60, [&](unsigned char* pixels, int size, int width, int height,
                              const char* stream, const MiniRtcNativeVideoFrame* frame) {
      if (size <= 0) return;  // Backend/topology notices carry no pixels.
      if (width <= 0 || height <= 0 || !stream || !*stream || (!pixels && !frame)) ++malformed;
      if (frame) ++native;
      ++frames;
    }) == 0, "DXGI initialization failed");
    const auto displays = capture.GetDisplayInfoList();
    Check(!displays.empty(), "no desktop output");
    TestWindow window(displays.front());
    for (bool cursor : {false, true}) {
      const auto before = frames.load();
      Check(capture.Start(cursor) == 0, "capture start failed");
      const auto deadline = Clock::now() + std::chrono::seconds(3);
      while (frames.load() == before && Clock::now() < deadline) {
        window.Paint();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      Check(frames.load() > before, "no desktop frame delivered");
      Check(capture.Pause(0) == 0, "pause failed");
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      const auto paused = frames.load();
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      Check(frames.load() == paused, "frames continued while paused");
      fps = 144;
      Check(capture.Resume(0) == 0, "resume failed");
      const auto resumed = Clock::now() + std::chrono::seconds(3);
      while (frames.load() == paused && Clock::now() < resumed) {
        window.Paint();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      Check(frames.load() > paused, "no frame after resume");
      // Allow the desktop to become quiet, then exercise the bounded DXGI wait.
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      const auto stopping = Clock::now();
      Check(capture.Stop() == 0, "capture stop failed");
      const auto stop_ms = std::chrono::duration<double, std::milli>(Clock::now() - stopping).count();
      Check(stop_ms < 1000, "capture stop blocked");
      Check(malformed == 0, "invalid frame descriptor");
      std::cout << "cursor=" << cursor << " frames=" << frames.load() - before
                << " native_total=" << native << " stop_ms=" << stop_ms << '\n';
      fps = 60;
    }
    capture.Destroy();
    std::cout << "PASS: DXGI capture, pause/resume, live cadence and bounded shutdown\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
