#include <shlobj.h>
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <new>
#include <thread>

#include "clipboard.h"
#include "clipboard_file_drop.h"

namespace crossdesk {
namespace {

// A paste target can keep using the paths after the next Ctrl+C. Tie the
// underlying cache to the returned STGMEDIUM as well as the clipboard object.
class FileDropMedium final : public IUnknown {
 public:
  FileDropMedium(HGLOBAL memory, std::shared_ptr<ClipboardFilePromise::Files> files)
      : memory_(memory), files_(std::move(files)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid != IID_IUnknown) return E_NOINTERFACE;
    *out = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto refs = --refs_;
    if (!refs) delete this;
    return refs;
  }

 private:
  ~FileDropMedium() { GlobalFree(memory_); }
  std::atomic<ULONG> refs_{1};
  HGLOBAL memory_;
  std::shared_ptr<ClipboardFilePromise::Files> files_;
};

class FileDataObject final : public IDataObject, public IDataObjectAsyncCapability {
 public:
  explicit FileDataObject(std::shared_ptr<ClipboardFilePromise> offer) : offer_(std::move(offer)) {
    effect_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Preferred DropEffect"));
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid == IID_IUnknown || iid == IID_IDataObject)
      *out = static_cast<IDataObject*>(this);
    else if (iid == __uuidof(IDataObjectAsyncCapability))
      *out = static_cast<IDataObjectAsyncCapability*>(this);
    else
      return E_NOINTERFACE;
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto n = --refs_;
    if (!n) delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
    if (!format) return E_POINTER;
    if (!files_ && !offer_->valid()) return DV_E_FORMATETC;
    if (format->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
    if ((format->cfFormat == CF_HDROP || format->cfFormat == effect_) &&
        (format->tymed & TYMED_HGLOBAL) && format->lindex == -1)
      return S_OK;
    return DV_E_FORMATETC;
  }
  HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
    if (!medium) return E_POINTER;
    *medium = {};
    const auto supported = QueryGetData(format);
    if (FAILED(supported)) return supported;
    HGLOBAL memory = nullptr;
    if (format->cfFormat == CF_HDROP) {
      // The transfer worker resolves the complete batch. An early paste waits
      // on this OLE apartment while the application continues receiving data.
      if (!files_) files_ = offer_->Wait();
      if (!files_) return E_ABORT;
      memory = MakeFileDrop(files_->paths);
      if (!memory) return E_OUTOFMEMORY;
      medium->pUnkForRelease = new (std::nothrow) FileDropMedium(memory, files_);
      if (!medium->pUnkForRelease) {
        GlobalFree(memory);
        return E_OUTOFMEMORY;
      }
    } else {
      memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
      if (memory) {
        auto* effect = static_cast<DWORD*>(GlobalLock(memory));
        if (!effect) { GlobalFree(memory); return E_OUTOFMEMORY; }
        *effect = DROPEFFECT_COPY;
        GlobalUnlock(memory);
      }
    }
    if (!memory) return E_OUTOFMEMORY;
    medium->tymed = TYMED_HGLOBAL;
    medium->hGlobal = memory;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
    if (!out) return E_POINTER;
    out->ptd = nullptr;
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
    if (direction != DATADIR_GET) return E_NOTIMPL;
    FORMATETC formats[] = {{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
                           {effect_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}};
    return SHCreateStdEnumFmtEtc(2, formats, out);
  }
  HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }
  HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
  HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }
  HRESULT STDMETHODCALLTYPE SetAsyncMode(BOOL value) override {
    async_ = value;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetAsyncMode(BOOL* value) override {
    if (!value) return E_POINTER;
    *value = async_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE StartOperation(IBindCtx*) override {
    if (!operation_) {
      operation_ = TRUE;
      AddRef();
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE InOperation(BOOL* value) override {
    if (!value) return E_POINTER;
    *value = operation_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE EndOperation(HRESULT, IBindCtx*, DWORD) override {
    if (operation_) {
      operation_ = FALSE;
      Release();
    }
    return S_OK;
  }

 private:
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<ClipboardFilePromise> offer_;
  std::shared_ptr<ClipboardFilePromise::Files> files_;
  CLIPFORMAT effect_;
  BOOL async_ = TRUE, operation_ = FALSE;
};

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
  if (!offer->Request()) {
    apartment->Clear();
    return false;
  }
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
