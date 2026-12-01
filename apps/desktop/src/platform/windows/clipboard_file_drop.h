#pragma once

#include <windows.h>
#include <shlobj.h>
#include <cstring>
#include <string>
#include <vector>

#include "filesystem_utf8.h"

namespace crossdesk {
inline HGLOBAL MakeFileDrop(const std::vector<std::string>& paths) {
  if (paths.empty()) return nullptr;
  std::wstring list;
  for (const auto& path : paths) {
    const auto native = PathFromUtf8(path);
    if (!native.is_absolute()) return nullptr;
    list.append(native.native()); list.push_back(L'\0');
  }
  list.push_back(L'\0');
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT,
                               sizeof(DROPFILES) + list.size() * sizeof(wchar_t));
  if (!memory) return nullptr;
  auto* drop = static_cast<DROPFILES*>(GlobalLock(memory));
  if (!drop) { GlobalFree(memory); return nullptr; }
  drop->pFiles = sizeof(DROPFILES); drop->fWide = TRUE;
  memcpy(reinterpret_cast<char*>(drop) + sizeof(DROPFILES), list.data(),
         list.size() * sizeof(wchar_t));
  GlobalUnlock(memory);
  return memory;
}
}  // namespace crossdesk
