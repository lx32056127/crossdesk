#pragma once

#include <windows.h>
#include <objidl.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>

#include "clipboard_file_promise.h"
#include "filesystem_utf8.h"

namespace crossdesk::clipboard_detail {

// Shell format discovery and Stat only inspect metadata. The first nonempty
// Read is the demand signal; it runs on OLE's worker apartment, never the UI.
class FileStream final : public IStream {
 public:
  FileStream(std::shared_ptr<ClipboardFilePromise> offer, size_t index)
      : offer_(std::move(offer)), index_(index) {}
  ~FileStream() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid != IID_IUnknown && iid != IID_IStream && iid != IID_ISequentialStream)
      return E_NOINTERFACE;
    *out = static_cast<IStream*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto refs = --refs_;
    if (!refs) delete this;
    return refs;
  }
  HRESULT STDMETHODCALLTYPE Read(void* bytes, ULONG count, ULONG* read) override {
    if (read) *read = 0;
    if (!count) return S_OK;
    if (!bytes) return STG_E_INVALIDPOINTER;
    std::lock_guard lock(mutex_);
    try {
      if (!files_) files_ = offer_->Wait();
      if (!files_ || index_ >= files_->paths.size()) return E_ABORT;
      if (file_ == INVALID_HANDLE_VALUE) {
        const auto path = PathFromUtf8(files_->paths[index_]);
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
      }
      LARGE_INTEGER offset{};
      offset.QuadPart = position_;
      if (!SetFilePointerEx(file_, offset, nullptr, FILE_BEGIN))
        return HRESULT_FROM_WIN32(GetLastError());
      DWORD actual = 0;
      if (!ReadFile(file_, bytes, count, &actual, nullptr))
        return HRESULT_FROM_WIN32(GetLastError());
      position_ += actual;
      if (read) *read = actual;
      return actual == count ? S_OK : S_FALSE;
    } catch (...) { return E_FAIL; }
  }
  HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG* written) override {
    if (written) *written = 0;
    return STG_E_ACCESSDENIED;
  }
  HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin,
                                  ULARGE_INTEGER* position) override {
    std::lock_guard lock(mutex_);
    if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
    const auto base = origin == STREAM_SEEK_SET ? int64_t{0}
        : origin == STREAM_SEEK_CUR ? position_
        : static_cast<int64_t>(offer_->entries()[index_].size);
    if (move.QuadPart < -base ||
        (move.QuadPart > 0 && base > (std::numeric_limits<int64_t>::max)() - move.QuadPart))
      return STG_E_INVALIDFUNCTION;
    position_ = base + move.QuadPart;
    if (position) position->QuadPart = position_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
  HRESULT STDMETHODCALLTYPE CopyTo(IStream* target, ULARGE_INTEGER count,
                                    ULARGE_INTEGER* read, ULARGE_INTEGER* written) override {
    if (read) read->QuadPart = 0;
    if (written) written->QuadPart = 0;
    if (!target) return STG_E_INVALIDPOINTER;
    std::array<char, 64 * 1024> buffer{};
    uint64_t copied = 0;
    while (copied < count.QuadPart) {
      ULONG actual = 0, sent = 0;
      const auto wanted = static_cast<ULONG>((std::min<uint64_t>)(buffer.size(), count.QuadPart - copied));
      const auto result = Read(buffer.data(), wanted, &actual);
      if (FAILED(result)) return result;
      if (read) read->QuadPart += actual;
      if (actual) {
        const auto output = target->Write(buffer.data(), actual, &sent);
        if (written) written->QuadPart += sent;
        if (FAILED(output)) return output;
        if (sent != actual) return STG_E_MEDIUMFULL;
        copied += actual;
      }
      if (actual < wanted) return S_FALSE;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE Revert() override { return STG_E_REVERTED; }
  HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
  HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
  HRESULT STDMETHODCALLTYPE Stat(STATSTG* info, DWORD flags) override {
    if (!info) return STG_E_INVALIDPOINTER;
    *info = {};
    info->type = STGTY_STREAM;
    info->grfMode = STGM_READ;
    info->cbSize.QuadPart = offer_->entries()[index_].size;
    if (!(flags & STATFLAG_NONAME)) {
      try {
        const auto name = PathFromUtf8(offer_->entries()[index_].name).wstring();
        const auto bytes = (name.size() + 1) * sizeof(wchar_t);
        info->pwcsName = static_cast<LPOLESTR>(CoTaskMemAlloc(bytes));
        if (!info->pwcsName) return E_OUTOFMEMORY;
        std::memcpy(info->pwcsName, name.c_str(), bytes);
      } catch (...) { return E_FAIL; }
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Clone(IStream** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    std::lock_guard lock(mutex_);
    auto* clone = new (std::nothrow) FileStream(offer_, index_);
    if (!clone) return E_OUTOFMEMORY;
    clone->position_ = position_;
    clone->files_ = files_;
    *out = clone;
    return S_OK;
  }

 private:
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<ClipboardFilePromise> offer_;
  const size_t index_;
  std::shared_ptr<ClipboardFilePromise::Files> files_;
  std::mutex mutex_;
  HANDLE file_ = INVALID_HANDLE_VALUE;
  int64_t position_ = 0;
};

}  // namespace crossdesk::clipboard_detail
