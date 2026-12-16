#pragma once
// Мок OTA. Головне, що з нього потрібно: ЧИ було завантаження взагалі.
#include "Arduino.h"
#include "WiFi.h"
#include "HTTPClient.h"
#include <functional>

// Бібліотека дає змогу дописати свої заголовки через колбек, який кличе перед
// відправкою запиту. Прошивка цим і користується, щоб назвати себе.
using HTTPUpdateRequestCB = std::function<void(HTTPClient*)>;

typedef enum {
  HTTP_UPDATE_FAILED,
  HTTP_UPDATE_NO_UPDATES,
  HTTP_UPDATE_OK
} t_httpUpdate_return;

namespace hw {
struct OtaState {
  t_httpUpdate_return result = HTTP_UPDATE_OK;
  int lastError = 0;
  std::string lastErrorString = "";
  unsigned long downloadMs = 40000;   // мегабайт по кепському каналу
  std::vector<std::string> downloads; // URL кожного завантаження
  std::vector<std::string> sentVersions;
};
extern OtaState ota;
}  // namespace hw

class HTTPUpdateClass {
 public:
  void rebootOnUpdate(bool v) { reboot_ = v; }
  t_httpUpdate_return update(WiFiClient&, const String& url, const String& current,
                             HTTPUpdateRequestCB requestCB = nullptr) {
    if (requestCB) {
      HTTPClient http;
      requestCB(&http);   // заголовки лягають у hw::http.headers
    }
    hw::ota.downloads.push_back(url.s);
    hw::ota.sentVersions.push_back(current.s);
    hw::advance(hw::ota.downloadMs);
    if (hw::ota.result == HTTP_UPDATE_OK && reboot_) {
      hw::restartCount++;
      throw hw::RestartRequested{};
    }
    return hw::ota.result;
  }
  int getLastError() { return hw::ota.lastError; }
  String getLastErrorString() { return String(hw::ota.lastErrorString); }

 private:
  bool reboot_ = false;
};
extern HTTPUpdateClass httpUpdate;
