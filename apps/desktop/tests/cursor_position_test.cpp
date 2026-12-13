#include <iostream>
#include <vector>

#include <remote_action.h>

#include "cursor_position.h"
#include "cursor_presentation.h"
#include "display_info.h"
#include "shared_cursor_state.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  using namespace crossdesk;
  const std::vector<DisplayInfo> displays = {
      DisplayInfo("Test Display", 0, 0, 1920, 1080),
      DisplayInfo("Left Display", -1280, 0, 0, 720)};
  crossdesk::CursorState normalized_cursor{};
  bool ok = Expect(
      crossdesk::NormalizeCursorPosition(960.0, 540.0, displays, 0,
                                         &normalized_cursor) &&
          normalized_cursor.position_valid &&
          normalized_cursor.x == 0.5f && normalized_cursor.y == 0.5f,
      "cursor position should use continuous display extents");
  ok &= Expect(NormalizeCursorPosition(-640, 180, displays, 0, &normalized_cursor) &&
                   normalized_cursor.display_id == 1 && normalized_cursor.x == .5f &&
                   normalized_cursor.y == .25f,
               "negative display origins must map to the containing display");
  ok &= Expect(!NormalizeCursorPosition(1920, 540, displays, 0, &normalized_cursor) &&
                   !normalized_cursor.position_valid && normalized_cursor.position_update &&
                   normalized_cursor.display_id == -1,
               "an outside sample must clear the last position");

  CursorPresentation policy;
  CursorState state{};
  state.render_mode = CursorRenderMode::unknown;
  policy.Observe(state, 50);
  ok &= Expect(!policy.Fresh(50), "failed sampling cannot enable game capture");
  state.render_mode = CursorRenderMode::separate;
  state.visible = state.position_update = state.position_valid = true;
  state.shape = RemoteCursorShape::pointer;
  const auto image = CursorBitmap::Encode(2, 1, 1, 0, {0xff123456, 0x80000080});
  state.bitmap_id = image.Id();
  policy.Observe(state, 100, image);
  auto cached = policy.Bitmap(100);
  ok &= Expect(cached && cached->hotspot_x == 1 && policy.Follow(CursorMode::smart, 100, false) &&
                   !policy.Follow(CursorMode::local, 100, false), "initial cursor policy");
  policy.NoteInput(110);
  state.position_update = false;
  policy.Observe(state, 151);
  ok &= Expect(!policy.Follow(CursorMode::smart, 190, false) && policy.Bitmap(190) == cached,
               "shape-only updates cannot acknowledge input or evict the matching bitmap");
  state.position_update = true;
  policy.NoteInput(200);
  policy.Observe(state, 210);
  ok &= Expect(!policy.Follow(CursorMode::smart, 263, false) &&
                   policy.Follow(CursorMode::smart, 264, false) &&
                   !policy.Follow(CursorMode::smart, 265, true) &&
                   policy.Follow(CursorMode::remote, 220, true) &&
                   policy.Follow(CursorMode::game, 220, true),
               "smart prediction and drag must not delay explicit remote tracking");
  state.bitmap_id++;
  policy.Observe(state, 300, image);
  ok &= Expect(!policy.Bitmap(300), "never reuse a stale bitmap for a different ID");
  state.bitmap_id = image.Id();
  policy.Observe(state, 350, image);
  state.position_update = false;
  policy.Observe(state, 1000);
  ok &= Expect(policy.Fresh(1850) && !policy.HasPosition(1850) && !policy.Bitmap(2500),
               "position and image timeouts must be independent");
  state.position_update = true;
  policy.Observe(state, 2600, image);
  state.position_valid = false;
  policy.Observe(state, 2650);
  ok &= Expect(!policy.HasPosition(2650), "explicit invalid position must take effect immediately");
  for (auto mode : {CursorRenderMode::hidden, CursorRenderMode::embedded}) {
    state.render_mode = mode;
    policy.Observe(state, 2700, image);
    ok &= Expect(!policy.Bitmap(2700) && policy.Resolve(2700, HostPlatform::Windows) == RemoteCursorShape::none,
                 "hidden and embedded cursors must not have a second overlay");
  }
  state.render_mode = CursorRenderMode::unknown;
  policy.Observe(state, 2800);
  policy.Observe(state, 3800);
  ok &= Expect(!policy.Fresh(4200), "unavailable heartbeats cannot postpone recovery forever");

  SharedCursorState portal;
  const SharedCursorPosition center{960, 540, 1920, 1080};
  ClearSharedCursorState();
  PublishSharedCursorPosition(center);
  ok &= Expect(!GetSharedCursorState(&portal), "late position cannot revive a closed stream");
  PublishSharedCursorState(CursorRenderMode::unknown, RemoteCursorShape::none);
  PublishSharedCursorPosition({-1, 0, 1920, 1080});
  ok &= Expect(GetSharedCursorState(&portal) && !portal.position.Valid() && !portal.visible &&
                   portal.hidden_reason == CursorHiddenReason::sampling_failed,
               "invalid first sample must keep portal acquisition pending");
  PublishSharedCursorPosition(center);
  ok &= Expect(GetSharedCursorState(&portal) && portal.position.Valid() && portal.visible &&
                   portal.shape == RemoteCursorShape::default_cursor && !portal.bitmap,
               "a position-only first sample can use a shape fallback");
  PublishSharedCursorState(CursorRenderMode::separate, RemoteCursorShape::pointer, center, image);
  ok &= Expect(GetSharedCursorState(&portal) && portal.bitmap && portal.bitmap->Valid() &&
                   portal.bitmap->hotspot_x == 1 && portal.bitmap->source_width == 1920,
               "portal must retain image, source size and hotspot");
  const auto previous = portal;
  PublishSharedCursorPosition({1919, 1079, 1920, 1080});
  ok &= Expect(GetSharedCursorState(&portal) && portal.generation > previous.generation &&
                   portal.position.Valid() && portal.position.x == 1919 && portal.bitmap == previous.bitmap,
               "position-only updates must reuse the immutable image");
  PublishSharedCursorPosition({1920, 0, 1920, 1080});
  ok &= Expect(GetSharedCursorState(&portal) && !portal.position.Valid() && portal.bitmap == previous.bitmap,
               "the right boundary is outside the capture");
  PublishSharedCursorPosition({640, 360, 1280, 720});
  ok &= Expect(GetSharedCursorState(&portal) && portal.bitmap && previous.bitmap &&
                   portal.bitmap->source_width == 1280 && portal.bitmap->source_height == 720 &&
                   portal.bitmap->Id() != previous.bitmap->Id() && previous.bitmap->source_width == 1920 &&
                   portal.bitmap->argb_runs == previous.bitmap->argb_runs,
               "a stream resize must refresh scaling without mutating an earlier snapshot");
  for (auto mode : {CursorRenderMode::hidden, CursorRenderMode::embedded}) {
    PublishSharedCursorState(mode, RemoteCursorShape::none, center, image);
    PublishSharedCursorPosition(center);
    ok &= Expect(GetSharedCursorState(&portal) && portal.render_mode == mode && !portal.bitmap && !portal.visible,
                 "motion must not restore a hidden or embedded image");
  }
  ClearSharedCursorState();
  ok &= Expect(!GetSharedCursorState(&portal), "a new capture must not inherit the previous portal state");
  if (ok) std::cout << "Cursor display, arbitration, drag, image cache, portal and recovery passed.\n";
  return ok ? 0 : 1;
}
