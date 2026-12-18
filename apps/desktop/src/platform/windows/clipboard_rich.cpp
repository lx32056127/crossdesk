#include "clipboard.h"
#include "clipboard_rich_formats.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <limits>
#include <utility>

namespace crossdesk {
namespace {
using Microsoft::WRL::ComPtr;
using namespace rich_clipboard;
struct ComScope {
  HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
};
ComPtr<IWICImagingFactory> Factory() {
  ComPtr<IWICImagingFactory> factory;
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
  return factory;
}
ComPtr<IWICBitmapFrameDecode> DecodeImage(IWICImagingFactory* factory, std::string_view bytes, REFGUID container) {
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (bytes.size() > std::numeric_limits<DWORD>::max() ||
      FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data())), DWORD(bytes.size())))) return {};
  // Use the requested codec; do not sniff arbitrary clipboard data.
  if (FAILED(factory->CreateDecoder(container, nullptr, &decoder)) ||
      FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnLoad)) || FAILED(decoder->GetFrame(0, &frame))) return {};
  UINT width = 0, height = 0;
  if (FAILED(frame->GetSize(&width, &height)) || !width || !height || width > 16384 || height > 16384 || uint64_t(width) * height > kMaxPixels) return {};
  return frame;
}
std::string ReadGlobal(UINT format, size_t limit) {
  HANDLE handle = GetClipboardData(format);
  if (!handle) return {};
  const auto size = GlobalSize(handle);
  if (!size || size > limit) return {};
  const auto* data = static_cast<const char*>(GlobalLock(handle));
  if (!data) return {};
  std::string result(data, size); GlobalUnlock(handle); return result;
}
void TrimNull(std::string& value) { while (!value.empty() && value.back() == '\0') value.pop_back(); }
struct Prepared {
  UINT format = 0;
  HGLOBAL memory = nullptr;
  Prepared(UINT kind, std::string_view bytes) : format(kind) {
    if (!format || bytes.empty()) return;
    memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (memory) {
      if (void* p = GlobalLock(memory)) { memcpy(p, bytes.data(), bytes.size()); GlobalUnlock(memory); }
      else { GlobalFree(memory); memory = nullptr; }
    }
  }
  Prepared(Prepared&& other) noexcept : format(other.format), memory(std::exchange(other.memory, nullptr)) {}
  ~Prepared() { if (memory) GlobalFree(memory); }
};
}  // namespace
namespace windows_clipboard {
bool PendingImage(uint64_t sampled_change) {
  if (sampled_change == GetClipboardSequenceNumber()) return false;
  static const UINT png = RegisterClipboardFormatW(L"PNG");
  return IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_DIBV5) ||
         IsClipboardFormatAvailable(CF_BITMAP) || (png && IsClipboardFormatAvailable(png));
}
bool ShouldDeferImageRead(uint64_t sampled_change, bool stream_focused) {
  // SDL may report a copy before the UI processes the loss of focus.
  const HWND active = GetActiveWindow();
  if (stream_focused && active && active == GetForegroundWindow()) return false;
  return PendingImage(sampled_change);
}
std::string PngFromDib(std::string_view dib) {
  if (dib.size() < sizeof(BITMAPINFOHEADER) || dib.size() > kMaxPixels * 4 + 4096) return {};
  BITMAPINFOHEADER info{}; memcpy(&info, dib.data(), sizeof(info));
  if ((info.biSize != sizeof(BITMAPINFOHEADER) && info.biSize != sizeof(BITMAPV4HEADER) && info.biSize != sizeof(BITMAPV5HEADER)) ||
      info.biSize > dib.size() || info.biWidth <= 0 || info.biWidth > 16384 || !info.biHeight ||
      info.biHeight < -16384 || info.biHeight > 16384 || info.biPlanes != 1 ||
      (info.biBitCount != 1 && info.biBitCount != 4 && info.biBitCount != 8 && info.biBitCount != 16 && info.biBitCount != 24 && info.biBitCount != 32) ||
      (info.biCompression != BI_RGB && info.biCompression != BI_BITFIELDS && info.biCompression != 6)) return {};
  if (info.biCompression != BI_RGB && info.biBitCount != 16 && info.biBitCount != 32) return {};
  const uint64_t height = info.biHeight < 0 ? -info.biHeight : info.biHeight;
  if (uint64_t(info.biWidth) * height > kMaxPixels) return {};
  if (info.biSize == sizeof(BITMAPV5HEADER)) {
    BITMAPV5HEADER v5{}; memcpy(&v5, dib.data(), sizeof(v5));
    // Linked/embedded profile layouts are not the portable screenshot format.
    if (v5.bV5ProfileData || v5.bV5ProfileSize) return {};
  }
  const uint64_t colors = info.biClrUsed ? info.biClrUsed : info.biBitCount <= 8 ? (1u << info.biBitCount) : 0;
  if (colors > 256 || (info.biBitCount <= 8 && colors > (1u << info.biBitCount))) return {};
  const uint64_t masks = info.biSize == sizeof(BITMAPINFOHEADER) ? (info.biCompression == BI_BITFIELDS ? 12 : info.biCompression == 6 ? 16 : 0) : 0;
  const uint64_t offset = info.biSize + masks + colors * sizeof(RGBQUAD);
  const uint64_t pitch = ((uint64_t(info.biWidth) * info.biBitCount + 31) / 32) * 4;
  if (offset > dib.size() || pitch * height > dib.size() - offset) return {};
  BITMAPFILEHEADER header{}; header.bfType = 0x4d42;
  header.bfSize = DWORD(sizeof(header) + offset + pitch * height);
  header.bfOffBits = DWORD(sizeof(header) + offset);
  std::string bmp(reinterpret_cast<const char*>(&header), sizeof(header));
  bmp.append(dib.substr(0, offset + pitch * height));
  ComScope com;
  auto factory = Factory(); if (!factory) return {};
  auto source = DecodeImage(factory.Get(), bmp, GUID_ContainerFormatBmp); if (!source) return {};
  ComPtr<IStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  // Some WIC encoders require the frame size and pixel format before WriteSource.
  WICPixelFormatGUID format{};
  if (FAILED(source->GetPixelFormat(&format)) ||
      FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
      FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(UINT(info.biWidth), UINT(height))) || FAILED(frame->SetPixelFormat(&format)) ||
      FAILED(frame->WriteSource(source.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
  STATSTG stat{}; HGLOBAL memory = nullptr;
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || !stat.cbSize.QuadPart || stat.cbSize.QuadPart > kMaxBytes ||
      FAILED(GetHGlobalFromStream(stream.Get(), &memory))) return {};
  const auto* data = static_cast<const char*>(GlobalLock(memory)); if (!data) return {};
  std::string result(data, size_t(stat.cbSize.QuadPart)); GlobalUnlock(memory); return result;
}
std::string DibFromPng(std::string_view png) {
  if (!PngSize(png)) return {};
  ComScope com;
  auto factory = Factory(); if (!factory) return {};
  auto source = DecodeImage(factory.Get(), png, GUID_ContainerFormatPng); if (!source) return {};
  UINT width = 0, height = 0;
  source->GetSize(&width, &height);
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
  BITMAPV5HEADER header{};
  header.bV5Size = sizeof(header); header.bV5Width = LONG(width); header.bV5Height = -LONG(height);
  header.bV5Planes = 1; header.bV5BitCount = 32; header.bV5Compression = BI_BITFIELDS;
  header.bV5SizeImage = width * height * 4;
  header.bV5RedMask = 0xff0000; header.bV5GreenMask = 0xff00; header.bV5BlueMask = 0xff; header.bV5AlphaMask = 0xff000000;
  header.bV5CSType = LCS_sRGB; header.bV5Intent = LCS_GM_IMAGES;
  std::string result(sizeof(header) + header.bV5SizeImage, '\0');
  memcpy(result.data(), &header, sizeof(header));
  if (FAILED(converter->CopyPixels(nullptr, width * 4, header.bV5SizeImage, reinterpret_cast<BYTE*>(result.data() + sizeof(header))))) return {};
  return result;
}
}  // namespace windows_clipboard

std::optional<rich_clipboard::Bundle> Clipboard::GetRich() {
  // OpenClipboard is exclusive. Keep only the raw copies inside the lock;
  // even text conversion and markup validation can delay a local paste.
  std::string text, html_data, rtf, png, dib;
  {
    if (!OpenClipboard(nullptr)) return std::nullopt;
    struct Close { ~Close() { CloseClipboard(); } } close;
    text = ReadGlobal(CF_UNICODETEXT, (kMaxTextBytes + 1) * sizeof(wchar_t));
    html_data = ReadGlobal(RegisterClipboardFormatW(L"HTML Format"), kMaxMarkupBytes + 4096);
    rtf = ReadGlobal(RegisterClipboardFormatW(L"Rich Text Format"), kMaxMarkupBytes + 1);
    png = ReadGlobal(RegisterClipboardFormatW(L"PNG"), kMaxBytes);
    if (png.empty()) dib = ReadGlobal(CF_DIBV5, kMaxPixels * 4 + 4096);
    if (png.empty() && dib.empty()) dib = ReadGlobal(CF_DIB, kMaxPixels * 4 + 4096);
  }
  Bundle result;
  if (!text.empty() && text.size() % sizeof(wchar_t) == 0) {
    // Global memory is bounded and need not be NUL terminated.
    std::wstring wide(text.size() / sizeof(wchar_t), L'\0');
    memcpy(wide.data(), text.data(), text.size());
    const auto end = wide.find(L'\0'); if (end != std::wstring::npos) wide.resize(end);
    const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    if (size > 0 && size <= kMaxTextBytes) {
      std::string utf8(size, '\0');
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), int(wide.size()), utf8.data(), size, nullptr, nullptr);
      result.push_back({Format::Text, std::move(utf8)});
    }
  }
  auto html = windows_clipboard::HtmlFragment(html_data);
  if (!html.empty() && Utf8(html)) result.push_back({Format::Html, std::move(html)});
  TrimNull(rtf);
  if (ValidItem({Format::Rtf, rtf})) result.push_back({Format::Rtf, std::move(rtf)});
  if (png.empty() && !dib.empty()) png = windows_clipboard::PngFromDib(dib);
  size_t total = 4; for (const auto& item : result) total += 8 + item.bytes.size();
  if (PngSize(png) && total + 8 + png.size() <= kMaxBytes) result.push_back({Format::Png, std::move(png)});
  return result;
}
bool Clipboard::SetRich(const rich_clipboard::Bundle& bundle) {
  const DWORD change = GetClipboardSequenceNumber();
  if (Encode(bundle).empty()) return false;
  std::vector<Prepared> prepared;
  for (const auto& item : bundle) {
    if (item.format == Format::Text) {
      const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, item.bytes.data(), int(item.bytes.size()), nullptr, 0);
      if (size <= 0) return false;
      std::wstring wide(size + 1, L'\0');
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, item.bytes.data(), int(item.bytes.size()), wide.data(), size);
      prepared.emplace_back(CF_UNICODETEXT, std::string_view(reinterpret_cast<const char*>(wide.data()), wide.size() * sizeof(wchar_t)));
    } else if (item.format == Format::Html) {
      auto value = windows_clipboard::HtmlClipboard(item.bytes); value += '\0';
      prepared.emplace_back(RegisterClipboardFormatW(L"HTML Format"), value);
    } else if (item.format == Format::Rtf) {
      auto value = item.bytes; value += '\0';
      prepared.emplace_back(RegisterClipboardFormatW(L"Rich Text Format"), value);
    } else if (item.format == Format::Png) {
      auto dib = windows_clipboard::DibFromPng(item.bytes);
      if (dib.empty()) return false;
      prepared.emplace_back(RegisterClipboardFormatW(L"PNG"), item.bytes);
      prepared.emplace_back(CF_DIBV5, dib);
    }
  }
  for (const auto& item : prepared) if (!item.memory) return false;
  static HWND owner = CreateWindowExW(0, L"STATIC", L"CrossDesk rich clipboard", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!owner || !OpenClipboard(owner)) return false;
  // A local screenshot can arrive while WIC is decoding the remote image.
  bool ok = GetClipboardSequenceNumber() == change && EmptyClipboard() != FALSE;
  if (ok) for (auto& item : prepared) {
    if (SetClipboardData(item.format, item.memory)) item.memory = nullptr;
    else ok = false;
  }
  CloseClipboard(); return ok;
}
}  // namespace crossdesk
