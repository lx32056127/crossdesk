#pragma once
#include <rich_clipboard.h>
#include <charconv>
#include <cstdio>

namespace crossdesk::windows_clipboard {
inline std::string HtmlFragment(std::string_view value) {
  const auto header = value.substr(0, std::min(size_t(4096), value.size()));
  const auto number = [&](std::string_view key) -> std::optional<size_t> {
    auto at = header.find(key);
    if (at == std::string_view::npos || (at && header[at - 1] != '\n')) return {};
    at += key.size();
    while (at < header.size() && header[at] == ' ') ++at;
    size_t n = 0;
    const auto result = std::from_chars(header.data() + at, header.data() + header.size(), n);
    if (result.ec != std::errc{} || result.ptr == header.data() + header.size() || (*result.ptr != '\r' && *result.ptr != '\n')) return {};
    return n;
  };
  const auto start = number("StartFragment:"), end = number("EndFragment:");
  if (start && end && *start < *end && *end <= value.size() && *end - *start <= rich_clipboard::kMaxMarkupBytes)
    return std::string(value.substr(*start, *end - *start));
  return {};
}
inline std::string HtmlClipboard(std::string_view fragment) {
  if (fragment.empty() || fragment.size() > rich_clipboard::kMaxMarkupBytes || !rich_clipboard::Utf8(fragment)) return {};
  const std::string prefix = "<html><body><!--StartFragment-->", suffix = "<!--EndFragment--></body></html>";
  constexpr char pattern[] = "Version:1.0\r\nStartHTML:%010u\r\nEndHTML:%010u\r\nStartFragment:%010u\r\nEndFragment:%010u\r\n";
  char header[160];
  const auto header_size = std::snprintf(header, sizeof(header), pattern, 0u, 0u, 0u, 0u);
  const auto start = unsigned(header_size + prefix.size()), end = unsigned(start + fragment.size());
  std::snprintf(header, sizeof(header), pattern, unsigned(header_size), unsigned(end + suffix.size()), start, end);
  return std::string(header) + prefix + std::string(fragment) + suffix;
}
#ifdef _WIN32
// Format and sequence queries do not open the clipboard or render delayed data.
bool PendingImage(uint64_t sampled_change);
bool ShouldDeferImageRead(uint64_t sampled_change, bool stream_focused);
#endif
// WIC conversion, bounded by the same pixel and byte limits as the wire.
// These helpers never open or modify the system clipboard.
std::string PngFromDib(std::string_view dib);
std::string DibFromPng(std::string_view png);
}  // namespace crossdesk::windows_clipboard
