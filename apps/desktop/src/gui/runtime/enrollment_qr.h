#pragma once

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

#include "qrcodegen.h"

namespace crossdesk {

struct EnrollmentQr {
  int width;
  std::vector<uint8_t> pixels;  // One grayscale pixel per module, including quiet zone.
};

inline EnrollmentQr MakeEnrollmentQr(const std::string& device, const std::string& secret) {
  std::string uri = "otpauth://totp/CrossDesk:";
  constexpr char hex[] = "0123456789ABCDEF";
  for (unsigned char c : device) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~') {
      uri += c;
    } else {
      uri += '%';
      uri += hex[c >> 4];
      uri += hex[c & 15];
    }
  }
  uri += "?secret=" + secret + "&issuer=CrossDesk&algorithm=SHA1&digits=6&period=30";
  std::array<uint8_t, qrcodegen_BUFFER_LEN_MAX> work{}, code{};
  if (!qrcodegen_encodeText(uri.c_str(), work.data(), code.data(), qrcodegen_Ecc_MEDIUM,
                            1, qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true))
    throw std::runtime_error("无法生成身份验证器二维码");
  const int size = qrcodegen_getSize(code.data());
  const int width = size + 8;
  EnrollmentQr image{width, std::vector<uint8_t>(width * width, 255)};
  for (int y = 0; y < size; ++y)
    for (int x = 0; x < size; ++x)
      if (qrcodegen_getModule(code.data(), x, y))
        image.pixels[(y + 4) * width + x + 4] = 0;
  return image;
}
}  // namespace crossdesk
