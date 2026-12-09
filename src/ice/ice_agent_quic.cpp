#include "ice_agent.h"

#ifdef MINIRTC_ENABLE_QUIC
#include <algorithm>
#include "log.h"

namespace minirtc {
bool IceAgent::CanNegotiateQuicData() const {
#ifdef _WIN32
  // Use the negotiated SRTP/KCP path for managed Windows sessions. QUIC
  // failures during candidate checks can otherwise close the media session.
  if (!direct_policy_.enabled()) return false;
#endif
  return enable_srtp_ && !use_reliable_ice_;
}

bool IceAgent::StartQuic() {
  if (!dtls_peer_verified_ || !ssl_ || !on_quic_receive_) return false;
  X509* peer = SSL_get_peer_certificate(ssl_);
  const bool started = quic_.Start(controlling_, dtls_cert_, dtls_pkey_, peer,
      g_get_monotonic_time(),
      [this](const QuicDataTransport::Packet& packet) {
        if (Send(reinterpret_cast<const char*>(packet.data()), packet.size()) != 0) return false;
        if (on_quic_traffic_) on_quic_traffic_(packet.size(), true);
        return true;
      },
      [this](uint32_t channel, const uint8_t* data, size_t size) {
        return !destroyed_ && !send_disabled_ && !dtls_failed_ &&
               on_quic_receive_(channel, data, size);
      });
  X509_free(peer);
  if (started) PollQuic();
  return started;
}

int IceAgent::SendQuicData(uint32_t channel, const char* data, size_t size) {
  if (!channel || !data || !size || size > QuicDataTransport::kMaxMessage ||
      !quic_ready_ || send_disabled_ || destroyed_ || dtls_failed_) return -1;
  {
    std::lock_guard lock(quic_queue_mutex_);
    if (!quic_ready_ || send_disabled_ || destroyed_ ||
        size > QuicDataTransport::kMaxQueued - quic_pending_bytes_) return -1;
    quic_pending_.push_back({channel, std::vector<uint8_t>(data, data + size)});
    quic_pending_bytes_ += size;
    if (!quic_dispatch_source_) {
      // Always queue a source, including calls from a receive/ready callback.
      // g_main_context_invoke may execute inline and reenter picoquic.
      quic_dispatch_source_ = g_idle_source_new();
      g_source_set_priority(quic_dispatch_source_, G_PRIORITY_DEFAULT);
      g_source_set_callback(quic_dispatch_source_, &IceAgent::QuicTick, this, nullptr);
      g_source_attach(quic_dispatch_source_, gcontext_);
    }
  }
  return 0;
}

void IceAgent::PollQuic() {
  if (quic_source_) {
    g_source_destroy(quic_source_);
    g_source_unref(quic_source_);
    quic_source_ = nullptr;
  }
  if (destroyed_ || send_disabled_ || dtls_failed_) return;
  {
    std::lock_guard lock(quic_queue_mutex_);
    if (quic_dispatch_source_) {
      g_source_destroy(quic_dispatch_source_);
      g_source_unref(quic_dispatch_source_);
      quic_dispatch_source_ = nullptr;
    }
  }
  for (;;) {
    QuicPending message;
    {
      std::lock_guard lock(quic_queue_mutex_);
      if (quic_pending_.empty()) break;
      message = std::move(quic_pending_.front());
      quic_pending_.pop_front();
    }
    const bool accepted = quic_.Queue(message.channel, message.data.data(), message.data.size());
    std::lock_guard lock(quic_queue_mutex_);
    if (!accepted) {
      quic_pending_.push_front(std::move(message));
      break;
    }
    quic_pending_bytes_ -= message.data.size();
  }
  quic_.Poll(g_get_monotonic_time());
  if (quic_.Failed()) {
    LOG_ERROR("QUIC reliable data transport failed; closing the session");
    StopQuic();
    FailDtlsHandshake();
    return;
  }
  if (quic_.Ready() && !quic_ready_.exchange(true)) {
    LOG_INFO("QUIC reliable data transport mutually authenticated");
    if (on_cb_dtls_done_) on_cb_dtls_done_(user_ptr_);
  }
  ScheduleQuic();
}

void IceAgent::ScheduleQuic() {
  if (destroyed_ || send_disabled_ || dtls_failed_) return;
  const auto now = g_get_monotonic_time();
  uint64_t wake = quic_.NextWake(now);
  {
    std::lock_guard lock(quic_queue_mutex_);
    if (!quic_pending_.empty()) wake = std::min(wake, uint64_t(now + 1000));
  }
  // One-shot source; do not wake an idle established connection every ms.
  wake = std::clamp(wake, uint64_t(now + 1), uint64_t(now + 1000000));
  quic_source_ = g_timeout_source_new(0);
  g_source_set_ready_time(quic_source_, wake);
  g_source_set_callback(quic_source_, &IceAgent::QuicTick, this, nullptr);
  g_source_attach(quic_source_, gcontext_);
}

gboolean IceAgent::QuicTick(gpointer data) {
  static_cast<IceAgent*>(data)->PollQuic();
  return G_SOURCE_REMOVE;
}

void IceAgent::StopQuic() {
  quic_ready_ = false;
  if (quic_source_) {
    g_source_destroy(quic_source_);
    g_source_unref(quic_source_);
    quic_source_ = nullptr;
  }
  quic_.Stop();
  std::lock_guard lock(quic_queue_mutex_);
  quic_pending_.clear();
  quic_pending_bytes_ = 0;
  if (quic_dispatch_source_) {
    g_source_destroy(quic_dispatch_source_);
    g_source_unref(quic_dispatch_source_);
    quic_dispatch_source_ = nullptr;
  }
}
}  // namespace minirtc
#endif
