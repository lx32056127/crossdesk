#undef NDEBUG
#include "ice_agent.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

using minirtc::IceAgent;
using namespace std::chrono_literals;

template<class Predicate> void Wait(Predicate ready) {
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (!ready() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(2ms);
  assert(ready());
}
struct Peer {
  std::unique_ptr<IceAgent> ice;
  std::atomic<bool> gathered{false}, ready{false}, failed{false};
  std::atomic<int> legacy_received{0};
  std::mutex mutex;
  std::map<uint32_t, std::vector<std::vector<uint8_t>>> messages;

  Peer(bool client, const std::string& address) {
    minirtc::DirectIcePolicy policy;
    policy.mode = minirtc::IcePolicy::HostOnly;
    policy.local_address = policy.remote_address = address;
    ice = std::make_unique<IceAgent>(client, false, false, MiniRtcTurnDisabled,
                                     true, minirtc::IceServerConfiguration{}, policy);
    // IceTransport normally collapses the media SDP sections before passing
    // them to libnice. This lower-level test uses its single native ICE stream.
    ice->has_audio_stream_ = false;
    ice->has_data_stream_ = false;
    ice->SetQuicReceiveCallback([this](uint32_t channel, const uint8_t* data, size_t size) {
      std::lock_guard lock(mutex);
      messages[channel].emplace_back(data, data + size);
      return true;
    });
    assert(ice->CreateIceAgent(
      [](NiceAgent*, guint, guint, NiceComponentState state, gpointer user) {
        if (state == NICE_COMPONENT_STATE_FAILED) static_cast<Peer*>(user)->failed = true;
      },
      [](NiceAgent*, NiceCandidate*, gpointer) {},
      [](NiceAgent*, guint, gpointer user) { static_cast<Peer*>(user)->gathered = true; },
      [](NiceAgent*, guint, guint, const char*, const char*, gpointer) {},
      [](NiceAgent*, guint, guint, guint size, gchar* data, gpointer user) {
        if (size == 12 && std::string(data, size) == "legacy-probe")
          ++static_cast<Peer*>(user)->legacy_received;
      },
      [](gpointer user) { static_cast<Peer*>(user)->ready = true; }, this) == 0);
  }
  ~Peer() { ice->DestroyIceAgent(); }
  std::string Sdp(bool quic) {
    auto sdp = ice->AppendFingerprintLine(ice->GenerateLocalSdp());
    const std::string extension = "a=x-minirtc-quic-data:1\r\n";
    assert(sdp.find(extension) != std::string::npos);
    if (!quic) sdp.erase(sdp.find(extension), extension.size());
    return sdp;
  }
  size_t Count(uint32_t channel) {
    std::lock_guard lock(mutex);
    return messages[channel].size();
  }
};

int main(int argc, char** argv) {
  if (argc != 3 || std::string(argv[1]) != "--local-address" ||
      !minirtc::ParseDirectAddress(argv[2])) {
    std::fprintf(stderr, "Usage: quic_ice_test --local-address <this machine's IPv4/IPv6 address>\n");
    return 2;
  }
  for (bool quic : {true, false}) {
    Peer a(true, argv[2]), b(false, argv[2]);
    assert(a.ice->GatherCandidates() == 0 && b.ice->GatherCandidates() == 0);
    Wait([&] { return a.gathered && b.gathered; });
    auto a_sdp = a.Sdp(quic), b_sdp = b.Sdp(quic);
    assert(a.ice->SetRemoteSdp(b_sdp) == 0 && b.ice->SetRemoteSdp(a_sdp) == 0);
    Wait([&] { return a.ready && b.ready; });
    assert(!a.failed && !b.failed);
    assert(a.ice->UsesQuicData() == quic && b.ice->UsesQuicData() == quic);
    if (quic) {
      assert(a.ice->IsQuicDataReady() && b.ice->IsQuicDataReady());
      std::vector<uint8_t> payload(50000, 0xa5);
      auto sender = [&](Peer& peer, uint32_t channel) {
        for (int i = 0; i < 20; ++i)
          assert(peer.ice->SendQuicData(channel,
              reinterpret_cast<const char*>(payload.data()), payload.size()) == 0);
      };
      std::thread one([&] { sender(a, 10); });
      std::thread two([&] { sender(b, 20); });
      one.join(); two.join();
      Wait([&] { return a.Count(20) == 20 && b.Count(10) == 20; });
      { std::lock_guard lock(a.mutex); for (const auto& p : a.messages[20]) assert(p == payload); }
      { std::lock_guard lock(b.mutex); for (const auto& p : b.messages[10]) assert(p == payload); }
      // Once selected, a remote SDP update cannot switch to KCP mid-session.
      assert(a.ice->SetRemoteSdp(b.Sdp(false)) == -1);
      a.ice->StopSending();
      assert(a.ice->SendQuicData(10, "x", 1) == -1);
      puts("ICE/DTLS/QUIC handshake, concurrent bidirectional data and teardown passed");
    } else {
      assert(!a.ice->IsQuicDataReady() && !b.ice->IsQuicDataReady());
      assert(a.ice->Send("legacy-probe", 12) == 0);
      Wait([&] { return b.legacy_received == 1; });
      assert(a.ice->SendQuicData(10, "x", 1) == -1);
      puts("Legacy SDP keeps the original transport and rejects QUIC sends");
    }
  }
}
