#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk {

// Rules are owned by the local desktop and expire with their authenticated peer session.
class DesktopTcpForward {
 public:
  struct Link {
    std::string peer, session;
    bool host;
    bool operator==(const Link&) const = default;
  };
  struct Rule {
    int id;
    Link link;
    uint16_t local, service;
    int streams = 0;
    std::string status;
    std::string target = "127.0.0.1";
  };
  using Send = std::function<bool(const Link&, std::string_view)>;
  DesktopTcpForward();
  ~DesktopTcpForward();
  static bool IsFrame(const char* data, size_t size);
  static bool IsValidTarget(const std::string&);
  void Receive(const Link&, const char* data, size_t size);
  std::string Add(const Link&, uint16_t local, uint16_t service,
                  std::string target = "127.0.0.1");
  void Remove(int id, const Send&);
  void Tick(const std::vector<Link>& active, const Send&);
  std::vector<Rule> Rules() const;
 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace crossdesk
