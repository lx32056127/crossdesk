#include "clipboard_file_transfer.h"

#include <nlohmann/json.hpp>
#include <random>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <stdio.h>
#endif

#include "filesystem_utf8.h"
#include "clipboard_file_manifest.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
// Version 2 offers are deliberately distinct from the eager-transfer protocol.
constexpr uint8_t kOffer = 8, kReady = 2, kChunk = 3, kAck = 4, kCancel = 5, kReject = 6;
constexpr uint8_t kApplied = 7, kFailed = 9;
constexpr uint8_t kTreeOffer = 10;
constexpr uint8_t kManifestBegin = 11, kManifestPage = 12, kManifestAck = 13;
constexpr size_t kHeader = 5, kMaxFiles = 128, kMaxOffer = 60000;
constexpr auto kTimeout = std::chrono::seconds(60);
constexpr auto kManifestTimeout = std::chrono::seconds(10);

uint32_t Read32(const char* bytes) {
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) value |= uint32_t(uint8_t(bytes[i])) << (8 * i);
  return value;
}
std::string Write32(uint32_t value) {
  std::string bytes(4, '\0');
  for (int i = 0; i < 4; ++i) bytes[i] = static_cast<char>(value >> (8 * i));
  return bytes;
}

std::string Utf8(const std::filesystem::path& path) {
  const auto value = path.generic_u8string();
  return {value.begin(), value.end()};
}

bool PlaceFile(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
  return MoveFileW(from.c_str(), to.c_str()) != 0;
#elif defined(__linux__) && defined(SYS_renameat2)
  return syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1 /* RENAME_NOREPLACE */) == 0;
#elif defined(__APPLE__)
  return renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0;
#else
  std::error_code ec;
  std::filesystem::create_hard_link(from, to, ec);
  if (ec) return false;
  std::filesystem::remove(from, ec);
  return true;
#endif
}

std::filesystem::path MakeCache() {
  std::error_code ec;
  const auto temp = std::filesystem::temp_directory_path(ec);
  if (ec) return {};
  std::random_device random;
  for (int attempt = 0; attempt < 20; ++attempt) {
    auto path = temp / ("crossdesk-clipboard-" + std::to_string(random()) +
                       "-" + std::to_string(random()));
    if (!std::filesystem::create_directory(path, ec)) continue;
    std::filesystem::permissions(path, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, ec);
    if (!ec) return path;
    std::filesystem::remove(path, ec);
  }
  return {};
}
}  // namespace

ClipboardFileTransfer::ClipboardFileTransfer(Send send, Begin begin, Offer offer,
                                             Progress progress, OnReceiveProgress receive_progress)
    : send_(std::move(send)), begin_(std::move(begin)), offer_(std::move(offer)),
      progress_(std::move(progress)), receive_progress_(std::move(receive_progress)) {
  worker_ = std::thread([this] { Run(); });
}

ClipboardFileTransfer::~ClipboardFileTransfer() { Stop(); }

void ClipboardFileTransfer::Stop() {
  std::lock_guard stop_lock(stop_mutex_);
  { std::lock_guard lock(mutex_); stopping_ = true; }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void ClipboardFileTransfer::Copy(std::vector<std::string> paths, bool tree, bool paged) {
  std::lock_guard lock(mutex_);
  if (stopping_) return;
  copy_ = CopyJob{std::move(paths), tree, tree && paged};
  wake_.notify_all();
}

void ClipboardFileTransfer::Receive(const char* data, size_t size) {
  if (!data || size < kHeader || size > kFileChunkSize + 1024) return;
  std::lock_guard lock(mutex_);
  if (stopping_ || queued_bytes_ + size > 4 * 1024 * 1024 || packets_.size() >= 256) return;
  packets_.emplace_back(data, size);
  queued_bytes_ += size;
  wake_.notify_all();
}

void ClipboardFileTransfer::Paste(uint32_t token) {
  std::lock_guard lock(mutex_);
  if (stopping_ || !Current(token)) return;
  paste_ = token;
  wake_.notify_all();
}

void ClipboardFileTransfer::CancelReceive(uint32_t token) {
  // Invalidate immediately so a cancelled offer cannot start a queued paste.
  auto expected = token;
  current_receive_token_.compare_exchange_strong(expected, 0);
  std::lock_guard lock(mutex_);
  if (stopping_ || cancellations_.size() >= 128) return;
  cancellations_.push_back(token);
  wake_.notify_all();
}

void ClipboardFileTransfer::CancelSend(uint32_t id) {
  std::lock_guard lock(mutex_);
  if (stopping_ || !id || send_cancellations_.size() >= 128) return;
  send_cancellations_.push_back(id);
  wake_.notify_all();
}

bool ClipboardFileTransfer::SendPacket(uint8_t type, uint32_t token, const char* data, size_t size) {
  std::string packet(kHeader, '\0');
  packet[0] = static_cast<char>(type);
  for (int i = 0; i < 4; ++i) packet[i + 1] = static_cast<char>(token >> (i * 8));
  if (size) packet.append(data, size);
  return send_(packet);
}

void ClipboardFileTransfer::ResetOutgoing(file_transfer::Status status) {
  sending_manifest_.reset();
  if (outgoing_ && next_) items_[next_ - 1].acknowledged = outgoing_->Snapshot().acknowledged;
  outgoing_.reset();
  for (const auto& item : items_)
    if (progress_ && item.status != file_transfer::Status::Completed &&
        item.status != file_transfer::Status::Idle)
      progress_(item.id, item.name, item.size, item.acknowledged, status);
  items_.clear(); next_ = 0; ready_ = false; applied_ = false; send_token_ = 0;
}

void ClipboardFileTransfer::ResetIncoming() {
  receiving_manifest_.reset();
  incoming_.reset(); files_.reset(); expected_.clear(); received_.clear();
  received_bytes_.clear();
  receive_token_ = 0;
}

void ClipboardFileTransfer::FinishReceive(file_transfer::ReceiveStatus status) {
  if (status != file_transfer::ReceiveStatus::Completed && offered_) offered_->Cancel();
  if (!receiving_) return;
  receiving_->status = status;
  if (status != file_transfer::ReceiveStatus::Completed) {
    auto expected = receiving_->token;
    current_receive_token_.compare_exchange_strong(expected, 0);
  }
  if (receive_progress_) receive_progress_(*receiving_);
  receiving_.reset();
}

void ClipboardFileTransfer::StartCopy(const std::vector<std::string>& paths, bool tree, bool paged) {
  if (offered_send_token_) SendPacket(kCancel, offered_send_token_);
  offered_send_token_ = 0;
  ResetOutgoing();
  const size_t max_entries = tree ? (paged ? clipboard_manifest::kMaxPagedEntries : clipboard_manifest::kMaxEntries) : kMaxFiles;
  const size_t max_bytes = paged ? clipboard_manifest::kMaxPagedBytes : kMaxOffer;
  if (paths.empty() || paths.size() > (paged ? max_entries : kMaxFiles)) return;
  Json list = Json::array();
  std::vector<Item> items;
  std::vector<ClipboardFilePromise::Entry> entries;
  size_t metadata_bytes = 2;
  const auto add = [&](const std::filesystem::path& path, const std::string& name) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec || std::filesystem::is_symlink(status)) return false;
    const bool directory = std::filesystem::is_directory(status);
    if ((!directory && !std::filesystem::is_regular_file(status)) || (directory && !tree)) return false;
    const auto size = directory ? uint64_t{0} : std::filesystem::file_size(path, ec);
    if (ec || size > INT64_MAX || !clipboard_manifest::ValidName(name, tree) ||
        entries.size() >= max_entries) return false;
    const auto id = file_transfer::Session::NextFileId();
    Json entry{{"id", id}, {"name", name}, {"size", size}};
    if (tree) entry["directory"] = directory;
    metadata_bytes += entry.dump().size() + 1;
    if (metadata_bytes > max_bytes) return false;
    list.push_back(std::move(entry));
    entries.push_back({id, name, size, directory});
    if (!directory) items.push_back({id, Utf8(path), Utf8(path.filename()), size});
    return true;
  };
  for (const auto& value : paths) {
    const auto path = PathFromUtf8(value);
    std::error_code ec;
    if (!path.is_absolute() || !add(path, Utf8(path.filename()))) return;
    if (!entries.back().directory) continue;
    for (std::filesystem::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
      { std::lock_guard lock(mutex_); if (stopping_ || copy_) return; }
      // lexically_relative must not resolve symlinks on the sender's machine.
      if (!add(it->path(), Utf8(it->path().lexically_relative(path.parent_path())))) return;
    }
    if (ec) return;
  }
  if (!clipboard_manifest::Validate(entries, tree, paged)) return;
  auto offer = list.dump();
  if (offer.size() > max_bytes) return;
  send_token_ = file_transfer::Session::NextFileId();
  offered_send_token_ = send_token_;
  items_ = std::move(items);
  for (const auto& item : items_)
    if (progress_) progress_(item.id, item.name, item.size, 0, file_transfer::Status::Idle);
  send_activity_ = Clock::now();
  if (paged) {
    const auto size = Write32(static_cast<uint32_t>(offer.size()));
    sending_manifest_ = SendingManifest{std::move(offer)};
    if (!SendPacket(kManifestBegin, send_token_, size.data(), size.size())) ResetOutgoing(file_transfer::Status::Failed);
  } else if (!SendPacket(tree ? kTreeOffer : kOffer, send_token_, offer.data(), offer.size()))
    ResetOutgoing(file_transfer::Status::Failed);
}

void ClipboardFileTransfer::PumpManifest() {
  if (!sending_manifest_ || !sending_manifest_->accepted) return;
  auto& manifest = *sending_manifest_;
  while (manifest.sent < manifest.bytes.size() && manifest.sent - manifest.acknowledged < clipboard_manifest::kPageWindow) {
    const auto length = std::min(clipboard_manifest::kPageBytes, manifest.bytes.size() - manifest.sent);
    auto payload = Write32(static_cast<uint32_t>(manifest.sent));
    payload.append(manifest.bytes, manifest.sent, length);
    if (!SendPacket(kManifestPage, send_token_, payload.data(), payload.size())) {
      SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed); return;
    }
    manifest.sent += length;
  }
}

void ClipboardFileTransfer::StartNext() {
  if (next_ == items_.size()) {
    outgoing_.reset(); send_activity_ = Clock::now();
    if (applied_) FinishApplied();
    return;
  }
  auto& item = items_[next_++];
  item.status = file_transfer::Status::Sending;
  if (progress_) progress_(item.id, item.name, item.size, 0, item.status);
  outgoing_ = std::make_unique<file_transfer::Session>(
      [this](const char*, const char* data, size_t size) {
        return SendPacket(kChunk, send_token_, data, size) ? 0 : -1;
      }, file_transfer::Session::Progress{});
  if (!outgoing_->Start(PathFromUtf8(item.path), item.name, Clock::now(), item.id) ||
      outgoing_->Snapshot().total != item.size) {
    SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
  }
}

void ClipboardFileTransfer::ReportOutgoing() {
  if (!outgoing_ || !next_) return;
  auto& item = items_[next_ - 1];
  const auto state = outgoing_->Snapshot();
  item.acknowledged = state.acknowledged;
  // Native paste consumers wait for the complete batch.
  item.status = state.status == file_transfer::Status::Completed
      ? file_transfer::Status::Sending : state.status;
  if (progress_) progress_(item.id, item.name, state.total, state.acknowledged, item.status);
}

void ClipboardFileTransfer::FinishApplied() {
  for (auto& item : items_) {
    item.status = file_transfer::Status::Completed;
    if (progress_) progress_(item.id, item.name, item.size, item.size, item.status);
  }
  ResetOutgoing();
}

void ClipboardFileTransfer::StartReceive(uint32_t token) {
  if (!Current(token) || token != receive_token_ || incoming_ || !offered_ || !offered_->valid()) return;
  uint64_t total = 0;
  for (const auto& entry : offered_->entries()) total += entry.size;
  receiving_ = ReceiveProgress{token, expected_.size(), 0, total};
  if (receive_progress_) receive_progress_(*receiving_);
  files_ = std::make_shared<Files>();
  files_->directory = MakeCache();
  if (files_->directory.empty()) {
    FinishReceive(file_transfer::ReceiveStatus::Failed);
    SendPacket(kReject, token); ResetIncoming(); return;
  }
  incoming_ = std::make_unique<file_transfer::Session>(
      [this](const char*, const char* bytes, size_t length) {
        return SendPacket(kAck, receive_token_, bytes, length) ? 0 : -1;
      }, [this](const auto& name, double fraction, bool sending, const std::string& path) {
        if (!sending && fraction == 1 && !path.empty()) received_[completed_id_] = path;
      }, file_transfer::Options{false, true, 1},
      [this](const file_transfer::ReceiveState& state) {
        completed_id_ = state.id;
        if (!receiving_) return;
        received_bytes_[state.id] = state.received;
        receiving_->received = 0;
        for (const auto& [_, bytes] : received_bytes_) receiving_->received += bytes;
        receiving_->name = state.name;
        receiving_->completed_files = received_.size() +
            (state.status == file_transfer::ReceiveStatus::Completed ? 1 : 0);
        if (state.status == file_transfer::ReceiveStatus::Failed ||
            state.status == file_transfer::ReceiveStatus::Cancelled) FinishReceive(state.status);
        else if (receive_progress_) receive_progress_(*receiving_);
      });
  incoming_->SetDirectory(files_->directory);
  receive_activity_ = Clock::now();
  if (!SendPacket(kReady, token)) {
    FinishReceive(file_transfer::ReceiveStatus::Failed); ResetIncoming();
  } else if (expected_.empty()) {
    ResolveIncoming();
  }
}

void ClipboardFileTransfer::ResolveIncoming() {
  const auto fail = [&] {
    SendPacket(kReject, receive_token_);
    FinishReceive(file_transfer::ReceiveStatus::Failed); ResetIncoming();
  };
  if (!Current(receive_token_) || !offered_ || !offered_->valid()) { fail(); return; }
  // Received bytes live under random staging directories. Only a fully validated
  // manifest may assemble a tree beneath this private cache; no peer path is
  // ever handed to the file transfer engine or used as an absolute destination.
  const auto root = files_->directory / "contents";
  std::error_code ec;
  if (!std::filesystem::create_directory(root, ec) || ec) { fail(); return; }
  for (const auto& entry : offered_->entries()) {
    const auto path = root / PathFromUtf8(entry.name);
    if (entry.directory) {
      if (!std::filesystem::create_directory(path, ec) || ec) { fail(); return; }
    } else {
      const auto found = received_.find(entry.id);
      if (found == received_.end()) { fail(); return; }
      // Filesystem case folding can recognize more aliases than our portable
      // ASCII check. Never replace an already materialized entry on any OS.
      if (!PlaceFile(PathFromUtf8(found->second), path)) { fail(); return; }
    }
    files_->paths.push_back(Utf8(path));
  }
  if (!Current(receive_token_) || !offered_->valid()) { fail(); return; }
  offered_->Resolve(files_);
  SendPacket(kApplied, receive_token_);
  FinishReceive(file_transfer::ReceiveStatus::Completed);
  ResetIncoming();
}

bool ClipboardFileTransfer::BeginOffer(uint32_t token) {
  if (latest_receive_token_ && static_cast<int32_t>(token - latest_receive_token_) <= 0) return false;
  latest_receive_token_ = token;
  FinishReceive(file_transfer::ReceiveStatus::Cancelled);
  current_receive_token_ = token;
  ResetIncoming();
  return true;
}

void ClipboardFileTransfer::ApplyOffer(uint32_t token, const char* data, size_t size,
                                       bool tree, bool paged, uint64_t revision) {
  const auto reject = [&] { current_receive_token_ = 0; SendPacket(kReject, token); };
  const auto list = size <= (paged ? clipboard_manifest::kMaxPagedBytes : kMaxOffer) ? Json::parse(data, data + size, nullptr, false) : Json{};
  if (!list.is_array() || list.empty() || list.size() > (tree ? (paged ? clipboard_manifest::kMaxPagedEntries : clipboard_manifest::kMaxEntries) : kMaxFiles)) {
    reject(); return;
  }
  std::map<uint32_t, uint64_t> expected;
  std::vector<ClipboardFilePromise::Entry> entries;
  uint64_t total = 0;
  for (const auto& entry : list) {
    if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_number_unsigned() ||
        !entry.contains("size") || !entry["size"].is_number_unsigned() ||
        !entry.contains("name") || !entry["name"].is_string()) { reject(); return; }
    const auto id = entry["id"].get<uint64_t>(), bytes = entry["size"].get<uint64_t>();
    if (tree && (!entry.contains("directory") || !entry["directory"].is_boolean())) { reject(); return; }
    const bool directory = tree && entry["directory"].get<bool>();
    if (!id || id > UINT32_MAX || bytes > INT64_MAX || bytes > UINT64_MAX - total) {
      reject(); return;
    }
    const auto name = entry["name"].get<std::string>();
    entries.push_back({static_cast<uint32_t>(id), name, bytes, directory});
    if (!directory) expected.emplace(static_cast<uint32_t>(id), bytes);
    total += bytes;
  }
  if (!clipboard_manifest::Validate(entries, tree, paged)) { reject(); return; }
  receive_token_ = token;
  expected_ = std::move(expected);
  offered_token_ = token;
  offered_ = std::make_shared<ClipboardFilePromise>(std::move(entries));
  offer_(offered_, revision, token);
}

void ClipboardFileTransfer::Handle(const std::string& packet) {
  const auto type = static_cast<uint8_t>(packet[0]);
  uint32_t token = 0;
  for (int i = 0; i < 4; ++i) token |= uint32_t(uint8_t(packet[i + 1])) << (i * 8);
  if (!token) return;
  const auto* data = packet.data() + kHeader;
  const auto size = packet.size() - kHeader;
  if (type == kOffer || type == kTreeOffer) {
    const bool tree = type == kTreeOffer;
    if (!BeginOffer(token)) return;
    const auto revision = begin_();
    if (!revision) { current_receive_token_ = 0; SendPacket(kReject, token); return; }
    ApplyOffer(token, data, size, tree, false, *revision);
  } else if (type == kManifestBegin) {
    if (!BeginOffer(token)) return;
    const auto revision = begin_();
    const auto total = size == 4 ? Read32(data) : 0;
    if (!revision || total < 2 || total > clipboard_manifest::kMaxPagedBytes) {
      current_receive_token_ = 0; SendPacket(kReject, token); return;
    }
    receiving_manifest_ = ReceivingManifest{token, total, *revision, {}, Clock::now()};
    const auto ack = Write32(0);
    if (!SendPacket(kManifestAck, token, ack.data(), ack.size())) {
      current_receive_token_ = 0; ResetIncoming();
    }
  } else if (type == kManifestPage && receiving_manifest_ && token == receiving_manifest_->token) {
    auto& manifest = *receiving_manifest_;
    const auto offset = size >= 4 ? Read32(data) : UINT32_MAX;
    const auto remaining = manifest.total - manifest.bytes.size();
    if (!Current(token) || size <= 4 || size - 4 != std::min(clipboard_manifest::kPageBytes, remaining) ||
        offset != manifest.bytes.size()) {
      current_receive_token_ = 0; SendPacket(kReject, token); ResetIncoming(); return;
    }
    manifest.bytes.append(data + 4, size - 4);
    manifest.activity = Clock::now();
    const auto ack = Write32(static_cast<uint32_t>(manifest.bytes.size()));
    if (!SendPacket(kManifestAck, token, ack.data(), ack.size())) {
      current_receive_token_ = 0; ResetIncoming(); return;
    }
    if (manifest.bytes.size() == manifest.total) {
      auto complete = std::move(manifest);
      receiving_manifest_.reset();
      ApplyOffer(token, complete.bytes.data(), complete.bytes.size(), true, true, complete.revision);
    }
  } else if (type == kManifestAck && sending_manifest_ && token == send_token_) {
    auto& manifest = *sending_manifest_;
    const auto acknowledged = size == 4 ? Read32(data) : UINT32_MAX;
    if (acknowledged > manifest.sent || (acknowledged % clipboard_manifest::kPageBytes && acknowledged != manifest.bytes.size())) {
      SendPacket(kFailed, token); ResetOutgoing(file_transfer::Status::Failed); return;
    }
    if (!manifest.accepted || acknowledged > manifest.acknowledged) {
      manifest.accepted = true;
      manifest.acknowledged = acknowledged;
      send_activity_ = Clock::now();
    }
    if (acknowledged == manifest.bytes.size()) sending_manifest_.reset();
  } else if (type == kReady && !size && token == send_token_ && !ready_ && !sending_manifest_) {
    ready_ = true; send_activity_ = Clock::now(); StartNext();
  } else if (type == kChunk && incoming_ && token == receive_token_) {
    FileChunkView chunk;
    if (!DecodeFileChunk(data, size, &chunk)) return;
    const auto found = expected_.find(chunk.header.file_id);
    if (found == expected_.end() || found->second != chunk.header.total_size ||
        received_.count(chunk.header.file_id)) return;
    const auto& entries = offered_->entries();
    const auto entry = std::find_if(entries.begin(), entries.end(),
        [&](const auto& value) { return value.id == chunk.header.file_id; });
    if (chunk.header.flags & 0x01) {
      if (entry == entries.end() || chunk.file_name != Utf8(PathFromUtf8(entry->name).filename())) {
        FinishReceive(file_transfer::ReceiveStatus::Failed);
        SendPacket(kReject, token); ResetIncoming(); return;
      }
    }
    receive_activity_ = Clock::now();
    if (!incoming_->Receive(data, size)) {
      FinishReceive(file_transfer::ReceiveStatus::Failed);
      SendPacket(kReject, token); ResetIncoming(); return;
    }
    if (received_.size() == expected_.size()) {
      ResolveIncoming();
    }
  } else if (type == kAck && outgoing_ && token == send_token_) {
    outgoing_->Ack(data, size); send_activity_ = Clock::now();
  } else if ((type == kCancel || type == kFailed) && !size) {
    if (!latest_receive_token_ || static_cast<int32_t>(token - latest_receive_token_) > 0)
      latest_receive_token_ = token;
    if (token == receive_token_ || (receiving_manifest_ && token == receiving_manifest_->token)) ResetIncoming();
    if (receiving_ && receiving_->token == token)
      FinishReceive(type == kFailed ? file_transfer::ReceiveStatus::Failed
                                    : file_transfer::ReceiveStatus::Cancelled);
    if (current_receive_token_ == token) {
      current_receive_token_ = 0;
      if (offered_) offered_->Cancel();
    }
  } else if (type == kReject && !size && token == send_token_) {
    ResetOutgoing(file_transfer::Status::Failed);
  } else if (type == kApplied && !size && token == send_token_) {
    applied_ = true;
    if (!outgoing_ && ready_ && next_ == items_.size()) FinishApplied();
  }
}

void ClipboardFileTransfer::Run() {
  try {
    for (;;) {
      std::deque<std::string> packets;
      std::optional<CopyJob> copy;
      uint32_t paste = 0;
      std::deque<uint32_t> cancellations;
      std::deque<uint32_t> send_cancellations;
      {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(5),
            [this] { return stopping_ || copy_.has_value() || !packets_.empty() ||
                !cancellations_.empty() || !send_cancellations_.empty() || paste_; });
        if (stopping_) break;
        packets.swap(packets_); queued_bytes_ = 0; copy.swap(copy_);
        cancellations.swap(cancellations_);
        send_cancellations.swap(send_cancellations_);
        paste = std::exchange(paste_, 0);
      }
      if (copy) StartCopy(copy->paths, copy->tree, copy->paged);
      for (auto id : send_cancellations) {
        if (std::any_of(items_.begin(), items_.end(), [id](const auto& item) { return item.id == id; })) {
          SendPacket(kCancel, send_token_);
          ResetOutgoing();
        }
      }
      for (auto token : cancellations) {
        SendPacket(kReject, token);
        if (token == offered_token_ || (receiving_manifest_ && token == receiving_manifest_->token)) {
          FinishReceive(file_transfer::ReceiveStatus::Cancelled);
          ResetIncoming();
        }
      }
      for (const auto& packet : packets) Handle(packet);
      PumpManifest();
      if (paste) StartReceive(paste);
      if (incoming_) incoming_->Pump();
      if (outgoing_) {
        // Fill the engine's bounded ACK window without limiting throughput to
        // one 64 KiB chunk per UI tick.
        for (int i = 0; i < 16 && outgoing_->Pump(); ++i) {}
        const auto state = outgoing_->Snapshot();
        ReportOutgoing();
        if (state.status == file_transfer::Status::Completed) StartNext();
        else if (state.status != file_transfer::Status::Sending) {
          SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
        }
      }
      const auto now = Clock::now();
      if (sending_manifest_ && now - send_activity_ > kManifestTimeout) {
        SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
      }
      if (receiving_manifest_ && now - receiving_manifest_->activity > kManifestTimeout) {
        SendPacket(kReject, receiving_manifest_->token);
        current_receive_token_ = 0; ResetIncoming();
      }
      if (send_token_ && ready_ && now - send_activity_ > kTimeout) {
        SendPacket(kFailed, send_token_); ResetOutgoing(file_transfer::Status::Failed);
      }
      if (receiving_ && now - receive_activity_ > kTimeout) {
        SendPacket(kReject, receiving_->token);
        FinishReceive(file_transfer::ReceiveStatus::Failed); ResetIncoming();
      }
    }
  } catch (const std::exception&) {
    // Filesystem/JSON failures must never terminate the desktop process.
  }
  FinishReceive(file_transfer::ReceiveStatus::Cancelled);
  ResetOutgoing(); ResetIncoming();
  current_receive_token_ = 0;
  { std::lock_guard lock(mutex_); stopping_ = true; }
}

}  // namespace crossdesk
