#include "runtime/desktop_tcp_forward.h"
#include "tcp_forward_presets.h"
#include <asio.hpp>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using crossdesk::DesktopTcpForward;
using Tcp = asio::ip::tcp;
using namespace std::chrono_literals;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
}
int main() {
  try {
    asio::io_context io;
    // Bind a different loopback address to prove the approved target is used,
    // instead of silently connecting to 127.0.0.1 as the previous code did.
    Tcp::acceptor server(io, {asio::ip::make_address("127.0.0.2"), 0});
    server.non_blocking(true);
    const auto service = server.local_endpoint().port();
    Tcp::acceptor port_reservation(io, {asio::ip::address_v4::loopback(), 0});
    const auto port = port_reservation.local_endpoint().port();
    port_reservation.close();
    DesktopTcpForward client, host;
    const DesktopTcpForward::Link controller{"peer", "session", false}, sharing{"peer", "session", true};
    for (const char* invalid : {"", "[]", "http://host", "host/path", "a..b", "host name", "-host"})
      Check(!host.Add(sharing, 0, service, invalid).empty(), "invalid target accepted");
    const crossdesk::TcpForwardPreset preset{"peer", "127.0.0.2", true, 0, service};
    auto stored = crossdesk::TcpForwardPresetsJson({preset});
    stored[0]["session"] = "old-session"; stored[0]["enabled"] = true;
    const auto restored = crossdesk::ReadTcpForwardPresets(nlohmann::json::parse(stored.dump()));
    Check(restored.size() == 1 && restored[0] == preset && host.Rules().empty(), "preset restore changed rule or activated forwarding");
    Check(!crossdesk::TcpForwardPresetsJson(restored)[0].contains("session") &&
          !crossdesk::TcpForwardPresetsJson(restored)[0].contains("enabled"), "connection grant was persisted");
    auto corrupt = stored;
    corrupt[0]["service"] = UINT64_MAX;
    Check(crossdesk::ReadTcpForwardPresets(corrupt).empty(), "oversized persisted port wrapped");
    corrupt[0]["service"] = -1;
    Check(crossdesk::ReadTcpForwardPresets(corrupt).empty(), "negative persisted port accepted");
    corrupt = stored; corrupt[0]["peer"] = "peer\nother";
    Check(crossdesk::ReadTcpForwardPresets(corrupt).empty(), "control characters accepted in stored identity");
    const auto& saved = restored.front();
    Check(host.Add(sharing, saved.local, saved.service, saved.target).empty(), "explicitly enable restored target");
    Check(client.Add(controller, port, service).empty(), "listen locally");
    Tcp::socket wrong_address(io);
    asio::error_code ec;
    wrong_address.connect({asio::ip::make_address("127.0.0.2"), port}, ec);
    Check(bool(ec), "local listener exposed beyond loopback binding");
    Tcp::socket input(io);
    input.connect({asio::ip::address_v4::loopback(), port}); input.non_blocking(true);
    std::string opened;
    const auto send_host = [&](const auto&, std::string_view data) {
      client.Receive(controller, data.data(), data.size()); return true;
    };
    const auto send_client = [&](const auto&, std::string_view data) {
      if (data.size() >= 6 && data[5] == 1) opened.assign(data);
      host.Receive(sharing, data.data(), data.size()); return true;
    };
    const auto pump = [&] { client.Tick({controller}, send_client); host.Tick({sharing}, send_host); };
    const auto until = [&](auto predicate) {
      const auto deadline = std::chrono::steady_clock::now() + 5s;
      while (std::chrono::steady_clock::now() < deadline) {
        pump(); if (predicate()) return true; std::this_thread::sleep_for(1ms);
      }
      return false;
    };
    Tcp::socket service_socket(io);
    Check(until([&] { server.accept(service_socket, ec); return !ec; }), "approved target did not receive connection");
    service_socket.non_blocking(true);
    const std::string payload(65537, 'x');
    size_t sent = 0; std::string received;
    Check(until([&] {
      if (sent < payload.size()) {
        auto n = input.write_some(asio::buffer(payload.data() + sent, payload.size() - sent), ec);
        if (!ec) sent += n;
      }
      char buffer[4096]; auto n = service_socket.read_some(asio::buffer(buffer), ec);
      if (!ec) received.append(buffer, n);
      return received.size() == payload.size();
    }) && received == payload, "stream data corrupted or credit stalled");
    asio::write(service_socket, asio::buffer("reply", 5));
    std::string reply;
    Check(until([&] { char buffer[16]; auto n = input.read_some(asio::buffer(buffer), ec); if (!ec) reply.append(buffer, n); return reply.size() == 5; }) && reply == "reply", "reverse stream failed");
    const auto streams = host.Rules()[0].streams;
    host.Receive({"peer", "old-session", true}, opened.data(), opened.size()); pump();
    Check(host.Rules()[0].streams == streams, "stale session accepted");
    host.Remove(host.Rules()[0].id, send_host);
    Check(until([&] { char byte; input.read_some(asio::buffer(&byte, 1), ec); return ec == asio::error::eof || ec == asio::error::connection_reset; }), "revoked rule kept socket open");
    Check(host.Rules().empty(), "removed rule retained");
    client.Tick({}, send_client);
    Check(client.Rules().empty(), "disconnected session retained forwarding rule");
    std::cout << "TCP saved rules without grants, approved target, loopback binding, duplex data and revocation passed\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
  }
}
