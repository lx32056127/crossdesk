#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk::rich_clipboard {
inline constexpr uint32_t kVersion = 1;
inline constexpr size_t kMaxBytes = 16 * 1024 * 1024;
inline constexpr size_t kMaxTextBytes = 128 * 1024;
inline constexpr size_t kMaxMarkupBytes = 2 * 1024 * 1024;
inline constexpr uint64_t kMaxPixels = 16 * 1024 * 1024;
inline constexpr size_t kChunkBytes = 16 * 1024, kWindowBytes = 64 * 1024;
inline constexpr size_t kHeaderBytes = 24;
enum class Format : uint32_t { Text = 1, Html = 2, Rtf = 3, Png = 4 };
struct Item {
  Format format;
  std::string bytes;
  bool operator==(const Item& other) const { return format == other.format && bytes == other.bytes; }
};
using Bundle = std::vector<Item>;
inline uint32_t Read32(const char* p) {
  const auto* b = reinterpret_cast<const unsigned char*>(p);
  return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
}
inline void Write32(char* p, uint32_t n) { for (int i = 0; i < 4; ++i) p[i] = char(n >> (8 * i)); }
inline bool Utf8(std::string_view value) {
  const auto* p = reinterpret_cast<const unsigned char*>(value.data());
  for (size_t i = 0; i < value.size();) {
    uint32_t n = p[i++];
    if (!n) return false;
    if (n < 128) continue;
    const int extra = n >= 0xc2 && n <= 0xdf ? 1 : n >= 0xe0 && n <= 0xef ? 2 : n >= 0xf0 && n <= 0xf4 ? 3 : -1;
    if (extra < 0 || size_t(extra) > value.size() - i) return false;
    n &= 0x7f >> (extra + 1);
    for (int j = 0; j < extra; ++j) {
      const auto b = p[i++];
      if ((b & 0xc0) != 0x80) return false;
      n = (n << 6) | (b & 0x3f);
    }
    if (n < (extra == 1 ? 0x80u : extra == 2 ? 0x800u : 0x10000u) || n > 0x10ffff || (n >= 0xd800 && n <= 0xdfff)) return false;
  }
  return true;
}
inline bool PngSize(std::string_view bytes, uint32_t* width = nullptr, uint32_t* height = nullptr) {
  if (bytes.size() < 33 || bytes.size() > kMaxBytes || bytes.substr(0, 8) != std::string_view("\x89PNG\r\n\x1a\n", 8) ||
      bytes.substr(8, 8) != std::string_view("\0\0\0\x0dIHDR", 8)) return false;
  const auto be = [&](size_t at) {
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data() + at);
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
  };
  const auto w = be(16), h = be(20);
  if (!w || !h || w > 16384 || h > 16384 || uint64_t(w) * h > kMaxPixels) return false;
  if (width) *width = w;
  if (height) *height = h;
  return true;
}
inline bool ValidItem(const Item& item) {
  if (item.bytes.empty()) return false;
  switch (item.format) {
    case Format::Text: return item.bytes.size() <= kMaxTextBytes && Utf8(item.bytes);
    case Format::Html: return item.bytes.size() <= kMaxMarkupBytes && Utf8(item.bytes);
    case Format::Rtf: return item.bytes.size() <= kMaxMarkupBytes && item.bytes.compare(0, 5, "{\\rtf") == 0;
    case Format::Png: return PngSize(item.bytes);
  }
  return false;
}
inline std::string Encode(const Bundle& bundle) {
  if (bundle.empty() || bundle.size() > 4) return {};
  uint32_t seen = 0;
  std::string result(4, '\0');
  Write32(result.data(), uint32_t(bundle.size()));
  for (const auto& item : bundle) {
    if (!ValidItem(item)) return {};
    const auto tag = uint32_t(item.format);
    if ((seen & (1u << tag)) || item.bytes.size() + 8 > kMaxBytes - result.size()) return {};
    seen |= 1u << tag;
    const auto at = result.size(); result.resize(at + 8);
    Write32(result.data() + at, tag);
    Write32(result.data() + at + 4, uint32_t(item.bytes.size()));
    result += item.bytes;
  }
  return result;
}
inline std::optional<Bundle> Decode(std::string_view bytes) {
  if (bytes.size() < 4 || bytes.size() > kMaxBytes) return std::nullopt;
  const auto count = Read32(bytes.data());
  if (!count || count > 4) return std::nullopt;
  Bundle result;
  uint32_t seen = 0;
  bytes.remove_prefix(4);
  for (uint32_t i = 0; i < count; ++i) {
    if (bytes.size() < 8) return std::nullopt;
    const auto tag = Read32(bytes.data()), length = Read32(bytes.data() + 4);
    bytes.remove_prefix(8);
    if (tag < 1 || tag > 4 || (seen & (1u << tag)) || length > bytes.size()) return std::nullopt;
    Item item{Format(tag), std::string(bytes.substr(0, length))};
    if (!ValidItem(item)) return std::nullopt;
    seen |= 1u << tag;
    result.push_back(std::move(item)); bytes.remove_prefix(length);
  }
  return bytes.empty() ? std::optional<Bundle>(std::move(result)) : std::nullopt;
}
inline const char* Mime(Format format) {
  switch (format) {
    case Format::Text: return "text/plain;charset=utf-8";
    case Format::Html: return "text/html";
    case Format::Rtf: return "text/rtf";
    case Format::Png: return "image/png";
  }
  return "";
}

enum class Kind : uint32_t { Data = 1, Ack = 2, Cancel = 3 };
inline std::string Frame(Kind kind, uint64_t id, uint32_t total = 0, uint32_t offset = 0, std::string_view bytes = {}) {
  std::string result(kHeaderBytes, '\0');
  result.replace(0, 4, "CRC1");
  Write32(result.data() + 4, uint32_t(kind));
  Write32(result.data() + 8, uint32_t(id)); Write32(result.data() + 12, uint32_t(id >> 32));
  Write32(result.data() + 16, total); Write32(result.data() + 20, offset);
  result.append(bytes); return result;
}
inline bool IsFrame(std::string_view data) {
  return data.size() >= kHeaderBytes && data.size() <= kHeaderBytes + kChunkBytes && data.substr(0, 4) == "CRC1";
}
inline uint64_t FrameId(std::string_view data) {
  return uint64_t(Read32(data.data() + 8)) | uint64_t(Read32(data.data() + 12)) << 32;
}

// One channel per authenticated connection. Call on its owning UI thread.
// A bounded ACK window keeps images from flooding the reliable data queue.
// ACK means bytes received, not that the target application pasted the value.
class Channel {
 public:
  using Send = std::function<bool(const std::string&)>;
  void Start(std::shared_ptr<const std::string> bytes, int64_t now, const Send& send) {
    CancelSend(send);
    if (!bytes || bytes->empty() || bytes->size() > kMaxBytes || next_id_ == UINT64_MAX) return;
    output_ = std::move(bytes); out_id_ = ++next_id_; sent_ = acked_ = 0; out_time_ = now;
  }
  void CancelSend(const Send& send) {
    if (output_) send(Frame(Kind::Cancel, out_id_));
    output_.reset(); sent_ = acked_ = 0;
  }
  void CancelReceive() { input_.clear(); in_total_ = 0; }
  void Pump(int64_t now, const Send& send) {
    if (in_total_ && now - in_time_ >= 10000) CancelReceive();
    if (!output_) return;
    if (now - out_time_ >= 10000) { CancelSend(send); return; }
    // At most one window per scheduling pass, even after a long pause.
    for (size_t count = 0; count < kWindowBytes / kChunkBytes && output_ && sent_ < output_->size() && sent_ - acked_ < kWindowBytes; ++count) {
      const auto length = std::min(kChunkBytes, output_->size() - sent_);
      const auto packet = Frame(Kind::Data, out_id_, uint32_t(output_->size()), uint32_t(sent_), std::string_view(*output_).substr(sent_, length));
      if (!send(packet)) { CancelSend(send); break; }
      sent_ += length;
    }
  }
  std::optional<Bundle> Receive(std::string_view packet, int64_t now, bool allowed, const Send& send) {
    if (!IsFrame(packet)) return std::nullopt;
    const auto id = FrameId(packet);
    const auto kind = Kind(Read32(packet.data() + 4));
    const auto total = Read32(packet.data() + 16), offset = Read32(packet.data() + 20);
    const auto bytes = packet.substr(kHeaderBytes);
    if (!id) return std::nullopt;
    if (kind == Kind::Ack) {
      if (bytes.empty() && output_ && id == out_id_ && total == output_->size() && offset > acked_ && offset <= sent_) {
        acked_ = offset; out_time_ = now;
        if (acked_ == output_->size()) output_.reset();
      }
      return std::nullopt;
    }
    if (kind == Kind::Cancel) {
      if (bytes.empty() && !total && !offset && id >= in_id_) { in_id_ = id; CancelReceive(); }
      return std::nullopt;
    }
    if (kind != Kind::Data || !total || total > kMaxBytes || bytes.empty() || offset > total || bytes.size() > total - offset) return std::nullopt;
    if (id < in_id_) return std::nullopt;
    if (!allowed) { in_id_ = id; CancelReceive(); return std::nullopt; }
    if (!offset && id > in_id_) { CancelReceive(); in_id_ = id; in_total_ = total; }
    if (id != in_id_ || total != in_total_ || offset != input_.size()) return std::nullopt;
    input_.append(bytes); in_time_ = now;
    send(Frame(Kind::Ack, id, total, uint32_t(input_.size())));
    if (input_.size() != in_total_) return std::nullopt;
    auto result = Decode(input_); CancelReceive(); return result;
  }
  bool Sending() const { return bool(output_); }
  size_t PendingBytes() const { return sent_ - acked_; }
  size_t ReceivingBytes() const { return input_.size(); }
 private:
  std::shared_ptr<const std::string> output_;
  uint64_t next_id_ = 0, out_id_ = 0, in_id_ = 0;
  size_t sent_ = 0, acked_ = 0;
  std::string input_;
  uint32_t in_total_ = 0;
  int64_t out_time_ = 0, in_time_ = 0;
};
}  // namespace crossdesk::rich_clipboard
