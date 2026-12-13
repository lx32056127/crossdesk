#include "runtime/cursor_state_provider.h"

#include <remote_action.h>

#if defined(__APPLE__)

#import <AppKit/AppKit.h>
#import <CoreGraphics/CGRemoteOperation.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "runtime/cursor_position.h"
#include "../../privacy/privacy_cursor_mac.h"

namespace crossdesk {
namespace {

// Quartz reports the arrow cursor's event hotspot. The visible apex in the
// current macOS system artwork is about 1.6 logical points above that hotspot
// (NSCursor.arrowCursor has a (5, 5) hotspot). Send this as presentation-only
// metadata so controllers can align their glyph without changing input.
constexpr double kDefaultArrowVisualTipYOffset = -1.6;

struct CursorFingerprint {
  uint64_t pixel_hash = 0;
  size_t width = 0;
  size_t height = 0;
  size_t bytes_per_row = 0;
  CFIndex pixel_bytes = 0;
  NSPoint hot_spot = NSZeroPoint;
};

struct KnownCursor {
  CursorFingerprint fingerprint;
  RemoteCursorShape shape = RemoteCursorShape::default_cursor;
};

bool FingerprintCursor(NSCursor* cursor, CursorFingerprint* fingerprint) {
  if (!cursor || !fingerprint || !cursor.image) return false;

  NSRect proposed_rect = {NSZeroPoint, cursor.image.size};
  CGImageRef image =
      [cursor.image CGImageForProposedRect:&proposed_rect
                                   context:nil
                                     hints:nil];
  if (!image) return false;

  CGDataProviderRef provider = CGImageGetDataProvider(image);
  if (!provider) return false;

  CFDataRef data = CGDataProviderCopyData(provider);
  if (!data) return false;

  // NSCursor.currentSystemCursor returns a fresh NSCursor/NSImage wrapper on
  // each query. Hash the decoded CGImage pixels so it can still be matched to
  // AppKit's semantic cursor instances without encoding a large TIFF every
  // frame.
  constexpr uint64_t kFnvOffsetBasis = 1469598103934665603ULL;
  constexpr uint64_t kFnvPrime = 1099511628211ULL;
  uint64_t hash = kFnvOffsetBasis;
  const UInt8* bytes = CFDataGetBytePtr(data);
  const CFIndex length = CFDataGetLength(data);
  for (CFIndex index = 0; index < length; ++index) {
    hash ^= bytes[index];
    hash *= kFnvPrime;
  }

  fingerprint->pixel_hash = hash;
  fingerprint->width = CGImageGetWidth(image);
  fingerprint->height = CGImageGetHeight(image);
  fingerprint->bytes_per_row = CGImageGetBytesPerRow(image);
  fingerprint->pixel_bytes = length;
  fingerprint->hot_spot = cursor.hotSpot;
  CFRelease(data);
  return true;
}

bool SameCursor(const CursorFingerprint& left,
                const CursorFingerprint& right) {
  return left.pixel_hash == right.pixel_hash && left.width == right.width &&
         left.height == right.height &&
         left.bytes_per_row == right.bytes_per_row &&
         left.pixel_bytes == right.pixel_bytes &&
         NSEqualPoints(left.hot_spot, right.hot_spot);
}

void AddKnownCursor(std::vector<KnownCursor>* cursors, NSCursor* cursor,
                    RemoteCursorShape shape) {
  CursorFingerprint fingerprint;
  if (FingerprintCursor(cursor, &fingerprint)) {
    cursors->push_back({fingerprint, shape});
  }
}

std::vector<KnownCursor> BuildKnownCursors() {
  std::vector<KnownCursor> cursors;
  cursors.reserve(40);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  AddKnownCursor(&cursors, NSCursor.arrowCursor,
                 RemoteCursorShape::default_cursor);
  AddKnownCursor(&cursors, NSCursor.pointingHandCursor,
                 RemoteCursorShape::pointer);
  AddKnownCursor(&cursors, NSCursor.crosshairCursor,
                 RemoteCursorShape::crosshair);
  AddKnownCursor(&cursors, NSCursor.IBeamCursor, RemoteCursorShape::text);
  AddKnownCursor(&cursors, NSCursor.IBeamCursorForVerticalLayout,
                 RemoteCursorShape::text);
  AddKnownCursor(&cursors, NSCursor.operationNotAllowedCursor,
                 RemoteCursorShape::not_allowed);
  AddKnownCursor(&cursors, NSCursor.dragLinkCursor, RemoteCursorShape::alias);
  AddKnownCursor(&cursors, NSCursor.dragCopyCursor, RemoteCursorShape::copy);
  AddKnownCursor(&cursors, NSCursor.openHandCursor, RemoteCursorShape::grab);
  AddKnownCursor(&cursors, NSCursor.closedHandCursor,
                 RemoteCursorShape::grabbing);
  AddKnownCursor(&cursors, NSCursor.resizeLeftRightCursor,
                 RemoteCursorShape::ew_resize);
  AddKnownCursor(&cursors, NSCursor.resizeUpDownCursor,
                 RemoteCursorShape::ns_resize);
  AddKnownCursor(&cursors, NSCursor.resizeUpCursor,
                 RemoteCursorShape::n_resize);
  AddKnownCursor(&cursors, NSCursor.resizeRightCursor,
                 RemoteCursorShape::e_resize);
  AddKnownCursor(&cursors, NSCursor.resizeDownCursor,
                 RemoteCursorShape::s_resize);
  AddKnownCursor(&cursors, NSCursor.resizeLeftCursor,
                 RemoteCursorShape::w_resize);
#pragma clang diagnostic pop

#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
  if (@available(macOS 15.0, *)) {
    // Window-frame resize artwork differs from the legacy divider cursors
    // above. Include every edge/corner and both one-way variants. Inward
    // arrows point toward the frame's center; outward arrows point away.
    struct FrameResizeCursorMapping {
      NSCursorFrameResizePosition position;
      RemoteCursorShape bidirectional;
      RemoteCursorShape inward;
      RemoteCursorShape outward;
    };
    constexpr FrameResizeCursorMapping mappings[] = {
        {NSCursorFrameResizePositionTop, RemoteCursorShape::ns_resize,
         RemoteCursorShape::s_resize, RemoteCursorShape::n_resize},
        {NSCursorFrameResizePositionLeft, RemoteCursorShape::ew_resize,
         RemoteCursorShape::e_resize, RemoteCursorShape::w_resize},
        {NSCursorFrameResizePositionBottom, RemoteCursorShape::ns_resize,
         RemoteCursorShape::n_resize, RemoteCursorShape::s_resize},
        {NSCursorFrameResizePositionRight, RemoteCursorShape::ew_resize,
         RemoteCursorShape::w_resize, RemoteCursorShape::e_resize},
        {NSCursorFrameResizePositionTopLeft, RemoteCursorShape::nwse_resize,
         RemoteCursorShape::se_resize, RemoteCursorShape::nw_resize},
        {NSCursorFrameResizePositionTopRight, RemoteCursorShape::nesw_resize,
         RemoteCursorShape::sw_resize, RemoteCursorShape::ne_resize},
        {NSCursorFrameResizePositionBottomLeft, RemoteCursorShape::nesw_resize,
         RemoteCursorShape::ne_resize, RemoteCursorShape::sw_resize},
        {NSCursorFrameResizePositionBottomRight, RemoteCursorShape::nwse_resize,
         RemoteCursorShape::nw_resize, RemoteCursorShape::se_resize},
    };
    for (const FrameResizeCursorMapping& mapping : mappings) {
      AddKnownCursor(
          &cursors,
          [NSCursor frameResizeCursorFromPosition:mapping.position
                                    inDirections:NSCursorFrameResizeDirectionsAll],
          mapping.bidirectional);
      AddKnownCursor(
          &cursors,
          [NSCursor frameResizeCursorFromPosition:mapping.position
                                    inDirections:NSCursorFrameResizeDirectionsInward],
          mapping.inward);
      AddKnownCursor(
          &cursors,
          [NSCursor frameResizeCursorFromPosition:mapping.position
                                    inDirections:NSCursorFrameResizeDirectionsOutward],
          mapping.outward);
    }
  }
#endif

  return cursors;
}

CursorBitmap ReadMacCursorBitmap(NSCursor* cursor) {
  // Quartz positions, the display bounds and NSCursor.hotSpot use points.
  // Rasterize at the same scale, including when the image has a Retina rep.
  const NSSize size = cursor.image.size;
  const NSPoint hotspot = cursor.hotSpot;
  if (!(size.width >= 1 && size.width <= CursorBitmap::kMaxSide &&
        size.height >= 1 && size.height <= CursorBitmap::kMaxSide &&
        hotspot.x >= 0 && hotspot.x < size.width && hotspot.y >= 0 && hotspot.y < size.height)) return {};
  const int width = int(std::ceil(size.width)), height = int(std::ceil(size.height));
  NSRect rect = {NSZeroPoint, size};
  CGImageRef image = [cursor.image CGImageForProposedRect:&rect context:nil hints:nil];
  if (!image) return {};
  std::vector<uint32_t> pixels(size_t(width) * height);
  CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
  if (!rgb) return {};
  CGContextRef context = CGBitmapContextCreate(pixels.data(), width, height, 8, width * 4, rgb,
      uint32_t(kCGBitmapByteOrder32Host) | uint32_t(kCGImageAlphaPremultipliedFirst));
  CGColorSpaceRelease(rgb);
  if (!context) return {};
  CGContextDrawImage(context, CGRectMake(0, 0, width, height), image);
  CGContextRelease(context);
  for (auto& pixel : pixels) pixel = CursorBitmap::StraightArgb(pixel);
  return CursorBitmap::Encode(width, height, int(hotspot.x), int(hotspot.y), pixels);
}

RemoteCursorShape ShapeFromMacCursor(const CursorFingerprint& fingerprint) {
  // Sampling begins from the UI tick, after AppKit has initialized its cursor
  // catalog. Cache those fingerprints because only the current cursor needs
  // to be decoded on subsequent frames.
  static const std::vector<KnownCursor> known_cursors = BuildKnownCursors();
  for (const KnownCursor& known : known_cursors) {
    if (SameCursor(fingerprint, known.fingerprint)) return known.shape;
  }
  return RemoteCursorShape::default_cursor;
}

}  // namespace

struct CursorStateProvider::Impl {
  CursorFingerprint fingerprint;
  NSSize size = NSZeroSize;
  RemoteCursorShape shape = RemoteCursorShape::default_cursor;
};

CursorStateProvider::CursorStateProvider() : impl_(std::make_unique<Impl>()) {}
CursorStateProvider::~CursorStateProvider() = default;

bool CursorStateProvider::Sample(const std::vector<DisplayInfo>& displays,
                                 int preferred_display, CursorState* state) {
  if (!state) return false;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  NSCursor* cursor = NSCursor.currentSystemCursor;
  const bool privacy_hidden = IsMacPrivacyCursorHidden();
  const bool visible = CGCursorIsVisible() || privacy_hidden;
  if (!cursor && privacy_hidden) cursor = NSCursor.arrowCursor;
#pragma clang diagnostic pop

  state->seq = 0;
  state->visible = visible && cursor != nil;
  state->bitmap_id = 0;
  state->shape = state->visible ? RemoteCursorShape::default_cursor : RemoteCursorShape::none;
  CursorFingerprint sample;
  if (state->visible && FingerprintCursor(cursor, &sample)) {
    if (!SameCursor(sample, impl_->fingerprint) || !NSEqualSizes(cursor.image.size, impl_->size)) {
      impl_->fingerprint = sample;
      impl_->size = cursor.image.size;
      impl_->shape = ShapeFromMacCursor(sample);
      bitmap_ = ReadMacCursorBitmap(cursor);
    }
    state->shape = impl_->shape;
  } else {
    impl_->size = NSZeroSize;
    bitmap_ = {};
  }
  ResetCursorPosition(state);
  CGEventRef event = CGEventCreate(nullptr);
  if (event) {
    const CGPoint location = CGEventGetLocation(event);
    NormalizeCursorPosition(location.x, location.y, displays,
                            preferred_display, state);
    if (state->position_valid && !bitmap_.argb_runs.empty()) {
      bitmap_.source_width = displays[state->display_id].width;
      bitmap_.source_height = displays[state->display_id].height;
      if (bitmap_.Valid()) state->bitmap_id = bitmap_.Id();
    }
    if (state->position_valid && state->visible && !state->bitmap_id &&
        state->shape == RemoteCursorShape::default_cursor &&
        state->display_id >= 0 &&
        state->display_id < static_cast<int>(displays.size())) {
      const double display_height =
          std::max(displays[state->display_id].height, 1);
      state->visual_offset_y = static_cast<float>(
          kDefaultArrowVisualTipYOffset / display_height);
    }
    CFRelease(event);
  }
  return true;
}

}  // namespace crossdesk

#endif
