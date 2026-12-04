#include "screen_capturer_factory.h"

#include "screen_capturer_win.h"
#include "screen_capturer_dxgi.h"

namespace crossdesk {

ScreenCapturer* ScreenCapturerFactory::Create() {
  return new ScreenCapturerWin();
}
std::unique_ptr<ScreenCapturer> ScreenCapturerFactory::CreateSupplementary(const std::atomic<int>* frame_rate) {
  return std::make_unique<ScreenCapturerDxgi>(frame_rate);
}

}  // namespace crossdesk
