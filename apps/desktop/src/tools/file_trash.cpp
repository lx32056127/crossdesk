#include "file_trash.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace crossdesk {
bool MoveFileToTrash(const std::filesystem::path& path) {
  const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(initialized)) return false;
  bool recycled = false;
  {
    using Microsoft::WRL::ComPtr;
    ComPtr<IShellItem> source, parent, bin, destination;
    ComPtr<ITransferSource> transfer;
    // Explicitly invoke RecycleItem instead of DeleteItem/FOF_ALLOWUNDO,
    // which can permanently delete when the volume has no recycle bin.
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&source))) &&
        SUCCEEDED(source->GetParent(&parent)) &&
        SUCCEEDED(parent->BindToHandler(nullptr, BHID_Transfer, IID_PPV_ARGS(&transfer))) &&
        SUCCEEDED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin)))) {
      const auto result = transfer->RecycleItem(source.Get(), bin.Get(), TSF_NORMAL, &destination);
      recycled = SUCCEEDED(result) && destination;
    }
  }
  CoUninitialize();
  return recycled;
}
}
#elif defined(__linux__) && !defined(__OHOS__)
#include <dlfcn.h>
namespace crossdesk {
bool MoveFileToTrash(const std::filesystem::path& path) {
  // GIO implements the freedesktop trash specification, including other
  // volumes and trash metadata. Do not invent a non-restorable hidden folder.
  static void* library = dlopen("libgio-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
  if (!library) return false;
  struct GFile; struct GError; struct GCancellable;
  auto create = reinterpret_cast<GFile* (*)(const char*)>(dlsym(library, "g_file_new_for_path"));
  auto trash = reinterpret_cast<int (*)(GFile*, GCancellable*, GError**)>(dlsym(library, "g_file_trash"));
  auto unref = reinterpret_cast<void (*)(void*)>(dlsym(library, "g_object_unref"));
  auto free_error = reinterpret_cast<void (*)(GError*)>(dlsym(library, "g_error_free"));
  bool result = false;
  if (create && trash && unref && free_error) {
    if (auto* file = create(path.c_str())) {
      GError* error = nullptr;
      result = trash(file, nullptr, &error) != 0;
      if (error) free_error(error);
      unref(file);
    }
  }
  // GIO registers process-wide GTypes; keep one library reference for their
  // lifetime instead of unloading code still referenced by the type registry.
  return result;
}
}
#elif !defined(__APPLE__)
namespace crossdesk {
bool MoveFileToTrash(const std::filesystem::path&) { return false; }
}
#endif
