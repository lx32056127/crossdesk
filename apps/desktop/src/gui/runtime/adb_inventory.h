#pragma once
#include <asio.hpp>
#include <array>
#include <charconv>
#include <string_view>
#include <stdexcept>
#include <string>

namespace crossdesk::adb {
// One bounded ADB smart-socket request. Both the destination and request bytes
// are selected here, regardless of what the controller sent.
class InventoryQuery {
 public:
  explicit InventoryQuery(const std::string& operation) : socket_(io_) {
    if (operation == "adb_wire_version") request_ = "000chost:version";
    else if (operation == "adb_wire_devices") request_ = "000chost:devices";
    else if (operation == "adb_wire_long") request_ = "000ehost:devices-l";
    else throw std::invalid_argument("INVALID_ARGUMENT");
    socket_.async_connect({asio::ip::address_v4::loopback(), 5037}, [this](asio::error_code ec) {
      if (ec) { failed_ = true; return; }
      asio::async_write(socket_, asio::buffer(request_), [this](asio::error_code error, size_t) {
        if (error) { failed_ = true; return; }
        asio::async_read(socket_, asio::buffer(header_), [this](asio::error_code error, size_t) {
          if (error) { failed_ = true; return; }
          std::string_view header(header_.data(), header_.size());
          unsigned length = 0;
          const auto parsed = std::from_chars(header.data() + 4, header.data() + 8, length, 16);
          if ((header.substr(0,4) != "OKAY" && header.substr(0,4) != "FAIL") ||
              parsed.ec != std::errc{} || parsed.ptr != header.data()+8 || length > 8192) {
            failed_ = true; return;
          }
          payload_.resize(length);
          asio::async_read(socket_, asio::buffer(payload_), [this](asio::error_code error, size_t) {
            failed_ = bool(error); done_ = !error;
          });
        });
      });
    });
  }
  bool Poll() { io_.poll(); return done_ || failed_; }
  bool Succeeded() const { return done_; }
  std::string WireHex() const {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (unsigned char c : std::string(header_.data(), header_.size()) + payload_) {
      result += digits[c >> 4]; result += digits[c & 15];
    }
    return result;
  }

 private:
  asio::io_context io_;
  asio::ip::tcp::socket socket_;
  std::string request_, payload_;
  std::array<char,8> header_{};
  bool done_ = false, failed_ = false;
};
}
