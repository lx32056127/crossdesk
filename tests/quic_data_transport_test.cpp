#undef NDEBUG
#include "quic_data_transport.h"
#include "ice_utils.h"

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cassert>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <thread>
#include <vector>

using minirtc::QuicDataTransport;
using Packet = QuicDataTransport::Packet;

struct Identity {
  EVP_PKEY* key = nullptr;
  X509* cert = nullptr;
  explicit Identity(int serial) {
    auto* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    assert(ctx && EVP_PKEY_keygen_init(ctx) > 0);
    assert(EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) > 0);
    assert(EVP_PKEY_keygen(ctx, &key) > 0);
    EVP_PKEY_CTX_free(ctx);
    cert = X509_new();
    assert(cert && X509_set_version(cert, 2));
    ASN1_INTEGER_set(X509_get_serialNumber(cert), serial);
    X509_gmtime_adj(X509_get_notBefore(cert), -60);
    X509_gmtime_adj(X509_get_notAfter(cert), 3600);
    X509_set_pubkey(cert, key);
    auto* name = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>("DTLS-SRTP Self-Signed"), -1, -1, 0);
    X509_set_issuer_name(cert, name);
    assert(X509_sign(cert, key, EVP_sha256()) > 0);
  }
  ~Identity() { X509_free(cert); EVP_PKEY_free(key); }
};

struct Pair {
  QuicDataTransport a, b;
  uint64_t now = 1000000;
  struct Datagram { bool to_a; Packet bytes; uint64_t at; };
  std::deque<Datagram> packets;
  std::map<uint32_t, std::vector<Packet>> a_messages, b_messages;
  size_t sent = 0;
  bool loss = false, corrupt = false;
  bool Send(bool to_a, const Packet& packet) {
    assert(packet.size() <= 1204 && QuicDataTransport::IsPacket(packet.data(), packet.size()));
    ++sent;
    if (loss && sent % 11 == 0) return true;
    if (corrupt && sent % 7 == 0) {
      Packet modified = packet;
      modified.back() ^= 0x40;
      packets.push_back({to_a, modified, now + 3000});
    }
    // Deterministic jitter, reordering and duplicate packets.
    packets.push_back({to_a, packet, now + (loss ? 1000 * (sent % 5 + 1) : 1000)});
    if (loss && sent % 17 == 0) packets.push_back({to_a, packet, now + 8000});
    return true;
  }
  bool Start(Identity& one, Identity& two, X509* pin_a = nullptr, X509* pin_b = nullptr) {
    return b.Start(false, two.cert, two.key, pin_b ? pin_b : one.cert, now,
        [this](const Packet& p) { return Send(true, p); },
        [this](uint32_t c, const uint8_t* p, size_t n) {
          b_messages[c].emplace_back(p, p + n); return true;
        }) &&
      a.Start(true, one.cert, one.key, pin_a ? pin_a : two.cert, now,
        [this](const Packet& p) { return Send(false, p); },
        [this](uint32_t c, const uint8_t* p, size_t n) {
          a_messages[c].emplace_back(p, p + n); return true;
        });
  }
  void Step() {
    now += 1000;
    // Callbacks only enqueue packets; do not reenter either TLS stack.
    for (auto i = packets.begin(); i != packets.end();) {
      if (i->at > now) { ++i; continue; }
      auto packet = std::move(*i);
      i = packets.erase(i);
      (packet.to_a ? a : b).Receive(packet.bytes.data(), packet.bytes.size(), now);
    }
    a.Poll(now); b.Poll(now);
  }
  void Connect() {
    for (int i = 0; i < 10000 && !(a.Ready() && b.Ready()); ++i) Step();
    assert(a.Ready() && b.Ready());
  }
};

int main() {
  const std::string attr = std::string(minirtc::kQuicDataAttribute) + "\r\n";
  assert(minirtc::SupportsQuicData(minirtc::PreserveQuicCapability(
      "m=video\r\nm=data\r\n" + attr, "m=video\r\n")));
  assert(!minirtc::SupportsQuicData(minirtc::PreserveQuicCapability(
      attr + attr, "m=video\r\n" + attr)));
  assert(!minirtc::SupportsQuicData(minirtc::PreserveQuicCapability(
      "a=x-minirtc-quic-data:2\r\n" + attr, attr)));
  assert(!minirtc::SupportsQuicData(minirtc::PreserveQuicCapability("m=video\r\n", attr)));
  Identity one(1), two(2), stranger(3);
  {
    Pair pair;
    assert(pair.Start(one, two));
    const uint8_t before = 7;
    assert(!pair.a.Queue(1, &before, 1));
    pair.Connect();
    pair.loss = pair.corrupt = true;
    std::map<uint32_t, std::vector<Packet>> expected_a, expected_b;
    for (uint32_t channel = 1; channel <= 12; ++channel) {
      for (uint32_t sequence = 0; sequence < 8; ++sequence) {
        Packet message(1 + (channel * 321 + sequence * 997) % 32000,
                       static_cast<uint8_t>(channel + sequence));
        assert(pair.a.Queue(channel, message.data(), message.size()));
        assert(pair.b.Queue(channel, message.data(), message.size()));
        expected_a[channel].push_back(message);
        expected_b[channel].push_back(message);
      }
    }
    for (int i = 0; i < 30000 &&
        (pair.a_messages != expected_a || pair.b_messages != expected_b); ++i) pair.Step();
    assert(pair.a_messages == expected_a && pair.b_messages == expected_b);
    assert(!pair.a.Failed() && !pair.b.Failed());
    assert(pair.a.QueuedBytes() == 0 && pair.b.QueuedBytes() == 0);
    Packet large(QuicDataTransport::kMaxMessage, 0x5a);
    size_t accepted = 0;
    while (pair.a.Queue(25, large.data(), large.size())) ++accepted;
    assert(accepted > 0 && accepted <= 4);
    assert(pair.a.QueuedBytes() <= QuicDataTransport::kMaxQueued);
    assert(!pair.a.Queue(0, large.data(), 1));
    assert(!pair.a.Queue(1, large.data(), 0));
    assert(!pair.a.Queue(1, nullptr, 1));
    assert(!pair.a.Queue(1, large.data(), QuicDataTransport::kMaxMessage + 1));
    for (int i = 0; i < 30000 && pair.b_messages[25].size() < accepted; ++i) pair.Step();
    assert(pair.b_messages[25].size() == accepted);
    for (const auto& message : pair.b_messages[25]) assert(message == large);
    pair.a.Stop();
    assert(!pair.a.Ready() && pair.a.QueuedBytes() == 0);
    assert(!pair.a.Queue(1, &before, 1));
    puts("QUIC mutual TLS, bidirectional streams, loss/reorder/tamper, framing and queue limits passed");
  }
  for (int side = 0; side < 2; ++side) {
    Pair pair;
    assert(pair.Start(one, two, side == 0 ? stranger.cert : nullptr,
                                  side == 1 ? stranger.cert : nullptr));
    for (int i = 0; i < 12000; ++i) pair.Step();
    assert(!pair.a.Ready() && !pair.b.Ready());
    assert(pair.a_messages.empty() && pair.b_messages.empty());
  }
  {
    QuicDataTransport endpoint;
    assert(!endpoint.Start(true, nullptr, one.key, two.cert, 1,
        [](const Packet&) { return true; },
        [](uint32_t, const uint8_t*, size_t) { return true; }));
    assert(endpoint.Start(true, one.cert, one.key, two.cert, 1,
        [](const Packet&) { return true; },
        [](uint32_t, const uint8_t*, size_t) { return true; }));
    for (uint64_t t = 1; t < 12000000; t += 1000) endpoint.Poll(t);
    assert(endpoint.Failed());
  }
  puts("QUIC wrong server/client certificate, missing identity and handshake timeout passed");
  {
    // Matching certificate bytes without the corresponding private key must
    // fail CertificateVerify, even though the certificate pin itself matches.
    Pair pair;
    auto* saved_key = two.key;
    two.key = stranger.key;
    assert(pair.Start(one, two));
    two.key = saved_key;
    for (int i = 0; i < 12000; ++i) pair.Step();
    assert(!pair.a.Ready() && !pair.b.Ready());
    assert(pair.a_messages.empty() && pair.b_messages.empty());
    puts("QUIC matching certificate with wrong signing key rejected");
  }
  {
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) workers.emplace_back([&] {
      Pair pair;
      assert(pair.Start(one, two));
      pair.Connect();
      Packet payload(4000, 0x35);
      assert(pair.a.Queue(77, payload.data(), payload.size()));
      for (int j = 0; j < 10000 && pair.b_messages[77].empty(); ++j) pair.Step();
      assert(pair.b_messages[77] == std::vector<Packet>{payload});
    });
    for (auto& worker : workers) worker.join();
    puts("Independent QUIC contexts on four threads passed");
  }
}
