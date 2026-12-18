#include <iostream>
#include <vector>

#include <remote_action.h>

#include "cursor_position.h"
#include "cursor_presentation.h"
#include "display_info.h"
#include "features/input/pointer_motion.h"
#include "platform/windows/input/windows_input_injector.h"
#include "shared_cursor_state.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

bool CheckWindowsCoordinates() {
  using namespace crossdesk;
  // A display ends immediately before its neighbour. Neither a clamped edge
  // nor repeated feedback through an absolute button packet may cross it.
  for (int size : {1, 720, 1080, 1366, 1920, 2560, 3840, 7680, 65536}) {
    const int origin = -size;
    const std::vector<DisplayInfo> displays{DisplayInfo("Left", origin, 0, 0, 1080)};
    if (!Expect(AbsoluteMousePixel(1, origin, size) == -1 &&
                    AbsoluteMousePixel(1.1f, origin, size) == -1 &&
                    AbsoluteMousePixel(-.1f, origin, size) == origin,
                "absolute input escaped the selected display")) return false;
    const int span = size == 65536 ? size : size + 1920;
    for (int x = origin; x < 0; ++x) {
      CursorState state{};
      if (!NormalizeCursorPosition(x, 540, displays, 0, &state)) return false;
      const int pixel = AbsoluteMousePixel(state.x, origin, size);
      const int code = NormalizeAbsoluteMouseCoordinate(pixel, origin, span);
      // The absolute Windows input scale is 16 fractional bits.
      const int restored = origin + static_cast<int>(int64_t(code) * span / 65536);
      if (pixel != x || restored != x) {
        std::cerr << "cursor round trip drift at width=" << size << ": "
                  << x << " -> " << pixel << " -> " << restored << '\n';
        return false;
      }
    }
  }
  return true;
}

bool CheckDelayedFeedback() {
  using namespace crossdesk;
  CursorPresentation policy;
  PointerMotion motion;
  CursorState state{};
  state.render_mode = CursorRenderMode::separate;
  state.visible = state.position_update = state.position_valid = true;
  state.x = .125f;
  state.y = .25f;
  policy.Observe(state, 90);

  // Two real moves, then a pause. The next host sample only reflects the
  // first move, even though its cursor-state sequence is newer.
  const VideoPoint first{.25f, .375f}, last{.875f, .75f};
  const auto input = [&](uint64_t tick, VideoPoint point, MouseFlag flag) {
    policy.NoteInput(tick, {point.x, point.y, 0, flag, false, 0, 0}, 0);
  };
  motion.Target(first, true, {}, {});
  input(100, first, MouseFlag::move);
  motion.Target(last, true, {}, {});
  input(120, last, MouseFlag::move);
  ++state.seq;
  state.x = first.x;
  state.y = first.y;
  policy.Observe(state, 215);
  const auto smart = [&](uint64_t now, bool dragging = false) {
    return policy.Follow(CursorMode::smart, now, dragging, 1920, 1080);
  };
  const bool follow = smart(216);
  bool ok = Expect(!follow, "late feedback pulled the smart cursor back to the first move");
  std::optional<VideoPoint> host;
  if (follow) host = VideoPoint{state.x, state.y};
  const auto click = motion.Target(last, false, {}, host);
  ok &= Expect(click && click->x == last.x && click->y == last.y,
               "a click or wheel after a pause targeted the old host position");
  ok &= Expect(!motion.Target(last, true, {}, first), "a replayed hover must stay filtered");
  ok &= Expect(policy.Follow(CursorMode::remote, 216, true, 1920, 1080) &&
                   policy.Follow(CursorMode::game, 216, true, 1920, 1080) &&
                   !policy.Follow(CursorMode::local, 216, false, 1920, 1080),
               "explicit modes must be independent of smart prediction");
  ++state.seq;
  state.x = last.x - 1.f / 1920;
  state.y = last.y;
  state.display_id = 1;
  policy.Observe(state, 230);
  ok &= Expect(!smart(230), "another monitor cannot confirm the input");
  state.display_id = 0;
  policy.Observe(state, 240);
  ok &= Expect(smart(240) && !smart(240, true),
               "pixel-rounded feedback should restore tracking outside a drag");
  const VideoPoint corrected{state.x, state.y};
  ok &= Expect(motion.Stationary(last) && !motion.Stationary(first),
               "only stationary smart clicks may reuse the corrected hotspot");
  const auto down = motion.Target(last, false, {}, corrected);
  ok &= Expect(down && down->x == corrected.x && down->y == corrected.y,
               "stationary press lost the corrected hotspot");
  input(240, corrected, MouseFlag::left_down);
  ok &= Expect(!smart(310) && policy.CanHold(corrected.x, corrected.y, 0) &&
                   !policy.CanHold(first.x, first.y, 0) &&
                   !policy.CanHold(corrected.x, corrected.y, 1),
               "a click must hold only the exact displayed hotspot, not an earlier sample");
  const auto chord = motion.Target(last, false, down, first);
  const auto drag = motion.Target(first, true, chord, corrected);
  const auto up = motion.Target(first, false, drag, corrected);
  ok &= Expect(chord && chord->x == corrected.x && up && up->x == first.x && up->y == first.y,
               "delayed feedback must not move a chord or the drag endpoint");
  input(320, first, MouseFlag::move);
  ok &= Expect(!policy.CanHold(corrected.x, corrected.y, 0), "a real move must unpin the hotspot");
  input(330, first, MouseFlag::left_up);
  input(340, first, MouseFlag::wheel_vertical);
  policy.Observe(state, 490);
  constexpr auto idle = 340 + CursorPresentation::kInputActivityMs;
  ok &= Expect(!smart(490) && !smart(idle), "waiting must not promote an old position");
  state.position_update = false;
  policy.Observe(state, idle + 1);
  ok &= Expect(!smart(idle + 1), "a shape update must not release delayed feedback");
  state.position_update = true;
  state.x = .5f;
  policy.Observe(state, idle + 2);
  ok &= Expect(smart(idle + 2), "new host motion after idle must restore tracking");
  policy.NoteInput(idle + 3, {0, 0, 0, MouseFlag::move, true, 5, 1}, 0);
  policy.Observe(state, idle + 4);
  ok &= Expect(smart(idle + 80) && !policy.CanHold(0, 0, 0),
               "relative motion must not predict a warp to the origin");
  return ok;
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

  ok &= CheckWindowsCoordinates();
  ok &= CheckDelayedFeedback();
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
  ok &= Expect(cached && cached->hotspot_x == 1 &&
                   policy.Follow(CursorMode::smart, 100, false, 1920, 1080) &&
                   !policy.Follow(CursorMode::local, 100, false, 1920, 1080),
               "initial cursor policy");
  policy.NoteInput(110, {}, 0);
  state.position_update = false;
  policy.Observe(state, 151);
  ok &= Expect(!policy.Follow(CursorMode::smart, 190, false, 1920, 1080) && policy.Bitmap(190) == cached,
               "shape-only updates cannot acknowledge input or evict the matching bitmap");
  state.position_update = true;
  policy.NoteInput(200, {}, 0);
  policy.Observe(state, 210);
  ok &= Expect(!policy.Follow(CursorMode::smart, 263, false, 1920, 1080) &&
                   policy.Follow(CursorMode::smart, 264, false, 1920, 1080) &&
                   !policy.Follow(CursorMode::smart, 265, true, 1920, 1080) &&
                   policy.Follow(CursorMode::remote, 220, true, 1920, 1080) &&
                   policy.Follow(CursorMode::game, 220, true, 1920, 1080),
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
