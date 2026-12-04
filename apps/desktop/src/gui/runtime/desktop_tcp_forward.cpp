#include "runtime/desktop_tcp_forward.h"

#include <asio.hpp>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <optional>
#include <cctype>

namespace crossdesk {
namespace {
using Tcp = asio::ip::tcp;
using Clock = std::chrono::steady_clock;
constexpr std::string_view magic = "CDPF1";
constexpr size_t header = 16, chunk = 16384;
enum Kind : char { Open = 1, Ready, Data, Ack, Fin, Close };
std::string Packet(Kind kind, uint64_t id, uint16_t port = 0) {
  std::string p(header, 0);
  p.replace(0, magic.size(), magic);
  p[5] = kind;
  for (int i = 0; i < 8; ++i) p[6 + i] = static_cast<char>(id >> (8 * i));
  p[14] = static_cast<char>(port >> 8);
  p[15] = static_cast<char>(port);
  return p;
}
bool Again(const asio::error_code& ec) {
  return ec == asio::error::would_block || ec == asio::error::try_again;
}
std::optional<std::string> TargetHost(std::string host) {
  if (host.empty() || host.size() > 253) return {};
  if (host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
  if (host.empty()) return {};
  asio::error_code error;
  const auto address = asio::ip::make_address(host, error);
  if (!error) return address.to_string();
  size_t start = 0;
  while (start < host.size()) {
    const auto end = host.find('.', start);
    const auto count = (end == std::string::npos ? host.size() : end) - start;
    if (!count || count > 63 || host[start] == '-' || host[start + count - 1] == '-') return {};
    for (size_t i = start; i < start + count; ++i) {
      const auto c = static_cast<unsigned char>(host[i]);
      if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '-') return {};
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
  std::transform(host.begin(), host.end(), host.begin(), [](unsigned char c) { return std::tolower(c); });
  return host;
}
}
struct DesktopTcpForward::State {
  struct Binding { Rule rule; std::unique_ptr<Tcp::acceptor> listener; };
  struct Stream {
    int rule;
    std::shared_ptr<Tcp::socket> socket;
    bool ready = false, awaiting_ack = false, sent_fin = false, received_fin = false;
    std::string writing;
    size_t offset = 0;
    Clock::time_point progress = Clock::now();
    std::shared_ptr<Tcp::resolver> resolver;
    bool connect_failed = false;
  };
  struct Incoming { Link link; std::string packet; };
  asio::io_context io;
  int next = 0;
  std::map<int, Binding> rules;
  std::map<uint64_t, Stream> streams;
  std::mutex mutex;
  std::vector<Link> enabled;
  std::deque<Incoming> queue;
  std::vector<Link> overflow;

  void UpdateLinks() {
    std::lock_guard lock(mutex);
    enabled.clear();
    for (const auto& [_, b] : rules) enabled.push_back(b.rule.link);
  }
  void Drop(uint64_t id, const Send& send, bool notify) {
    const auto stream = streams.find(id);
    if (stream == streams.end()) return;
    auto& rule = rules.at(stream->second.rule).rule;
    asio::error_code ignored;
    if (stream->second.resolver) stream->second.resolver->cancel();
    stream->second.socket->close(ignored);
    streams.erase(stream);
    --rule.streams;
    if (notify) send(rule.link, Packet(Close, id));
  }
  void Dispatch(const Incoming& in, const Send& send) {
    const auto& p = in.packet;
    const auto kind = static_cast<Kind>(p[5]);
    uint64_t id = 0;
    for (int i = 7; i >= 0; --i) id = (id << 8) | static_cast<uint8_t>(p[6+i]);
    const auto port = static_cast<uint16_t>((uint8_t(p[14]) << 8) | uint8_t(p[15]));
    if (!id || (kind != Data && p.size() != header)) return;
    auto stream = streams.find(id);
    if (kind == Open) {
      if (!in.link.host || stream != streams.end()) return;
      const auto rule = std::find_if(rules.begin(), rules.end(), [&](const auto& entry) {
        return entry.second.rule.link == in.link && entry.second.rule.service == port;
      });
      if (rule == rules.end() || streams.size() >= 32) {
        send(in.link, Packet(Close, id)); return;
      }
      // The destination comes only from the local user's sharing rule. The
      // peer still sends a shared service port and cannot choose a target.
      const auto socket = std::make_shared<Tcp::socket>(io);
      const auto resolver = std::make_shared<Tcp::resolver>(io);
      auto [it, inserted] = streams.emplace(id, Stream{rule->first, socket});
      it->second.resolver = resolver;
      ++rule->second.rule.streams;
      resolver->async_resolve(rule->second.rule.target, std::to_string(port),
          [this, id, socket, resolver](asio::error_code ec, Tcp::resolver::results_type endpoints) {
            auto found = streams.find(id);
            if (found == streams.end() || found->second.socket != socket) return;
            if (ec) { found->second.connect_failed = true; return; }
            asio::async_connect(*socket, endpoints,
                [this, id, socket](asio::error_code connected, const Tcp::endpoint&) {
                  auto current = streams.find(id);
                  if (current == streams.end() || current->second.socket != socket) return;
                  if (!connected) socket->non_blocking(true, connected);
                  current->second.connect_failed = bool(connected);
                  current->second.ready = !connected;
                });
          });
      return;
    }
    if (stream == streams.end()) return;
    auto& s = stream->second;
    const auto& link = rules.at(s.rule).rule.link;
    if (link != in.link) return;
    if (kind == Close) {
      rules.at(s.rule).rule.status = "连接已关闭";
      Drop(id, send, false); return;
    }
    if (kind == Ready && !link.host && !s.ready) s.ready = true;
    else if (kind == Data && s.ready && !s.received_fin && s.writing.empty() && p.size() > header) {
      s.writing.assign(p, header); s.offset = 0;
    } else if (kind == Ack && s.awaiting_ack) s.awaiting_ack = false;
    else if (kind == Fin && !s.received_fin && s.writing.empty() && s.ready) {
      s.received_fin = true;
      asio::error_code ignored;
      s.socket->shutdown(Tcp::socket::shutdown_send, ignored);
    } else { Drop(id, send, true); return; }
    s.progress = Clock::now();
  }
};
DesktopTcpForward::DesktopTcpForward() : state_(std::make_unique<State>()) {}
DesktopTcpForward::~DesktopTcpForward() = default;
bool DesktopTcpForward::IsValidTarget(const std::string& host) { return TargetHost(host).has_value(); }
bool DesktopTcpForward::IsFrame(const char* data, size_t size) {
  return data && size >= header && size <= header + chunk && std::string_view(data, magic.size()) == magic;
}
void DesktopTcpForward::Receive(const Link& link, const char* data, size_t size) {
  if (!IsFrame(data, size)) return;
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if (std::find(s.enabled.begin(), s.enabled.end(), link) == s.enabled.end()) return;
  if (s.queue.size() < 128) s.queue.push_back({link, std::string(data,size)});
  else if (std::find(s.overflow.begin(), s.overflow.end(), link) == s.overflow.end())
    s.overflow.push_back(link);
}
std::string DesktopTcpForward::Add(const Link& link, uint16_t local, uint16_t service, std::string target) {
  auto& s = *state_;
  if (!service || (!link.host && !local) || link.session.empty()) return "请选择连接并输入有效端口";
  const auto host = TargetHost(std::move(target));
  if (!host) return "请输入有效的目标 IP 或域名";
  if (s.rules.size() >= 32) return "转发规则已满";
  for (const auto& [_, b] : s.rules)
    if ((link.host && b.rule.link == link && b.rule.service == service) ||
        (!link.host && !b.rule.link.host && b.rule.local == local)) return "端口已配置";
  State::Binding binding{{++s.next, link, local, service, 0, link.host ? "已共享" : "监听中", *host}, {}};
  if (!link.host) {
    asio::error_code ec;
    auto listener = std::make_unique<Tcp::acceptor>(s.io);
    listener->open(Tcp::v4(), ec);
#ifdef _WIN32
    if (!ec) {
      BOOL exclusive = TRUE;
      if (setsockopt(listener->native_handle(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0)
        return "无法独占监听端口";
    }
#endif
    if (!ec) listener->bind({asio::ip::address_v4::loopback(), local}, ec);
    if (!ec) listener->listen(8, ec);
    if (!ec) listener->non_blocking(true,ec);
    if (ec) return "监听失败：" + ec.message();
    binding.listener = std::move(listener);
  }
  s.rules.emplace(s.next, std::move(binding));
  s.UpdateLinks();
  return {};
}
void DesktopTcpForward::Remove(int id, const Send& send) {
  auto& s = *state_;
  std::vector<uint64_t> close;
  for (const auto& [stream, item] : s.streams) if (item.rule == id) close.push_back(stream);
  for (auto stream : close) s.Drop(stream, send, true);
  s.rules.erase(id);
  s.UpdateLinks();
}
std::vector<DesktopTcpForward::Rule> DesktopTcpForward::Rules() const {
  std::vector<Rule> result;
  for (const auto& [_, b] : state_->rules) result.push_back(b.rule);
  return result;
}
void DesktopTcpForward::Tick(const std::vector<Link>& active, const Send& send) {
  auto& s = *state_;
  std::deque<State::Incoming> incoming;
  std::vector<Link> overflow;
  { std::lock_guard lock(s.mutex); incoming.swap(s.queue); overflow.swap(s.overflow); }
  std::vector<int> removed;
  for (const auto& [id, b] : s.rules)
    if (std::find(active.begin(), active.end(), b.rule.link) == active.end() ||
        std::find(overflow.begin(), overflow.end(), b.rule.link) != overflow.end()) removed.push_back(id);
  for (int id : removed) Remove(id, send);
  for (const auto& msg : incoming) s.Dispatch(msg, send);
  std::set<uint64_t> connecting;
  for (const auto& [id,v] : s.streams)
    if (!v.ready && s.rules.at(v.rule).rule.link.host) connecting.insert(id);
  s.io.restart();
  s.io.poll();
  for (auto id : connecting) {
    auto& v = s.streams.at(id);
    if (v.connect_failed || (v.ready && !send(s.rules.at(v.rule).rule.link, Packet(Ready,id))))
      s.Drop(id,send,true);
  }
  for (auto& [rule_id, b] : s.rules) {
    if (!b.listener || s.streams.size() >= 32) continue;
    asio::error_code ec;
    Tcp::socket sock(s.io);
    b.listener->accept(sock,ec);
    if (ec) continue;
    sock.non_blocking(true,ec);
    uint64_t id = 0;
    if (ec || RAND_bytes(reinterpret_cast<unsigned char*>(&id),sizeof(id)) != 1 ||
        !id || s.streams.count(id) || !send(b.rule.link, Packet(Open,id,b.rule.service))) continue;
    s.streams.emplace(id, State::Stream{rule_id,std::make_shared<Tcp::socket>(std::move(sock))});
    ++b.rule.streams;
  }
  const auto now = Clock::now();
  std::vector<uint64_t> close;
  for (auto& [id,v] : s.streams) {
    auto& rule = s.rules.at(v.rule).rule;
    if ((!v.ready || v.awaiting_ack || !v.writing.empty()) && now-v.progress > std::chrono::seconds(30)) {
      rule.status = "对端未响应"; close.push_back(id); continue;
    }
    if (!v.ready) continue;
    asio::error_code ec;
    if (!v.writing.empty()) {
      auto n = v.socket->write_some(asio::buffer(v.writing.data()+v.offset,v.writing.size()-v.offset),ec);
      if (!ec) {
        v.offset += n; v.progress = now;
        if (v.offset == v.writing.size()) {
          v.writing.clear();
          if (!send(rule.link,Packet(Ack,id))) { close.push_back(id); continue; }
        }
      } else if (!Again(ec)) { close.push_back(id); continue; }
    }
    if (!v.awaiting_ack && !v.sent_fin) {
      std::array<char,chunk> bytes;
      const auto n = v.socket->read_some(asio::buffer(bytes),ec);
      if (!ec && n) {
        auto p = Packet(Data,id); p.append(bytes.data(),n);
        if (!send(rule.link,p)) { close.push_back(id); continue; }
        v.awaiting_ack = true; v.progress = now;
      } else if (ec == asio::error::eof) {
        if (!send(rule.link,Packet(Fin,id))) { close.push_back(id); continue; }
        v.sent_fin = true;
      } else if (ec && !Again(ec)) { close.push_back(id); continue; }
    }
    if (v.sent_fin && v.received_fin) close.push_back(id);
  }
  for (auto id : close) s.Drop(id,send,true);
}
}  // namespace crossdesk
