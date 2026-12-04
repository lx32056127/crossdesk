#include "quic_data_transport.h"

#ifdef MINIRTC_ENABLE_QUIC
#include <picoquic.h>
#include <picotls.h>
#include <picotls/openssl.h>

#include <openssl/crypto.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <utility>

namespace minirtc {
namespace {
constexpr uint8_t kMagic[] = {'C', 'D', 'Q', '1'};
constexpr char kAlpn[] = "crossdesk-data/1";
constexpr uint64_t kProtocolError = 0x43445101;
constexpr uint64_t kHandshakeTimeoutUs = 10000000;
constexpr size_t kPacketSize = 1200;
// Upstream TLS-provider initialization and its public PRNG are process-global.
// Serialize library calls across ICE contexts until upstream makes them local.
// Each Poll is bounded; application callbacks must not destroy the endpoint.
std::recursive_mutex quic_library_mutex;

void Append32(std::vector<uint8_t>& bytes, uint32_t value) {
  for (int i = 24; i >= 0; i -= 8) bytes.push_back(uint8_t(value >> i));
}
uint32_t Read32(const uint8_t* data) {
  return uint32_t(data[0]) << 24 | uint32_t(data[1]) << 16 |
         uint32_t(data[2]) << 8 | data[3];
}

// Pin the exact DTLS-authenticated leaf and retain picotls/OpenSSL's real
// CertificateVerify signature verification. A matching fingerprint alone is
// insufficient proof of possession of the private key.
struct PinnedVerifier {
  ptls_verify_certificate_t super{};
  ptls_openssl_verify_certificate_t openssl{};
  std::array<uint8_t, SHA256_DIGEST_LENGTH> fingerprint{};

  static int Verify(ptls_verify_certificate_t* base, ptls_t* tls,
                    const char*,
                    int (**verify_sign)(void*, uint16_t, ptls_iovec_t,
                                       ptls_iovec_t),
                    void** verify_data, ptls_iovec_t* certs, size_t count) {
    auto* self = reinterpret_cast<PinnedVerifier*>(base);
    if (count != 1 || !certs || !certs[0].base || certs[0].len > 16384)
      return PTLS_ALERT_BAD_CERTIFICATE;
    std::array<uint8_t, SHA256_DIGEST_LENGTH> actual{};
    if (!SHA256(certs[0].base, certs[0].len, actual.data()) ||
        CRYPTO_memcmp(actual.data(), self->fingerprint.data(), actual.size()))
      return PTLS_ALERT_BAD_CERTIFICATE;
    // Identity is the authenticated peer certificate, not a DNS hostname.
    return self->openssl.super.cb(&self->openssl.super, tls, nullptr,
                                   verify_sign, verify_data, certs, count);
  }
  static void Free(ptls_verify_certificate_t* base) {
    auto* self = reinterpret_cast<PinnedVerifier*>(base);
    ptls_openssl_dispose_verify_certificate(&self->openssl);
    delete self;
  }
};
}  // namespace

struct QuicDataTransport::Impl {
  struct Sender {
    uint64_t stream = 0;
    size_t offset = 0;
    std::deque<Packet> messages;
  };
  struct Receiver {
    uint32_t channel = 0;
    bool has_channel = false;
    Packet partial;
  };
  picoquic_quic_t* quic = nullptr;
  picoquic_cnx_t* connection = nullptr;
  sockaddr_in local{}, remote{};
  bool client = false, ready = false, failed = false;
  uint64_t started = 0, now = 0;
  size_t queued = 0, buffered = 0;
  SendPacket send;
  ReceiveMessage receive;
  std::map<uint32_t, Sender> senders;
  std::map<uint64_t, uint32_t> sender_streams;
  std::map<uint64_t, Receiver> receivers;
  std::map<uint32_t, uint64_t> receiver_channels;

  ~Impl() { if (quic) picoquic_free(quic); }
  void Fail() {
    if (failed) return;
    failed = true;
    ready = false;
    if (connection) picoquic_close(connection, kProtocolError);
    senders.clear();
    sender_streams.clear();
    receivers.clear();
    receiver_channels.clear();
    queued = buffered = 0;
  }

  int OnEvent(picoquic_cnx_t* cnx, uint64_t stream, uint8_t* bytes,
              size_t length, picoquic_call_back_event_t event) {
    if (failed) return 0;
    if (!connection) {
      if (client) return -1;
      connection = cnx;
      picoquic_enable_keep_alive(cnx, 10000000);
    }
    if (connection != cnx) return -1;
    switch (event) {
      case picoquic_callback_ready:
        ready = true;
        break;
      case picoquic_callback_prepare_to_send: {
        auto it = sender_streams.find(stream);
        if (!ready || it == sender_streams.end()) return -1;
        auto& sender = senders.at(it->second);
        if (sender.messages.empty()) return -1;
        auto& message = sender.messages.front();
        const size_t count = std::min(length, message.size() - sender.offset);
        const bool active = sender.messages.size() > 1 ||
                            sender.offset + count < message.size();
        auto* output = picoquic_provide_stream_data_buffer(bytes, count, 0, active);
        if (!output) return -1;
        std::memcpy(output, message.data() + sender.offset, count);
        sender.offset += count;
        queued -= count;
        if (sender.offset == message.size()) {
          sender.messages.pop_front();
          sender.offset = 0;
        }
        break;
      }
      case picoquic_callback_stream_data: {
        // 0-RTT is disabled. Do not deliver before mutual TLS completes.
        if (!ready || (stream & 3) != (client ? 3u : 2u)) return -1;
        auto it = receivers.find(stream);
        if (it == receivers.end()) {
          if (receivers.size() >= kMaxChannels) return -1;
          it = receivers.emplace(stream, Receiver{}).first;
        }
        auto& receiver = it->second;
        if (length > kMaxQueued - buffered) return -1;
        receiver.partial.insert(receiver.partial.end(), bytes, bytes + length);
        buffered += length;
        size_t consumed = 0;
        if (!receiver.has_channel && receiver.partial.size() >= 4) {
          receiver.channel = Read32(receiver.partial.data());
          if (!receiver.channel || receiver_channels.count(receiver.channel)) return -1;
          receiver_channels.emplace(receiver.channel, stream);
          receiver.has_channel = true;
          consumed = 4;
        }
        while (receiver.has_channel && receiver.partial.size() - consumed >= 4) {
          const size_t size = Read32(receiver.partial.data() + consumed);
          if (!size || size > kMaxMessage) return -1;
          if (receiver.partial.size() - consumed - 4 < size) break;
          if (!receive(receiver.channel, receiver.partial.data() + consumed + 4, size))
            return -1;
          consumed += 4 + size;
        }
        if (consumed) {
          receiver.partial.erase(receiver.partial.begin(), receiver.partial.begin() + consumed);
          buffered -= consumed;
        }
        if (receiver.partial.size() > kMaxMessage + 4) return -1;
        break;
      }
      case picoquic_callback_stream_fin:
      case picoquic_callback_stream_reset:
      case picoquic_callback_stop_sending:
      case picoquic_callback_stateless_reset:
      case picoquic_callback_close:
      case picoquic_callback_application_close:
        Fail();
        break;
      default:
        break;
    }
    return 0;
  }
  static int Callback(picoquic_cnx_t* cnx, uint64_t stream, uint8_t* bytes,
                      size_t length, picoquic_call_back_event_t event,
                      void* context, void*) {
    auto* self = static_cast<Impl*>(context);
    try {
      const int result = self->OnEvent(cnx, stream, bytes, length, event);
      if (result) self->Fail();
      return result;
    } catch (...) {
      self->Fail();
      return -1;
    }
  }
};

QuicDataTransport::QuicDataTransport() = default;
QuicDataTransport::~QuicDataTransport() { Stop(); }

bool QuicDataTransport::Start(bool client, X509* cert, EVP_PKEY* key,
                              X509* peer, uint64_t now_us,
                              SendPacket send, ReceiveMessage receive) {
  std::lock_guard<std::recursive_mutex> lock(quic_library_mutex);
  Stop();
  if (!cert || !key || !peer || !send || !receive) return false;
  auto state = std::make_unique<Impl>();
  state->client = client;
  state->started = state->now = now_us;
  state->send = std::move(send);
  state->receive = std::move(receive);
  state->local.sin_family = state->remote.sin_family = AF_INET;
  state->local.sin_addr.s_addr = state->remote.sin_addr.s_addr = htonl(0x7f000001);
  // Virtual addresses identify the two ends of the ICE tunnel. No socket is
  // bound and no packet is sent to these addresses.
  state->local.sin_port = htons(client ? 10001 : 10002);
  state->remote.sin_port = htons(client ? 10002 : 10001);
  state->quic = picoquic_create(1, nullptr, nullptr, nullptr, kAlpn,
      &Impl::Callback, state.get(), nullptr, nullptr, nullptr, now_us,
      &state->now, nullptr, nullptr, 0);
  if (!state->quic) return false;
  picoquic_set_client_cert_verification_policy(state->quic, 1);
  picoquic_set_client_authentication(state->quic, 1);
  picoquic_set_accept_0rtt(state->quic, 0);
  picoquic_enforce_client_only(state->quic, client);
  picoquic_set_default_pmtud_policy(state->quic, picoquic_pmtud_blocked);
  picoquic_set_mtu_max(state->quic, kPacketSize + 28);

  auto* verifier = new PinnedVerifier;
  X509_STORE* store = X509_STORE_new();
  unsigned int digest_size = 0;
  if (!store || !X509_STORE_add_cert(store, peer) ||
      !X509_digest(peer, EVP_sha256(), verifier->fingerprint.data(), &digest_size) ||
      digest_size != verifier->fingerprint.size() ||
      ptls_openssl_init_verify_certificate(&verifier->openssl, store) != 0) {
    X509_STORE_free(store);
    delete verifier;
    return false;
  }
  X509_STORE_free(store);
  verifier->super = verifier->openssl.super;
  verifier->super.cb = &PinnedVerifier::Verify;
  picoquic_set_verify_certificate_callback(state->quic, &verifier->super,
                                          &PinnedVerifier::Free);

  const int cert_size = i2d_X509(cert, nullptr);
  const int key_size = i2d_PrivateKey(key, nullptr);
  if (cert_size <= 0 || key_size <= 0) return false;
  auto* chain = static_cast<ptls_iovec_t*>(std::calloc(1, sizeof(ptls_iovec_t)));
  if (!chain) return false;
  chain[0].base = static_cast<uint8_t*>(std::malloc(cert_size));
  if (!chain[0].base) { std::free(chain); return false; }
  chain[0].len = cert_size;
  auto* cert_out = chain[0].base;
  i2d_X509(cert, &cert_out);
  picoquic_set_tls_certificate_chain(state->quic, chain, 1);
  Packet private_key(key_size);
  auto* key_out = private_key.data();
  i2d_PrivateKey(key, &key_out);
  const int key_result = picoquic_set_tls_key(state->quic, private_key.data(), private_key.size());
  OPENSSL_cleanse(private_key.data(), private_key.size());
  if (key_result) return false;

  picoquic_tp_t tp{};
  tp.initial_max_stream_data_uni = kMaxMessage + 8;
  tp.initial_max_data = kMaxQueued;
  tp.initial_max_streams_uni = kMaxChannels;
  tp.max_idle_timeout = 30000;
  tp.max_packet_size = kPacketSize;
  tp.max_ack_delay = 1000;
  tp.ack_delay_exponent = 3;
  tp.active_connection_id_limit = 2;
  tp.migration_disabled = 1;
  if (picoquic_set_default_tp(state->quic, &tp)) return false;
  if (client) {
    const picoquic_connection_id_t empty{};
    state->connection = picoquic_create_cnx(state->quic, empty, empty,
        reinterpret_cast<sockaddr*>(&state->remote), now_us, 0, nullptr, kAlpn, 1);
    if (!state->connection || picoquic_start_client_cnx(state->connection)) return false;
    picoquic_enable_keep_alive(state->connection, 10000000);
  }
  impl_ = std::move(state);
  return true;
}

bool QuicDataTransport::Queue(uint32_t channel, const uint8_t* data, size_t size) {
  std::lock_guard<std::recursive_mutex> lock(quic_library_mutex);
  if (!Ready() || !channel || !data || !size || size > kMaxMessage) return false;
  auto& s = *impl_;
  auto it = s.senders.find(channel);
  const bool first = it == s.senders.end();
  const size_t overhead = first ? 8 : 4;
  if (size + overhead > kMaxQueued - s.queued ||
      (first && s.senders.size() >= kMaxChannels)) return false;
  if (first) {
    Impl::Sender sender;
    sender.stream = picoquic_get_next_local_stream_id(s.connection, 1);
    it = s.senders.emplace(channel, std::move(sender)).first;
    s.sender_streams.emplace(it->second.stream, channel);
  }
  Packet message;
  message.reserve(size + overhead);
  if (first) Append32(message, channel);
  Append32(message, static_cast<uint32_t>(size));
  message.insert(message.end(), data, data + size);
  s.queued += message.size();
  it->second.messages.push_back(std::move(message));
  if (picoquic_mark_active_stream(s.connection, it->second.stream, 1, nullptr)) {
    s.Fail();
    return false;
  }
  return true;
}

bool QuicDataTransport::IsPacket(const uint8_t* data, size_t size) {
  return data && size >= sizeof(kMagic) && !std::memcmp(data, kMagic, sizeof(kMagic));
}
void QuicDataTransport::Receive(const uint8_t* data, size_t size, uint64_t now_us) {
  std::lock_guard<std::recursive_mutex> lock(quic_library_mutex);
  if (!impl_ || impl_->failed || !IsPacket(data, size) ||
      size <= sizeof(kMagic) || size > kPacketSize + sizeof(kMagic)) return;
  auto& s = *impl_;
  s.now = now_us;
  Packet packet(data + sizeof(kMagic), data + size);
  // Invalid/forged datagrams are discarded by QUIC; they must not kill an
  // authenticated session merely because the parser reports an error.
  picoquic_incoming_packet(s.quic, packet.data(), packet.size(),
      reinterpret_cast<sockaddr*>(&s.remote), reinterpret_cast<sockaddr*>(&s.local),
      0, 0, now_us);
}
void QuicDataTransport::Poll(uint64_t now_us) {
  std::lock_guard<std::recursive_mutex> lock(quic_library_mutex);
  if (!impl_ || impl_->failed) return;
  auto& s = *impl_;
  s.now = now_us;
  if (!s.ready && now_us - s.started >= kHandshakeTimeoutUs) { s.Fail(); return; }
  // Bound each dispatch so bulk traffic cannot starve ICE/media callbacks.
  for (size_t i = 0; i < 32 && !s.failed; ++i) {
    Packet packet(kPacketSize + sizeof(kMagic));
    std::copy(std::begin(kMagic), std::end(kMagic), packet.begin());
    size_t length = 0;
    sockaddr_storage to{}, from{};
    int index = 0;
    const int result = picoquic_prepare_next_packet(s.quic, now_us,
        packet.data() + sizeof(kMagic), kPacketSize, &length, &to, &from,
        &index, nullptr, nullptr);
    if (result) { s.Fail(); return; }
    if (!length) break;
    packet.resize(length + sizeof(kMagic));
    if (!s.send(packet)) { s.Fail(); return; }
  }
}
void QuicDataTransport::Stop() {
  std::lock_guard<std::recursive_mutex> lock(quic_library_mutex);
  impl_.reset();
}
bool QuicDataTransport::Ready() const { return impl_ && impl_->ready && !impl_->failed; }
bool QuicDataTransport::Failed() const { return impl_ && impl_->failed; }
size_t QuicDataTransport::QueuedBytes() const { return impl_ ? impl_->queued : 0; }
uint64_t QuicDataTransport::NextWake(uint64_t now_us) const {
  std::lock_guard<std::recursive_mutex> lock(quic_library_mutex);
  if (!impl_ || impl_->failed) return now_us + 1000000;
  return picoquic_get_next_wake_time(impl_->quic, now_us);
}
}  // namespace minirtc
#endif  // MINIRTC_ENABLE_QUIC
