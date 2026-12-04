#include "runtime/desktop_wake_on_lan.h"
#include <asio.hpp>
#include <algorithm>
#ifdef _WIN32
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#endif

namespace crossdesk {
bool NativeWakeSupported() {
#ifdef __OHOS__
  return false;
#else
  return true;
#endif
}
std::string ExecuteNativeWake(const wake_on_lan::Target& requested) {
  const auto target = wake_on_lan::Normalize(requested);
  if (!target) return "invalid_target";
  const auto packet = wake_on_lan::MagicPacket(target->mac);
  const auto destination = *wake_on_lan::Ipv4(target->broadcast);
  std::vector<uint32_t> addresses;
  const auto add = [&](uint32_t address, unsigned prefix) {
    if (wake_on_lan::BroadcastMatches(address, prefix, destination) &&
        std::find(addresses.begin(), addresses.end(), address) == addresses.end()) addresses.push_back(address);
  };
#ifdef _WIN32
  ULONG size = 16 * 1024;
  std::vector<unsigned char> storage(size);
  ULONG result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
      nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()), &size);
  if (result == ERROR_BUFFER_OVERFLOW && size <= 1024 * 1024) {
    storage.resize(size);
    result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()), &size);
  }
  if (result != NO_ERROR) return "interfaces_unavailable";
  for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()); adapter; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp || (adapter->IfType != IF_TYPE_ETHERNET_CSMACD && adapter->IfType != IF_TYPE_IEEE80211)) continue;
    for (auto* entry = adapter->FirstUnicastAddress; entry; entry = entry->Next) {
      if (!entry->Address.lpSockaddr || entry->Address.lpSockaddr->sa_family != AF_INET) continue;
      add(ntohl(reinterpret_cast<sockaddr_in*>(entry->Address.lpSockaddr)->sin_addr.s_addr), entry->OnLinkPrefixLength);
    }
  }
#else
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) return "interfaces_unavailable";
  for (auto* entry = interfaces; entry; entry = entry->ifa_next) {
    if (!entry->ifa_addr || !entry->ifa_netmask || entry->ifa_addr->sa_family != AF_INET ||
        !(entry->ifa_flags & IFF_UP) || !(entry->ifa_flags & IFF_BROADCAST) || (entry->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT))) continue;
    const auto mask = ntohl(reinterpret_cast<sockaddr_in*>(entry->ifa_netmask)->sin_addr.s_addr);
    unsigned prefix = 0;
    while (prefix < 32 && (mask & (uint32_t(1) << (31 - prefix)))) ++prefix;
    if (prefix < 32 && (mask << prefix) != 0) continue;
    add(ntohl(reinterpret_cast<sockaddr_in*>(entry->ifa_addr)->sin_addr.s_addr), prefix);
  }
  freeifaddrs(interfaces);
#endif
  if (addresses.empty()) return "broadcast_not_on_local_network";
  asio::io_context io;
  bool sent = false;
  for (const auto address : addresses) {
    asio::error_code error;
    asio::ip::udp::socket socket(io);
    socket.open(asio::ip::udp::v4(), error); if (error) continue;
    socket.set_option(asio::socket_base::broadcast(true), error); if (error) continue;
    socket.bind({asio::ip::address_v4(address), 0}, error); if (error) continue;
    socket.non_blocking(true, error); if (error) continue;
    for (int attempt = 0; attempt < 3; ++attempt) {
      const auto bytes = socket.send_to(asio::buffer(*packet), {asio::ip::address_v4(destination), 9}, 0, error);
      sent = sent || (!error && bytes == packet->size());
    }
  }
  return sent ? "" : "send_failed";
}
}  // namespace crossdesk
