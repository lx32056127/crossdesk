#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

typedef struct x509_st X509;
typedef struct evp_pkey_st EVP_PKEY;

namespace minirtc {

// Single-threaded QUIC endpoint driven by the owning ICE context. It never
// opens sockets: packets use the already selected/authenticated ICE route.
class QuicDataTransport {
 public:
  static constexpr size_t kMaxMessage = 1024 * 1024;
  static constexpr size_t kMaxQueued = 4 * 1024 * 1024;
  static constexpr size_t kMaxChannels = 128;
  using Packet = std::vector<uint8_t>;
  using SendPacket = std::function<bool(const Packet&)>;
  using ReceiveMessage = std::function<bool(uint32_t, const uint8_t*, size_t)>;

  QuicDataTransport();
  ~QuicDataTransport();
  QuicDataTransport(const QuicDataTransport&) = delete;
  QuicDataTransport& operator=(const QuicDataTransport&) = delete;

  // remote_certificate must come from the fingerprint-verified DTLS session.
  // Keys/certificates are copied. No ticket cache, resumption, or 0-RTT.
  bool Start(bool client, X509* certificate, EVP_PKEY* key,
             X509* remote_certificate, uint64_t now_us,
             SendPacket send, ReceiveMessage receive);
  bool Queue(uint32_t channel, const uint8_t* data, size_t size);
  void Receive(const uint8_t* data, size_t size, uint64_t now_us);
  void Poll(uint64_t now_us);
  void Stop();
  bool Ready() const;
  bool Failed() const;
  size_t QueuedBytes() const;
  uint64_t NextWake(uint64_t now_us) const;
  static bool IsPacket(const uint8_t* data, size_t size);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace minirtc
