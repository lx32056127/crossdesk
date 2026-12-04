#include <shlobj.h>
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <new>
#include <thread>

#include "clipboard.h"
#include "clipboard_file_data_object.h"

namespace crossdesk {
namespace {

using clipboard_detail::FileDataObject;

// OLE can synchronously render data on its owning STA. Give that STA a separate
// message loop so even a synchronous paste leaves the desktop/progress UI live.
class ClipboardApartment {
 public:
  ClipboardApartment() {
    worker_ = std::thread([this] {
      const auto initialized = OleInitialize(nullptr);
      HWND window = nullptr;
      if (SUCCEEDED(initialized)) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"CrossDeskFileClipboard";
        RegisterClassW(&cls);
        window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                 cls.hInstance, this);
      }
      {
        std::lock_guard lock(mutex_);
        window_ = window;
        ready_ = true;
      }
      wake_.notify_all();
      if (window) {
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
        if (object_) {
          if (OleIsCurrentClipboard(object_) == S_OK) OleSetClipboard(nullptr);
          object_->Release();
        }
        DestroyWindow(window);
      }
      if (SUCCEEDED(initialized)) OleUninitialize();
    });
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [this] { return ready_; });
  }
  ~ClipboardApartment() {
    Clear();
    if (window_) PostMessageW(window_, WM_CLOSE, 0, 0);
    if (worker_.joinable()) worker_.join();
  }
  bool Set(std::shared_ptr<ClipboardFilePromise> offer) {
    Clear();
    if (!window_) return false;
    if (!SendMessageW(window_, WM_APP, 0, reinterpret_cast<LPARAM>(&offer))) return false;
    offer_ = std::move(offer);
    owner_ = GetClipboardOwner();
    return true;
  }
  void Clear() {
    // Wake a rendering GetData before sending work to its STA.
    if (offer_) offer_->Cancel();
    if (window_) SendMessageW(window_, WM_APP + 1, 0, 0);
    offer_.reset();
  }
  bool Owns(const std::shared_ptr<ClipboardFilePromise>& offer) const {
    return offer_ == offer && GetClipboardOwner() == owner_;
  }

 private:
  static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<ClipboardApartment*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      self = static_cast<ClipboardApartment*>(
          reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self && message == WM_APP) {
      auto* object =
          new FileDataObject(*reinterpret_cast<std::shared_ptr<ClipboardFilePromise>*>(lparam));
      if (FAILED(OleSetClipboard(object))) {
        object->Release();
        return FALSE;
      }
      self->object_ = object;
      return TRUE;
    }
    if (self && message == WM_APP + 1) {
      if (self->object_) {
        if (OleIsCurrentClipboard(self->object_) == S_OK) OleSetClipboard(nullptr);
        self->object_->Release();
        self->object_ = nullptr;
      }
      return 0;
    }
    if (message == WM_CLOSE) {
      PostQuitMessage(0);
      return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }
  HWND window_ = nullptr;
  FileDataObject* object_ = nullptr;  // OLE thread only.
  std::thread worker_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool ready_ = false;
  HWND owner_ = nullptr;
  std::shared_ptr<ClipboardFilePromise> offer_;  // UI thread only.
};
std::unique_ptr<ClipboardApartment> apartment;

}  // namespace

bool Clipboard::SetFileOffer(std::shared_ptr<ClipboardFilePromise> offer, FileOfferError* error) {
  if (error) *error = FileOfferError::PublishFailed;
  if (!offer || offer->entries().empty()) return false;
  if (!apartment) apartment = std::make_unique<ClipboardApartment>();
  if (!apartment->Set(offer)) return false;
  if (error) *error = FileOfferError::NoError;
  return true;
}
bool Clipboard::OwnsFileOffer(const std::shared_ptr<ClipboardFilePromise>& offer) {
  return apartment && apartment->Owns(offer);
}
void Clipboard::ClearFileOffer() {
  if (apartment) apartment->Clear();
}

}  // namespace crossdesk
