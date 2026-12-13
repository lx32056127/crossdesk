#ifndef CROSSDESK_CURSOR_BITMAP_H_
#define CROSSDESK_CURSOR_BITMAP_H_

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace crossdesk {
// Bounded ARGB runs: two hex digits for count followed by eight for a straight
// alpha pixel. Kept below the existing 64 KiB control-message ceiling.
struct CursorBitmap {
  static constexpr int kMaxSide = 256;
  static constexpr size_t kMaxEncoded = 48000;
  int width = 0, height = 0, hotspot_x = 0, hotspot_y = 0;
  int source_width=0,source_height=0;
  std::string argb_runs;
  bool Valid() const {
    if(source_width<0||source_height<0||source_width>32768||source_height>32768||
       (source_width==0)!=(source_height==0))return false;
    if (width < 1 || height < 1 || width > kMaxSide || height > kMaxSide ||
        hotspot_x < 0 || hotspot_y < 0 || hotspot_x >= width || hotspot_y >= height ||
        argb_runs.empty() || argb_runs.size() > kMaxEncoded || argb_runs.size() % 10) return false;
    size_t total=0;
    for(size_t i=0;i<argb_runs.size();i+=10) {
      unsigned count=0;
      for(size_t j=0;j<10;++j) {
        char c=argb_runs[i+j];
        int v=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;
        if(v<0)return false;
        if(j<2)count=(count<<4)|unsigned(v);
      }
      if(!count || (total+=count)>size_t(width)*height)return false;
    }
    return total==size_t(width)*height;
  }
  // XFixes and Quartz supply premultiplied pixels. Convert before encoding
  // so a receiver does not multiply antialiased edges by alpha a second time.
  static uint32_t StraightArgb(uint32_t value) {
    const uint32_t alpha = value >> 24;
    if (!alpha) return 0;
    if (alpha == 255) return value;
    const auto channel = [=](unsigned shift) {
      return std::min(255u, (((value >> shift) & 255u) * 255u + alpha / 2) / alpha);
    };
    return (alpha << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
  }
  // UI backends consume straight RGBA bytes, independent of host byte order.
  std::vector<uint8_t> DecodeRgba() const {
    if (!Valid()) return {};
    std::vector<uint8_t> rgba;
    rgba.reserve(size_t(width) * height * 4);
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    const auto byte = [&](size_t i) {
      return uint8_t(digit(argb_runs[i]) * 16 + digit(argb_runs[i + 1]));
    };
    for (size_t i = 0; i < argb_runs.size(); i += 10) {
      const uint8_t pixel[] = {byte(i + 4), byte(i + 6), byte(i + 8), byte(i + 2)};
      for (int count = byte(i); count; --count)
        rgba.insert(rgba.end(), pixel, pixel + 4);
    }
    return rgba;
  }
  uint32_t Id() const {
    if(argb_runs.empty())return 0;
    uint32_t hash=2166136261u;
    for(int value:{width,height,hotspot_x,hotspot_y,source_width,source_height})
      for(int shift=0;shift<32;shift+=8)hash=(hash^((value>>shift)&255))*16777619u;
    for(unsigned char c:argb_runs)hash=(hash^c)*16777619u;
    return hash?hash:1;
  }
  static CursorBitmap Encode(int width,int height,int x,int y,const std::vector<uint32_t>& pixels) {
    CursorBitmap result;
    if(width<1||height<1||width>kMaxSide||height>kMaxSide||x<0||x>=width||y<0||y>=height||
       pixels.size()!=size_t(width)*height)return result;
    result.width=width;result.height=height;result.hotspot_x=x;result.hotspot_y=y;
    constexpr char hex[]="0123456789abcdef";
    for(size_t i=0;i<pixels.size();) {
      size_t count=1;while(i+count<pixels.size()&&count<255&&pixels[i+count]==pixels[i])++count;
      if(result.argb_runs.size()+10>kMaxEncoded)return {};
      result.argb_runs+=hex[count>>4];result.argb_runs+=hex[count&15];
      for(int shift=28;shift>=0;shift-=4)result.argb_runs+=hex[(pixels[i]>>shift)&15];
      i+=count;
    }
    return result;
  }
};
} // namespace crossdesk
#endif
