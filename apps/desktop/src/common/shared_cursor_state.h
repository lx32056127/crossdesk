#ifndef CROSSDESK_COMMON_SHARED_CURSOR_STATE_H_
#define CROSSDESK_COMMON_SHARED_CURSOR_STATE_H_

#include <cstdint>
#include <memory>

#include <remote_action.h>

namespace crossdesk {

// PipeWire coordinates are relative to the captured stream, including on
// fractionally scaled displays whose logical size differs from the frame.
struct SharedCursorPosition {
  int x = 0, y = 0, width = 0, height = 0;
  bool Valid() const { return x >= 0 && y >= 0 && x < width && y < height; }
};

struct SharedCursorState {
  uint64_t generation = 0;
  SharedCursorPosition position;
  std::shared_ptr<const CursorBitmap> bitmap;
  bool visible = false;
  RemoteCursorShape shape = RemoteCursorShape::default_cursor;
  CursorRenderMode render_mode = CursorRenderMode::unknown;
  CursorHiddenReason hidden_reason = CursorHiddenReason::sampling_failed;
};

void PublishSharedCursorState(CursorRenderMode mode, RemoteCursorShape shape,
                              SharedCursorPosition position = {}, CursorBitmap image = {});
void PublishSharedCursorPosition(SharedCursorPosition position);
bool GetSharedCursorState(SharedCursorState* state);
void ClearSharedCursorState();

}  // namespace crossdesk

#endif  // CROSSDESK_COMMON_SHARED_CURSOR_STATE_H_
