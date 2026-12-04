#include "platform/windows/clipboard_file_data_object.h"

#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

using namespace crossdesk;
using namespace std::chrono_literals;

namespace {
void Check(bool valid, const char* message) { if (!valid) throw std::runtime_error(message); }
void Exercise(const std::filesystem::path& source) {
  std::atomic<int> requests{0};
  auto offer = std::make_shared<ClipboardFilePromise>(
      std::vector<ClipboardFilePromise::Entry>{{1, "clipboard.bin", 7}});
  offer->SetRequest([&] {
    ++requests;
    auto files = std::make_shared<ClipboardFilePromise::Files>();
    const auto path = source.u8string();
    files->paths.emplace_back(path.begin(), path.end());
    offer->Resolve(files);
  });
  auto* object = new clipboard_detail::FileDataObject(offer);
  const auto descriptor = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileGroupDescriptorW"));
  const auto contents = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"FileContents"));
  FORMATETC format{descriptor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  Check(object->QueryGetData(&format) == S_OK, "descriptor unavailable");
  STGMEDIUM medium{};
  Check(object->GetData(&format, &medium) == S_OK, "descriptor read failed");
  auto* group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
  Check(group && group->cItems == 1 && group->fgd[0].nFileSizeLow == 7, "incorrect descriptor");
  GlobalUnlock(medium.hGlobal);
  ReleaseStgMedium(&medium);
  Check(requests == 0, "metadata fetched file contents");
  format.cfFormat = CF_HDROP;
  Check(FAILED(object->QueryGetData(&format)), "eager local file-drop advertised");
  format = {contents, nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
  Check(object->GetData(&format, &medium) == S_OK, "file stream unavailable");
  STATSTG stat{};
  Check(medium.pstm->Stat(&stat, STATFLAG_NONAME) == S_OK && stat.cbSize.QuadPart == 7, "stream stat failed");
  LARGE_INTEGER start{};
  Check(medium.pstm->Seek(start, STREAM_SEEK_SET, nullptr) == S_OK, "seek failed");
  Check(medium.pstm->Read(nullptr, 0, nullptr) == S_OK && requests == 0, "empty read fetched bytes");
  char bytes[8]{};
  ULONG count = 0;
  Check(medium.pstm->Read(bytes, 7, &count) == S_OK && count == 7 && std::string(bytes, count) == "payload",
        "paste contents differ");
  Check(requests == 1, "paste did not issue one request");
  IStream* clone = nullptr;
  Check(medium.pstm->Clone(&clone) == S_OK, "clone failed");
  Check(clone->Seek(start, STREAM_SEEK_SET, nullptr) == S_OK &&
        clone->Read(bytes, 7, &count) == S_OK && requests == 1, "repeat paste fetched again");
  clone->Release();
  ReleaseStgMedium(&medium);
  object->Release();

  auto pending = std::make_shared<ClipboardFilePromise>(
      std::vector<ClipboardFilePromise::Entry>{{2, "pending.bin", 1}});
  std::promise<void> started;
  pending->SetRequest([&] { started.set_value(); });
  auto* stream = new clipboard_detail::FileStream(pending, 0);
  auto read = std::async(std::launch::async, [stream] { char byte; return stream->Read(&byte, 1, nullptr); });
  if (started.get_future().wait_for(5s) != std::future_status::ready) {
    pending->Cancel();
    throw std::runtime_error("native read did not request paste");
  }
  pending->Cancel();
  Check(read.wait_for(5s) == std::future_status::ready && read.get() == E_ABORT, "cancelled read did not wake");
  stream->Release();

  auto tree = std::make_shared<ClipboardFilePromise>(std::vector<ClipboardFilePromise::Entry>{
      {10, "folder", 0, true}, {11, "folder/empty", 0, true}, {12, "folder/nested.bin", 7}});
  std::atomic<int> tree_requests{0};
  tree->SetRequest([&] {
    ++tree_requests;
    auto files = std::make_shared<ClipboardFilePromise::Files>();
    const auto path = source.u8string();
    files->paths = {"", "", std::string(path.begin(), path.end())};
    tree->Resolve(files);
  });
  auto* tree_object = new clipboard_detail::FileDataObject(tree);
  format = {descriptor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  Check(tree_object->GetData(&format, &medium) == S_OK, "tree descriptor unavailable");
  group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
  Check(group && group->cItems == 3 && (group->fgd[0].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        !(group->fgd[0].dwFlags & FD_FILESIZE) &&
        std::wstring(group->fgd[1].cFileName) == L"folder\\empty" &&
        std::wstring(group->fgd[2].cFileName) == L"folder\\nested.bin", "tree hierarchy or empty directory lost");
  GlobalUnlock(medium.hGlobal); ReleaseStgMedium(&medium);
  Check(tree_requests == 0, "directory metadata triggered transfer");
  format = {contents, nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
  Check(FAILED(tree_object->QueryGetData(&format)), "directory advertised a file stream");
  format.lindex = 2;
  Check(tree_object->GetData(&format, &medium) == S_OK && tree_requests == 0, "nested stream was eager");
  Check(medium.pstm->Read(bytes, 7, &count) == S_OK && count == 7 && tree_requests == 1 &&
        std::string(bytes, count) == "payload", "nested file used wrong manifest index");
  ReleaseStgMedium(&medium); tree_object->Release();
}
}  // namespace

int main() {
  const auto path = std::filesystem::temp_directory_path() /
      ("crossdesk-native-clipboard-" + std::to_string(GetCurrentProcessId()) + ".bin");
  try {
    { std::ofstream file(path, std::ios::binary); file << "payload"; }
    Exercise(path);
    std::filesystem::remove(path);
    std::cout << "Windows clipboard metadata, lazy stream, repeat read and cancellation passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::filesystem::remove(path);
    std::cerr << error.what() << '\n';
    return 1;
  }
}
