#include "runtime/desktop_terminal.h"
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <algorithm>
#include <deque>
#include <map>
#include <mutex>

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::string_view magic = "CDTR1";
constexpr size_t kOutputWindow = 64 * 1024, kOutputLimit = 1024 * 1024;
std::string Packet(const Json& value) {
  const auto bytes = Json::to_cbor(value);
  return std::string(magic) + std::string(bytes.begin(), bytes.end());
}
std::string String(const Json& value, const char* field) {
  return value.contains(field) && value[field].is_string() ? value[field].get<std::string>() : "";
}
bool Number(const Json& value, const char* field, uint64_t max = UINT64_MAX) {
  return value.contains(field) && value[field].is_number_unsigned() && value[field].get<uint64_t>() <= max;
}
std::string Token() {
  unsigned char bytes[32];
  if (RAND_bytes(bytes, sizeof(bytes)) != 1) return {};
  std::string text; constexpr char hex[] = "0123456789abcdef";
  for (auto byte : bytes) { text += hex[byte >> 4]; text += hex[byte & 15]; }
  return text;
}
bool Dimensions(int columns, int rows) { return columns >= 20 && columns <= 240 && rows >= 5 && rows <= 100; }
}
struct DesktopTerminal::State {
  struct Entry { Link link; Status status; Clock::time_point query{}, sent{}; uint64_t last = 0, awaiting = 0; std::string reply; };
  struct Host {
    std::string peer, id, shell;
    std::optional<Link> link;
    std::unique_ptr<TerminalProcess> process;
    std::string output;
    uint64_t base = 0, sent = 0, input_sequence = 0, request = 0;
    Clock::time_point expires{};
    std::optional<int> exit;
    bool exit_sent = false;
  };
  struct Client {
    Tab tab;
    Link link;
    std::string token;
    std::unique_ptr<TerminalScreen> screen;
    uint64_t request = 0, received = 0, input_sequence = 0;
    Clock::time_point pending{};
    int columns = 80, rows = 24;
  };
  struct Incoming { Link link; std::string bytes; Clock::time_point received; };
  std::unique_ptr<TerminalProcesses> processes;
  std::vector<Entry> entries;
  std::vector<Client> clients;
  std::map<std::string, Host> hosts;
  std::mutex mutex;
  std::vector<Link> active;
  std::deque<Incoming> incoming;
  size_t incoming_bytes = 0;
  uint64_t next = 0;
  uint64_t Next() { if (!++next) ++next; return next; }
  Entry* Find(const Link& link) { for (auto& entry : entries) if (entry.link == link) return &entry; return nullptr; }
  Client* Find(uint64_t id) { for (auto& client : clients) if (client.tab.id == id) return &client; return nullptr; }
  bool SendInput(Client& client, std::string_view data, const Send& send) {
    const auto* entry = Find(client.link);
    if (client.tab.state != "open" || !entry || !entry->status.allowed || data.empty() || data.size() > 8192) return false;
    return send(client.link, Packet({{"op", "input"}, {"sid", client.token}, {"seq", ++client.input_sequence},
        {"bytes", Json::binary(std::vector<uint8_t>(data.begin(), data.end()))}}));
  }
  void DispatchClient(const Link& link, const Json& p, const Send& send) {
    const auto op = String(p, "op");
    if (op == "status") {
      auto* entry = Find(link);
      if (!entry || !Number(p, "id") || p["id"] != entry->awaiting || !p.contains("allowed") || !p["allowed"].is_boolean() ||
          !p.contains("unavailable") || !p["unavailable"].is_string()) return;
      entry->status = {true, p["allowed"].get<bool>(), String(p, "unavailable")}; entry->awaiting = 0;
      if (!entry->status.allowed) for (auto& client : clients) if (client.link == link && client.tab.state == "open") {
        client.tab.state = "closed"; client.tab.error = "permission_revoked";
      }
      return;
    }
    if (op == "result" && Number(p, "id")) {
      for (auto& client : clients) if (client.link == link && client.request == p["id"].get<uint64_t>()) {
        client.request = 0;
        client.tab.error = String(p, "error");
        const auto token = String(p, "sid");
        if (!client.tab.error.empty() || token.size() != 64) {
          client.tab.state = "failed"; if (client.tab.error.empty()) client.tab.error = "invalid_reply";
        } else { client.token = token; client.tab.state = "open"; }
        return;
      }
      return;
    }
    const auto token = String(p, "sid");
    for (auto& client : clients) if (client.link == link && !token.empty() && client.token == token) {
      if (op == "output" && Number(p, "offset") && p.contains("bytes") && p["bytes"].is_binary()) {
        const auto& bytes = p["bytes"].get_binary();
        if (bytes.size() > 16384) return;
        if (p["offset"] == client.received) {
          const auto reply = client.screen->Feed({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
          client.received += bytes.size();
          if (!reply.empty()) SendInput(client, reply, send);
        }
        send(link, Packet({{"op", "ack"}, {"sid", token}, {"offset", client.received}}));
      } else if (op == "exit" && Number(p, "code", UINT32_MAX)) {
        client.tab.state = "exited"; client.tab.exit_code = int(p["code"].get<uint32_t>());
      } else if (op == "closed") { client.tab.state = "closed"; client.tab.error = String(p, "error"); }
      else if (op == "error") client.tab.error = String(p, "error");
      return;
    }
  }
  void DispatchHost(Entry& entry, const Json& p, const Send& send, Clock::time_point now) {
    const auto op = String(p, "op");
    if (op == "query") {
      if (!Number(p, "id")) return;
      entry.status.known = true; entry.status.unavailable = processes->UnavailableReason();
      send(entry.link, Packet({{"op", "status"}, {"id", p["id"]}, {"allowed", entry.status.allowed},
          {"unavailable", entry.status.unavailable}})); return;
    }
    if (op == "open" || op == "resume") {
      if (!Number(p, "id") || p["id"] == 0) return;
      const auto request = p["id"].get<uint64_t>();
      if (request <= entry.last) { if (request == entry.last && !entry.reply.empty()) send(entry.link, entry.reply); return; }
      entry.last = request;
      Json result{{"op", "result"}, {"id", request}, {"sid", ""}, {"error", ""}};
      if (!entry.status.allowed) result["error"] = "permission_required";
      else if (const auto reason = processes->UnavailableReason(); !reason.empty()) result["error"] = reason;
      else if (op == "open") {
        const auto shell = String(p, "shell");
        if ((shell != "cmd" && shell != "powershell") || !Number(p, "columns", 240) || !Number(p, "rows", 100) ||
            !Dimensions(p["columns"].get<int>(), p["rows"].get<int>())) result["error"] = "invalid_arguments";
        else if (hosts.size() >= 5) result["error"] = "session_limit";
        else {
          const auto token = Token();
          auto process = token.empty() ? nullptr : processes->Open(shell, p["columns"].get<int>(), p["rows"].get<int>());
          if (!process) result["error"] = "start_failed";
          else {
            Host host; host.id = token; host.peer = entry.link.peer; host.link = entry.link; host.shell = shell;
            host.process = std::move(process); host.request = request; hosts.emplace(token, std::move(host)); result["sid"] = token;
          }
        }
      } else {
        const auto found = hosts.find(String(p, "sid"));
        if (found == hosts.end() || found->second.peer != entry.link.peer) result["error"] = "session_expired";
        else {
          auto& host = found->second;
          if (host.link && host.link != entry.link) result["error"] = "session_busy";
          else if (!Number(p, "offset") || p["offset"].get<uint64_t>() < host.base ||
                   p["offset"].get<uint64_t>() > host.sent) result["error"] = "history_unavailable";
          else {
            const auto offset = p["offset"].get<uint64_t>();
            host.output.erase(0, size_t(offset - host.base)); host.base = host.sent = offset;
            host.link = entry.link; host.exit_sent = false; result["sid"] = host.id;
          }
        }
      }
      entry.reply = Packet(result); send(entry.link, entry.reply); return;
    }
    if (op == "cancel_open" && Number(p, "id")) {
      std::erase_if(hosts, [&](const auto& item) { return item.second.link == entry.link && item.second.request == p["id"].get<uint64_t>(); });
      return;
    }
    const auto found = hosts.find(String(p, "sid"));
    if (found == hosts.end() || found->second.link != entry.link) return;
    auto& host = found->second;
    if (op == "close") { hosts.erase(found); return; }
    if (!entry.status.allowed) return;
    if (op == "ack" && Number(p, "offset")) {
      const auto offset = p["offset"].get<uint64_t>();
      if (offset >= host.base && offset <= host.sent) { host.output.erase(0, size_t(offset - host.base)); host.base = offset; }
    } else if (op == "input" && Number(p, "seq") && p["seq"].get<uint64_t>() > host.input_sequence &&
               p.contains("bytes") && p["bytes"].is_binary() && host.process) {
      const auto& bytes = p["bytes"].get_binary();
      if (bytes.empty() || bytes.size() > 8192) return;
      if (host.process->Write({reinterpret_cast<const char*>(bytes.data()), bytes.size()})) host.input_sequence = p["seq"].get<uint64_t>();
      else send(entry.link, Packet({{"op", "error"}, {"sid", host.id}, {"error", "input_busy_or_closed"}}));
    } else if (op == "resize" && Number(p, "columns", 240) && Number(p, "rows", 100) &&
               Dimensions(p["columns"].get<int>(), p["rows"].get<int>()) && host.process) {
      if (!host.process->Resize(p["columns"].get<int>(), p["rows"].get<int>()))
        send(entry.link, Packet({{"op", "error"}, {"sid", host.id}, {"error", "resize_failed"}}));
    }
  }
};
DesktopTerminal::DesktopTerminal(std::unique_ptr<TerminalProcesses> processes) : state_(std::make_unique<State>()) {
  state_->processes = std::move(processes);
}
DesktopTerminal::~DesktopTerminal() { Shutdown(); }
void DesktopTerminal::Shutdown() {
  { std::lock_guard lock(state_->mutex); state_->active.clear(); state_->incoming.clear(); state_->incoming_bytes = 0; }
  state_->clients.clear(); state_->hosts.clear(); state_->entries.clear(); state_->processes.reset();
}
bool DesktopTerminal::IsFrame(const char* data, size_t size) {
  return data && size > magic.size() && size <= 20000 && std::string_view(data, magic.size()) == magic;
}
void DesktopTerminal::Receive(const Link& link, const char* data, size_t size, Clock::time_point now) {
  if (!IsFrame(data, size)) return;
  std::lock_guard lock(state_->mutex);
  if (std::find(state_->active.begin(), state_->active.end(), link) == state_->active.end() || state_->incoming_bytes + size > 2 * 1024 * 1024) return;
  state_->incoming.push_back({link, std::string(data, size), now}); state_->incoming_bytes += size;
}
bool DesktopTerminal::Grant(const Link& link, bool allowed) {
  auto* entry = state_->Find(link);
  if (!entry || !link.host || (allowed && !state_->processes->UnavailableReason().empty())) return false;
  entry->status.allowed = allowed;
  if (!allowed) std::erase_if(state_->hosts, [&](const auto& item) { return item.second.peer == link.peer; });
  return true;
}
DesktopTerminal::Status DesktopTerminal::Snapshot(const Link& link) const { const auto* entry = state_->Find(link); return entry ? entry->status : Status{}; }
uint64_t DesktopTerminal::Open(const Link& link, std::string_view shell, int columns, int rows, const Send& send, Clock::time_point now) {
  auto& state = *state_; const auto* entry = state.Find(link);
  if (!entry || link.host || !entry->status.allowed || !entry->status.unavailable.empty() || !Dimensions(columns, rows) ||
      (shell != "cmd" && shell != "powershell") || state.clients.size() >= 5) return 0;
  State::Client client; client.link = link; client.tab = {state.Next(), link.peer, std::string(shell), "opening", ""};
  client.request = state.Next(); client.pending = now; client.columns = columns; client.rows = rows;
  client.screen = std::make_unique<TerminalScreen>(columns, rows);
  if (!send(link, Packet({{"op", "open"}, {"id", client.request}, {"shell", shell}, {"columns", columns}, {"rows", rows}}))) return 0;
  const auto id = client.tab.id; state.clients.push_back(std::move(client)); return id;
}
bool DesktopTerminal::Resume(uint64_t id, const Send& send, Clock::time_point now) {
  auto& state = *state_; auto* client = state.Find(id);
  if (!client || client->token.empty() || client->request) return false;
  for (const auto& entry : state.entries) if (!entry.link.host && entry.link.peer == client->tab.peer && entry.status.allowed) {
    client->link = entry.link; client->request = state.Next(); client->pending = now; client->tab.state = "opening";
    client->tab.error.clear();
    if (send(entry.link, Packet({{"op", "resume"}, {"id", client->request}, {"sid", client->token}, {"offset", client->received}}))) return true;
    client->request = 0; client->tab.state = "detached"; return false;
  }
  return false;
}
bool DesktopTerminal::Input(uint64_t id, std::string_view bytes, const Send& send) { auto* client = state_->Find(id); return client && state_->SendInput(*client, bytes, send); }
bool DesktopTerminal::Resize(uint64_t id, int columns, int rows, const Send& send) {
  auto* client = state_->Find(id);
  if (!client || !Dimensions(columns, rows) || client->tab.state != "open") return false;
  if (!send(client->link, Packet({{"op", "resize"}, {"sid", client->token}, {"columns", columns}, {"rows", rows}}))) return false;
  client->screen->Resize(columns, rows); client->columns = columns; client->rows = rows; return true;
}
void DesktopTerminal::Close(uint64_t id, const Send& send) {
  if (auto* client = state_->Find(id)) {
    if (!client->token.empty()) send(client->link, Packet({{"op", "close"}, {"sid", client->token}}));
    else if (client->request) send(client->link, Packet({{"op", "cancel_open"}, {"id", client->request}}));
  }
  std::erase_if(state_->clients, [&](const auto& client) { return client.tab.id == id; });
}
std::vector<DesktopTerminal::Tab> DesktopTerminal::Tabs() const {
  std::vector<Tab> tabs; for (const auto& client : state_->clients) tabs.push_back(client.tab); return tabs;
}
TerminalScreen* DesktopTerminal::Screen(uint64_t id) { const auto* client = state_->Find(id); return client ? client->screen.get() : nullptr; }
void DesktopTerminal::Tick(const std::vector<Link>& active, const Send& send, Clock::time_point now) {
  auto& s = *state_; if (!s.processes) return;
  std::deque<State::Incoming> incoming;
  { std::lock_guard lock(s.mutex); s.active = active; incoming.swap(s.incoming); s.incoming_bytes = 0; }
  const auto contains = [&](const Link& link) { return std::find(active.begin(), active.end(), link) != active.end(); };
  for (auto& [id, host] : s.hosts) if (host.link && !contains(*host.link)) { host.link.reset(); host.expires = now + std::chrono::seconds(60); }
  std::erase_if(s.hosts, [&](const auto& item) { return !item.second.link && now >= item.second.expires; });
  for (auto& client : s.clients) if (!contains(client.link) && client.tab.state != "exited" && client.tab.state != "closed") {
    client.tab.state = "detached"; client.request = 0;
  }
  std::erase_if(s.entries, [&](const auto& entry) { return !contains(entry.link); });
  for (const auto& link : active) if (!s.Find(link)) {
    State::Entry entry{link}; if (link.host) entry.status = {true, false, s.processes->UnavailableReason()};
    s.entries.push_back(std::move(entry));
  }
  for (const auto& item : incoming) {
    auto* entry = s.Find(item.link);
    if (!entry || (item.link.host && now - item.received >= std::chrono::seconds(5))) continue;
    const auto p = Json::from_cbor(item.bytes.begin() + magic.size(), item.bytes.end(), true, false);
    if (!p.is_object()) continue;
    try {
      if (item.link.host) s.DispatchHost(*entry, p, send, now);
      else s.DispatchClient(item.link, p, send);
    } catch (const std::exception&) {
      if (Number(p, "id")) send(item.link, Packet({{"op", "result"}, {"id", p["id"]}, {"sid", ""}, {"error", "operation_failed"}}));
    }
  }
  for (auto& [id, host] : s.hosts) {
    if (host.process && host.output.size() < kOutputLimit) {
      host.output += host.process->Read(std::min(size_t(16384), kOutputLimit - host.output.size()));
      if (const auto code = host.process->Exited()) { host.exit = code; host.process.reset(); }
    }
    if (!host.link) continue;
    const auto available = host.base + host.output.size() - host.sent;
    const auto window = kOutputWindow - size_t(host.sent - host.base);
    const auto count = std::min({uint64_t(16384), available, uint64_t(window)});
    if (count) {
      const auto begin = host.output.begin() + size_t(host.sent - host.base);
      if (send(*host.link, Packet({{"op", "output"}, {"sid", host.id}, {"offset", host.sent},
          {"bytes", Json::binary(std::vector<uint8_t>(begin, begin + count))}}))) host.sent += count;
    }
    if (host.exit && host.output.empty() && !host.exit_sent)
      host.exit_sent = send(*host.link, Packet({{"op", "exit"}, {"sid", host.id}, {"code", uint32_t(*host.exit)}}));
  }
  for (auto& client : s.clients) if (client.request && now - client.pending >= std::chrono::seconds(10)) {
    const auto request = client.request; client.request = 0;
    if (client.token.empty()) send(client.link, Packet({{"op", "cancel_open"}, {"id", request}}));
    client.tab.state = "failed"; client.tab.error = "request_timeout";
  }
  for (auto& entry : s.entries) if (!entry.link.host) {
    if (entry.awaiting && now - entry.sent >= std::chrono::seconds(5)) {
      entry.awaiting = 0; entry.status = {false, false, "peer_unavailable"}; entry.query = now + std::chrono::seconds(10);
    }
    if (!entry.awaiting && now >= entry.query) {
      entry.awaiting = s.Next(); entry.sent = now; entry.query = now + std::chrono::seconds(2);
      send(entry.link, Packet({{"op", "query"}, {"id", entry.awaiting}}));
    }
  }
}
}  // namespace crossdesk
