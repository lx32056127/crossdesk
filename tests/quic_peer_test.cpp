#undef NDEBUG
#include "minirtc.h"
#include "direct_address.h"

#include <nlohmann/json.hpp>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
static std::atomic<int> quic_authenticated{0};

struct Peer {
  MiniRtcParams params{};
  MiniRtcPeerPtr* handle = nullptr;
  std::string id, remote;
  bool quic;
  std::atomic<bool> ready{false}, failed{false};
  std::atomic<uint64_t> inbound_bytes{0}, outbound_bytes{0};
  std::atomic<uint32_t> inbound_rtp{0}, outbound_rtp{0};
  std::mutex mutex;
  std::deque<std::string> signals;
  std::map<std::string, std::vector<std::string>> received;

  Peer(bool client, const char* address, bool enable_quic)
      : id(client ? "test-a" : "test-b"),
        remote(client ? "test-b" : "test-a"), quic(enable_quic) {
    params.user_id = id.c_str();
    params.user_data = this;
    params.enable_srtp = true;
    params.disable_receiver_padding_probing = true;
    params.on_signal_status = [](MiniRtcSignalStatus, const char*, size_t, void*) {};
    params.on_net_status_report = [](const char*, size_t, MiniRtcTraversalMode,
        const MiniRtcNetTrafficStats* stats, const char*, size_t, void* p) {
      auto& self = *static_cast<Peer*>(p);
      // Native IO statistics report one-second intervals. Handshake reports
      // contain zero rates and must not erase the previously accumulated data.
      self.inbound_bytes += stats->data_inbound_stats.bitrate / 8;
      self.outbound_bytes += stats->data_outbound_stats.bitrate / 8;
      self.inbound_rtp = stats->data_inbound_stats.rtp_packet_count;
      self.outbound_rtp = stats->data_outbound_stats.rtp_packet_count;
    };
    params.on_connection_status = [](MiniRtcConnectionStatus status, const char*, size_t, void* p) {
      auto& self = *static_cast<Peer*>(p);
      if (status == MiniRtcConnectionConnected) self.ready = true;
      if (status == MiniRtcConnectionFailed) self.failed = true;
    };
    params.on_receive_data_buffer = [](const char* data, size_t size, const char* id,
        size_t id_size, const char* stream, size_t stream_size, void* p) {
      auto& self = *static_cast<Peer*>(p);
      assert(std::string(id, id_size) == self.remote);
      const std::string name(stream, stream_size);
      {
        std::lock_guard lock(self.mutex);
        self.received[name].emplace_back(data, size);
      }
      // Reply from the native receive callback: must queue without reentering TLS.
      if (name == "control" && std::string(data, size) == "ping")
        assert(MiniRtcSendReliableDataFrameToPeer(self.handle, "pong", 4,
            "reply", self.remote.data(), self.remote.size()) == 0);
    };
    handle = MiniRtcCreatePeer(&params);
    assert(handle);
    MiniRtcDirectOptions options{};
    options.struct_size = sizeof(options);
    options.version = 1;
    options.local_id = id.c_str();
    options.remote_id = remote.c_str();
    options.session_id = "quic-test-session";
    options.local_address = options.remote_address = address;
    options.offerer = client;
    options.context = this;
    options.on_error = [](MiniRtcDirectError error, void* p) {
      static_cast<Peer*>(p)->failed = true;
      std::fprintf(stderr, "direct error=%d\n", int(error));
    };
    options.send_signal = [](const char* data, size_t size, void* p) {
      auto& self = *static_cast<Peer*>(p);
      auto json = nlohmann::json::parse(data, data + size);
      const auto type = json.at("type").get<std::string>();
      assert(json.at("transmission_id") == "quic-test-session");
      assert(json.at("user_id") == self.id && json.at("remote_user_id") == self.remote);
      nlohmann::json out;
      // Match the desktop LAN adapter's authenticated signaling envelope.
      if (type == "offer" || type == "answer") {
        if (!self.quic) {
          auto sdp = json["sdp"].get<std::string>();
          const std::string attr = "a=x-minirtc-quic-data:1\r\n";
          const auto at = sdp.find(attr);
          assert(at != std::string::npos);
          sdp.erase(at, attr.size());
          json["sdp"] = sdp;
        }
        out = {{"type", type}, {"sdp", json.at("sdp")}};
      } else {
        assert(type == "new_candidate");
        out = {{"type", "candidate"}, {"ufrag", json.at("ufrag")}};
        if (json.at("sdp") == "a=end-of-candidates\r\n") out["end_of_candidates"] = true;
        else out["candidate"] = json.at("sdp");
      }
      out["session_id"] = "quic-test-session";
      std::lock_guard lock(self.mutex);
      self.signals.push_back(out.dump());
      return 0;
    };
    assert(MiniRtcInitDirectPeer(handle, &options) == 0);
    assert(MiniRtcAddVideoStream(handle, "video") == 0);
    for (auto name : {"control", "reply", "file_transfer"})
      assert(MiniRtcAddDataStream(handle, name, true) == 0);
    assert(MiniRtcAddDataStream(handle, "unreliable", false) == 0);
  }
  ~Peer() { MiniRtcDestroyPeer(&handle); }
  void Pump(Peer& other) {
    std::deque<std::string> pending;
    { std::lock_guard lock(mutex); pending.swap(signals); }
    for (const auto& message : pending) {
      const int result = MiniRtcReceiveDirectSignal(other.handle, message.data(), message.size());
      if (result) {
        const auto json = nlohmann::json::parse(message);
        std::fprintf(stderr, "signal rejected: type=%s session=%s\n",
            json.value("type", "").c_str(), json.value("session_id", "").c_str());
      }
      assert(result == 0);
    }
  }
  size_t Count(const char* stream) {
    std::lock_guard lock(mutex);
    return received[stream].size();
  }
};

int main(int argc, char** argv) {
  if (argc != 3 || std::string(argv[1]) != "--local-address" ||
      !minirtc::ParseDirectAddress(argv[2])) return 2;
  assert(MiniRtcConfigureLogging(MiniRtcLogInfo,
      [](const MiniRtcLogRecord* record, void*) {
        const std::string message(record->message, record->message_size);
        if (message.find("QUIC reliable data transport mutually authenticated") != std::string::npos)
          ++quic_authenticated;
        if (record->level >= MiniRtcLogWarn) std::fprintf(stderr, "%s\n", message.c_str());
      }, nullptr) == 0);
  for (bool quic : {true, false}) {
    Peer a(true, argv[2], quic), b(false, argv[2], quic);
    assert(MiniRtcStartDirectSession(b.handle, false) == 0);
    assert(MiniRtcStartDirectSession(a.handle, true) == 0);
    const char* stage = "handshake";
    auto wait = [&](auto predicate) {
      const auto deadline = std::chrono::steady_clock::now() + 15s;
      while (!predicate() && !a.failed && !b.failed && std::chrono::steady_clock::now() < deadline) {
        a.Pump(b); b.Pump(a);
        std::this_thread::sleep_for(2ms);
      }
      if (a.failed || b.failed || !predicate()) {
        std::fprintf(stderr, "timeout/failure: quic=%d stage=%s ready=%d/%d files=%zu/%zu "
            "reply=%zu input=%zu in=%llu/%llu out=%llu/%llu\n", quic, stage, int(a.ready.load()), int(b.ready.load()),
            a.Count("file_transfer"), b.Count("file_transfer"),
            a.Count("reply"), b.Count("unreliable"),
            (unsigned long long)a.inbound_bytes.load(), (unsigned long long)b.inbound_bytes.load(),
            (unsigned long long)a.outbound_bytes.load(), (unsigned long long)b.outbound_bytes.load());
      }
      assert(!a.failed && !b.failed && predicate());
    };
    wait([&] { return a.ready && b.ready; });
    if (quic) wait([&] { return quic_authenticated == 2; });
    assert(MiniRtcSendReliableDataFrameToPeer(a.handle, "ping", 4, "control",
                                             a.remote.data(), a.remote.size()) == 0);
    const std::string payload(32000, 'q');
    constexpr size_t messages = 24;
    for (size_t i = 0; i < messages; ++i) {
      assert(MiniRtcSendReliableDataFrameToPeer(a.handle, payload.data(), payload.size(),
          "file_transfer", a.remote.data(), a.remote.size()) == 0);
      assert(MiniRtcSendReliableDataFrameToPeer(b.handle, payload.data(), payload.size(),
          "file_transfer", b.remote.data(), b.remote.size()) == 0);
    }
    assert(MiniRtcSendDataFrameToPeer(a.handle, "input", 5, "unreliable",
                                    a.remote.data(), a.remote.size()) == 0);
    size_t inputs_sent = 1;
    auto next_input = std::chrono::steady_clock::now() + 20ms;
    stage = "data transfer";
    wait([&] {
      // This channel is deliberately best effort: an individual UDP input
      // can be lost during a file burst. Keep sending current input at 50 Hz
      // until one arrives; all reliable messages still require exact delivery.
      if (b.Count("unreliable") == 0 && std::chrono::steady_clock::now() >= next_input) {
        assert(MiniRtcSendDataFrameToPeer(a.handle, "input", 5, "unreliable",
                                         a.remote.data(), a.remote.size()) == 0);
        ++inputs_sent;
        next_input = std::chrono::steady_clock::now() + 20ms;
      }
      return a.Count("file_transfer") == messages && b.Count("file_transfer") == messages &&
             a.Count("reply") == 1 && b.Count("unreliable") > 0;
    });
    {
      std::lock_guard lock(a.mutex);
      assert(a.received["reply"][0] == "pong");
      for (const auto& data : a.received["file_transfer"]) assert(data == payload);
    }
    {
      std::lock_guard lock(b.mutex);
      for (const auto& data : b.received["file_transfer"]) assert(data == payload);
    }
    assert(quic_authenticated == 2);
    stage = "traffic report";
    wait([&] { return a.inbound_bytes >= messages * payload.size() &&
                     a.outbound_bytes >= messages * payload.size() &&
                     b.inbound_bytes >= messages * payload.size() &&
                     b.outbound_bytes >= messages * payload.size(); });
    if (quic) {
      // Only unreliable input uses RTP; QUIC must not fabricate
      // RTP sequence/loss counters for its streams, handshakes or ACK packets.
      assert(a.inbound_rtp == 0 && a.outbound_rtp > 0 && a.outbound_rtp <= inputs_sent);
      assert(b.inbound_rtp > 0 && b.inbound_rtp <= inputs_sent && b.outbound_rtp == 0);
    }
    std::puts(quic ? "Public MiniRTC API: trickle QUIC, channels, callback reply and SRTP input passed"
                   : "Public MiniRTC API: legacy KCP fallback and SRTP input passed");
  }
}
