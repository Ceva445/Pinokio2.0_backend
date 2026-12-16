#pragma once
// Мок HTTP. Тест задає код і тіло відповіді, а харнес бачить, у які саме URL
// прошивка стукала — так перевіряється, що важкого .bin не тягнуть даремно.
#include "Arduino.h"
#include "WiFi.h"

#define HTTP_CODE_OK 200

namespace hw {
struct HttpState {
  int code = 200;
  std::string body = "{\"version\":\"1.0.10\"}";
  unsigned long delayMs = 150;
  bool beginFails = false;
  std::vector<std::string> requestedUrls;
};
extern HttpState http;
}  // namespace hw

class HTTPClient {
 public:
  bool begin(WiFiClient&, const String& url) {
    url_ = url.s;
    return !hw::http.beginFails;
  }
  void setConnectTimeout(uint16_t) {}
  void setTimeout(uint16_t) {}
  int GET() {
    hw::http.requestedUrls.push_back(url_);
    hw::advance(hw::http.delayMs);
    return hw::http.code;
  }
  String getString() { return String(hw::http.body); }
  void end() {}

 private:
  std::string url_;
};
