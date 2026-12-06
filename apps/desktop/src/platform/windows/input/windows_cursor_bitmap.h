#ifndef CROSSDESK_WINDOWS_CURSOR_BITMAP_H_
#define CROSSDESK_WINDOWS_CURSOR_BITMAP_H_
#include <cursor_bitmap.h>
#include <windows.h>
#include <cstring>
#include "../screen_capturer/capture_dib.h"

namespace crossdesk {
// Rendering against black and white preserves alpha for both ARGB and legacy
// AND/XOR cursor masks. XOR-only inversion has no background-independent color;
// use its white silhouette instead of accidentally making it transparent.
inline CursorBitmap ReadWindowsCursorBitmap(HCURSOR handle) {
  if(!handle)return {};
  struct Icon {
    HICON copy;
    ICONINFO info{};
    explicit Icon(HCURSOR cursor):copy(CopyIcon(cursor)){}
    ~Icon(){if(info.hbmColor)DeleteObject(info.hbmColor);if(info.hbmMask)DeleteObject(info.hbmMask);if(copy)DestroyIcon(copy);}
  } icon(handle);
  if(!icon.copy || !GetIconInfo(icon.copy,&icon.info))return {};
  BITMAP bm{};
  if(!GetObject(icon.info.hbmColor?icon.info.hbmColor:icon.info.hbmMask,sizeof(bm),&bm))return {};
  const int width=bm.bmWidth, height=icon.info.hbmColor?bm.bmHeight:bm.bmHeight/2;
  if(width<1||height<1||width>CursorBitmap::kMaxSide||height>CursorBitmap::kMaxSide||
     icon.info.xHotspot>=unsigned(width)||icon.info.yHotspot>=unsigned(height))return {};
  CaptureDib black, white;
  if(!black.EnsureSize(width,height)||!white.EnsureSize(width,height))return {};
  std::memset(black.bits(),0,size_t(width)*height*4);
  std::memset(white.bits(),255,size_t(width)*height*4);
  if(!DrawIconEx(black.dc(),0,0,icon.copy,width,height,0,nullptr,DI_NORMAL) ||
     !DrawIconEx(white.dc(),0,0,icon.copy,width,height,0,nullptr,DI_NORMAL))return {};
  GdiFlush();
  std::vector<uint32_t> pixels(size_t(width)*height);
  for(size_t i=0;i<pixels.size();++i) {
    const auto* b=black.bits()+i*4;const auto* w=white.bits()+i*4;
    int delta=std::max({int(w[0])-b[0],int(w[1])-b[1],int(w[2])-b[2]});
    int alpha=255-std::clamp(delta,0,255);
    const auto component=[&](int channel){return alpha?std::min(255,int(b[channel])*255/alpha):0;};
    pixels[i]=(uint32_t(alpha)<<24)|(uint32_t(component(2))<<16)|(uint32_t(component(1))<<8)|component(0);
  }
  return CursorBitmap::Encode(width,height,int(icon.info.xHotspot),int(icon.info.yHotspot),pixels);
}
} // namespace crossdesk
#endif
