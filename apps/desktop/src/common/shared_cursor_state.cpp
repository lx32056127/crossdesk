#include "shared_cursor_state.h"

#include <remote_action.h>

#include <mutex>
#include <utility>

namespace crossdesk {
namespace {

std::mutex g_cursor_state_mutex;
SharedCursorState g_cursor_state;
bool g_cursor_state_available = false;

}  // namespace

void PublishSharedCursorState(CursorRenderMode mode, RemoteCursorShape shape,
                              SharedCursorPosition position, CursorBitmap image) {
  std::shared_ptr<const CursorBitmap> bitmap;
  if (mode == CursorRenderMode::separate && !image.argb_runs.empty()) {
    image.source_width = position.width;
    image.source_height = position.height;
    if (image.Valid()) bitmap = std::make_shared<const CursorBitmap>(std::move(image));
  }
  std::lock_guard<std::mutex> lock(g_cursor_state_mutex);
  ++g_cursor_state.generation;
  g_cursor_state.position = position;
  g_cursor_state.bitmap = std::move(bitmap);
  g_cursor_state.visible = mode == CursorRenderMode::separate;
  g_cursor_state.shape = g_cursor_state.visible ? shape : RemoteCursorShape::none;
  g_cursor_state.render_mode = mode;
  g_cursor_state.hidden_reason = mode == CursorRenderMode::hidden
      ? CursorHiddenReason::system_hidden
      : mode == CursorRenderMode::unknown ? CursorHiddenReason::sampling_failed
                                         : CursorHiddenReason::unspecified;
  g_cursor_state_available = true;
}

void PublishSharedCursorPosition(SharedCursorPosition position) {
  std::lock_guard<std::mutex> lock(g_cursor_state_mutex);
  if (!g_cursor_state_available) return;
  ++g_cursor_state.generation;
  g_cursor_state.position = position;
  if (!position.Valid()) return;
  // A compositor may send a valid position before the first image. Keep an
  // explicit hidden or embedded state until the compositor changes it.
  if (g_cursor_state.render_mode == CursorRenderMode::unknown) {
    g_cursor_state.render_mode = CursorRenderMode::separate;
    g_cursor_state.visible = true;
    g_cursor_state.shape = RemoteCursorShape::default_cursor;
    g_cursor_state.hidden_reason = CursorHiddenReason::unspecified;
  }
  auto& bitmap = g_cursor_state.bitmap;
  if (bitmap && (bitmap->source_width != position.width || bitmap->source_height != position.height)) {
    CursorBitmap resized = *bitmap;
    resized.source_width = position.width;
    resized.source_height = position.height;
    bitmap = resized.Valid() ? std::make_shared<const CursorBitmap>(std::move(resized)) : nullptr;
  }
}

bool GetSharedCursorState(SharedCursorState* state) {
  if (!state) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_cursor_state_mutex);
  if (!g_cursor_state_available) {
    return false;
  }
  *state = g_cursor_state;
  return true;
}

void ClearSharedCursorState() {
  std::lock_guard<std::mutex> lock(g_cursor_state_mutex);
  ++g_cursor_state.generation;
  g_cursor_state.position = {};
  g_cursor_state.bitmap.reset();
  g_cursor_state.visible = false;
  g_cursor_state.shape = RemoteCursorShape::none;
  g_cursor_state.render_mode = CursorRenderMode::unknown;
  g_cursor_state.hidden_reason = CursorHiddenReason::sampling_failed;
  g_cursor_state_available = false;
}

}  // namespace crossdesk
