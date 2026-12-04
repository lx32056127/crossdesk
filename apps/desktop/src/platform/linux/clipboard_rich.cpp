#include "clipboard.h"
#include <SDL3/SDL_clipboard.h>
#include <memory>

namespace crossdesk {
std::optional<rich_clipboard::Bundle> Clipboard::GetRich() {
  using namespace rich_clipboard;
  Bundle result;
  size_t total = 4;
  for (const auto format : {Format::Text, Format::Html, Format::Rtf, Format::Png}) {
    const char* mime = Mime(format);
    if (!SDL_HasClipboardData(mime)) {
      if (format == Format::Text && SDL_HasClipboardData("text/plain")) mime = "text/plain";
      else if (format == Format::Rtf && SDL_HasClipboardData("application/rtf")) mime = "application/rtf";
      else continue;
    }
    size_t size = 0;
    auto* data = static_cast<char*>(SDL_GetClipboardData(mime, &size));
    if (!data) return std::nullopt;
    if (size <= kMaxBytes && total + 8 + size <= kMaxBytes) {
      Item item{format, std::string(data, size)};
      if (format != Format::Png && !item.bytes.empty() && item.bytes.back() == '\0') item.bytes.pop_back();
      if (ValidItem(item)) { total += 8 + item.bytes.size(); result.push_back(std::move(item)); }
    }
    SDL_free(data);
  }
  return result;
}
bool Clipboard::SetRich(const rich_clipboard::Bundle& bundle) {
  using namespace rich_clipboard;
  if (Encode(bundle).empty()) return false;
  // SDL keeps userdata even on some backend failures. Hold it until a
  // subsequent successful set, clearing the failed callback before freeing it.
  static std::unique_ptr<Bundle> offered;
  auto value = std::make_unique<Bundle>(bundle);
  std::vector<const char*> types;
  for (const auto& item : bundle) {
    types.push_back(Mime(item.format));
    if (item.format == Format::Text) types.push_back("text/plain");
    if (item.format == Format::Rtf) types.push_back("application/rtf");
  }
  const bool ok = SDL_SetClipboardData([](void* user, const char* mime, size_t* size) -> const void* {
    *size = 0;
    if (!mime) return nullptr;
    for (const auto& item : *static_cast<Bundle*>(user)) {
      if (std::string_view(mime) == Mime(item.format) ||
          (item.format == Format::Text && std::string_view(mime) == "text/plain") ||
          (item.format == Format::Rtf && std::string_view(mime) == "application/rtf")) {
        *size = item.bytes.size(); return item.bytes.data();
      }
    }
    return nullptr;
  }, nullptr, value.get(), types.data(), types.size());
  if (ok) offered = std::move(value);
  else SDL_ClearClipboardData();
  return ok;
}
}  // namespace crossdesk
