#include "clipboard.h"
#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>

namespace crossdesk {
namespace {
NSString* PasteboardType(rich_clipboard::Format format) {
  using rich_clipboard::Format;
  switch (format) {
    case Format::Text: return NSPasteboardTypeString;
    case Format::Html: return NSPasteboardTypeHTML;
    case Format::Rtf: return NSPasteboardTypeRTF;
    case Format::Png: return NSPasteboardTypePNG;
  }
  return nil;
}
}
std::optional<rich_clipboard::Bundle> Clipboard::GetRich() {
  using namespace rich_clipboard;
  @autoreleasepool {
    NSPasteboard* board = [NSPasteboard generalPasteboard];
    const auto sequence = board.changeCount;
    Bundle result;
    size_t total = 4;
    for (const auto format : {Format::Text, Format::Html, Format::Rtf, Format::Png}) {
      NSData* data = [board dataForType:PasteboardType(format)];
      if (!data && format == Format::Png) {
        // macOS screenshots commonly offer TIFF, not PNG. Check dimensions
        // before asking AppKit to allocate a bitmap representation.
        NSData* tiff = [board dataForType:NSPasteboardTypeTIFF];
        if (tiff && tiff.length <= kMaxBytes) {
          CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)tiff, nullptr);
          if (source) {
            NSDictionary* properties = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, nullptr));
            const uint64_t w = [properties[(__bridge NSString*)kCGImagePropertyPixelWidth] unsignedLongLongValue];
            const uint64_t h = [properties[(__bridge NSString*)kCGImagePropertyPixelHeight] unsignedLongLongValue];
            if (w && h && w <= 16384 && h <= 16384 && w * h <= kMaxPixels) {
              NSBitmapImageRep* bitmap = [NSBitmapImageRep imageRepWithData:tiff];
              data = [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            }
            CFRelease(source);
          }
        }
      }
      if (!data || !data.length || total + 8 + data.length > kMaxBytes) continue;
      Item item{format, std::string(static_cast<const char*>(data.bytes), data.length)};
      if (ValidItem(item)) { total += 8 + item.bytes.size(); result.push_back(std::move(item)); }
    }
    if (board.changeCount != sequence) return std::nullopt;
    return result;
  }
}
bool Clipboard::SetRich(const rich_clipboard::Bundle& bundle) {
  if (rich_clipboard::Encode(bundle).empty()) return false;
  @autoreleasepool {
    NSPasteboardItem* value = [[NSPasteboardItem alloc] init];
    for (const auto& item : bundle) {
      NSData* data = [NSData dataWithBytes:item.bytes.data() length:item.bytes.size()];
      if (![value setData:data forType:PasteboardType(item.format)]) return false;
    }
    NSPasteboard* board = [NSPasteboard generalPasteboard];
    [board clearContents];
    return [board writeObjects:@[value]] == YES;
  }
}
}  // namespace crossdesk
