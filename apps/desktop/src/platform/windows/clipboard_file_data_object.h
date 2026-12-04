#pragma once

#include <windows.h>
#include <shlobj.h>

#include "clipboard_file_stream.h"

namespace crossdesk::clipboard_detail {

class FileDataObject final : public IDataObject, public IDataObjectAsyncCapability {
 public:
  explicit FileDataObject(std::shared_ptr<ClipboardFilePromise> offer) : offer_(std::move(offer)) {
    effect_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Preferred DropEffect"));
    descriptor_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileGroupDescriptorW"));
    contents_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileContents"));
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
    if (!offer_->valid()) return DV_E_FORMATETC;
    if (format->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
    if ((format->cfFormat == descriptor_ || format->cfFormat == effect_) &&
        (format->tymed & TYMED_HGLOBAL) && format->lindex == -1)
      return S_OK;
    if (format->cfFormat == contents_ && (format->tymed & TYMED_ISTREAM) &&
        format->lindex >= 0 && static_cast<size_t>(format->lindex) < offer_->entries().size() &&
        !offer_->entries()[format->lindex].directory)
      return S_OK;
    return DV_E_FORMATETC;
  }
  HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
    if (!medium) return E_POINTER;
    *medium = {};
    const auto supported = QueryGetData(format);
    if (FAILED(supported)) return supported;
    if (format->cfFormat == contents_) {
      auto* stream = new (std::nothrow) clipboard_detail::FileStream(offer_, format->lindex);
      if (!stream) return E_OUTOFMEMORY;
      medium->tymed = TYMED_ISTREAM;
      medium->pstm = stream;
      return S_OK;
    }
    HGLOBAL memory = nullptr;
    if (format->cfFormat == descriptor_) {
      const auto& entries = offer_->entries();
      const size_t bytes = offsetof(FILEGROUPDESCRIPTORW, fgd) + entries.size() * sizeof(FILEDESCRIPTORW);
      memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
      if (!memory) return E_OUTOFMEMORY;
      auto* group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(memory));
      if (!group) { GlobalFree(memory); return E_OUTOFMEMORY; }
      group->cItems = static_cast<UINT>(entries.size());
      bool valid = true;
      try {
        for (size_t i = 0; i < entries.size(); ++i) {
          auto name = PathFromUtf8(entries[i].name).wstring();
          std::replace(name.begin(), name.end(), L'/', L'\\');
          auto& file = group->fgd[i];
          if (name.size() >= MAX_PATH) { valid = false; break; }
          file.dwFlags = FD_ATTRIBUTES | FD_UNICODE | FD_PROGRESSUI;
          if (!entries[i].directory) file.dwFlags |= FD_FILESIZE;
          file.dwFileAttributes = entries[i].directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
          file.nFileSizeHigh = static_cast<DWORD>(entries[i].size >> 32);
          file.nFileSizeLow = static_cast<DWORD>(entries[i].size);
          std::memcpy(file.cFileName, name.c_str(), (name.size() + 1) * sizeof(wchar_t));
        }
      } catch (...) { valid = false; }
      GlobalUnlock(memory);
      if (!valid) { GlobalFree(memory); return DV_E_FORMATETC; }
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
    FORMATETC formats[] = {{descriptor_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
                           {contents_, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM},
                           {effect_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}};
    return SHCreateStdEnumFmtEtc(3, formats, out);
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
  CLIPFORMAT effect_, descriptor_, contents_;
  BOOL async_ = TRUE, operation_ = FALSE;
};

}  // namespace crossdesk::clipboard_detail
