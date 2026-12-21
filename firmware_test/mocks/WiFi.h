#pragma once
// Мок WiFi. Тест сам вирішує, чи є мережа, який рівень сигналу і до якої точки
// доступу плата причеплена, а також чи відкривається TCP до сервера.
#include "Arduino.h"

#define WL_IDLE_STATUS 0
#define WL_NO_SSID_AVAIL 1
#define WL_SCAN_COMPLETED 2
#define WL_CONNECTED 3
#define WL_CONNECT_FAILED 4
#define WL_CONNECTION_LOST 5
#define WL_DISCONNECTED 6

typedef int wl_status_t;
typedef int WiFiEvent_t;
#define ARDUINO_EVENT_WIFI_STA_DISCONNECTED 5

struct WiFiEventInfo_t {
  struct { uint8_t reason; } wifi_sta_disconnected;
};

typedef void (*WiFiEventCb)(WiFiEvent_t, WiFiEventInfo_t);

// Режими радіо. Прошивці потрібен лише WIFI_AP — сервісний режим.
typedef int wifi_mode_t;
#define WIFI_OFF    0
#define WIFI_STA    1
#define WIFI_AP     2
#define WIFI_AP_STA 3

class IPAddress {
 public:
  uint8_t o[4] = {0, 0, 0, 0};
  IPAddress() {}
  IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { o[0]=a; o[1]=b; o[2]=c; o[3]=d; }
  bool operator==(const IPAddress& x) const { return memcmp(o, x.o, 4) == 0; }
  String toString() const {
    char b[20];
    snprintf(b, sizeof b, "%u.%u.%u.%u", o[0], o[1], o[2], o[3]);
    return String(b);
  }
};

namespace hw {
// Стан радіо, яким керує тест.
struct WifiState {
  int status = WL_DISCONNECTED;
  int rssi = -50;
  std::string bssid = "38:FF:36:0E:46:78";
  int channel = 1;
  // Скільки разів прошивка кликала begin() / disconnect(): так тест міряє,
  // чи не смикаємо радіо частіше, ніж домовлено.
  int beginCalls = 0;
  int disconnectCalls = 0;
  std::vector<std::string> beginArgs;    // "ssid|pass" кожної спроби
  bool sleepDisabled = false;
  // Станція в процесі підключення. Поки так, драйвер відхиляє будь-яку зміну
  // конфігурації: "sta is connecting, cannot set config". Саме на цьому 1.0.10
  // втрачала failure_retry_cnt — виставляла його вже після esp_wifi_connect().
  bool connecting = false;
  // DNS: порожньо = збій; інакше адреса, яку віддає hostByName.
  bool dnsOk = true;
  IPAddress dnsAddr{10, 0, 0, 7};
  unsigned long dnsDelayMs = 20;
  // TCP до сервера.
  bool tcpOpen = true;
  unsigned long tcpDelayMs = 30;
  WiFiEventCb eventCb = nullptr;
  // Точка доступу сервісного режиму.
  int mode = WIFI_STA;
  bool apUp = false;
  bool apFails = false;              // тест може відмовити softAP
  std::string apSsid;
  std::string apPass;
};
extern WifiState wifi;

// Подати подію розриву так, як її подав би драйвер.
void fireWifiDisconnect(uint8_t reason);
}  // namespace hw

class WiFiClass {
 public:
  void onEvent(WiFiEventCb cb) { hw::wifi.eventCb = cb; }
  // Сигнатура як у ядра 3.3.11: останній аргумент вирішує, чи підключатися
  // одразу. Саме він дає вставити конфігурацію до старту асоціації.
  wl_status_t begin(const char* ssid, const char* pass, int32_t = 0,
                    const uint8_t* = nullptr, bool tryConnect = true);

  void disconnect(bool wifiOff = false) {
    hw::wifi.disconnectCalls++;
    hw::wifi.connecting = false;   // esp_wifi_disconnect() виводить зі стану
    if (wifiOff) hw::wifi.status = WL_DISCONNECTED;
  }
  bool mode(wifi_mode_t m) { hw::wifi.mode = m; return true; }
  bool softAP(const char* ssid, const char* pass) {
    if (hw::wifi.apFails) return false;
    hw::wifi.apUp = true;
    hw::wifi.apSsid = ssid ? ssid : "";
    hw::wifi.apPass = pass ? pass : "";
    return true;
  }
  IPAddress softAPIP() const {
    return hw::wifi.apUp ? IPAddress(192, 168, 4, 1) : IPAddress();
  }
  void setSleep(bool off) { hw::wifi.sleepDisabled = !off; }

  // Не const: щойно асоціація вдалась, драйвер уже не «connecting», і це
  // природна точка, де мок це помічає — прошивка питає статус постійно.
  int status() {
    if (hw::wifi.status == WL_CONNECTED) hw::wifi.connecting = false;
    return hw::wifi.status;
  }
  int RSSI() const { return hw::wifi.status == WL_CONNECTED ? hw::wifi.rssi : 0; }
  int channel() const { return hw::wifi.status == WL_CONNECTED ? hw::wifi.channel : 0; }
  String BSSIDstr() const {
    return hw::wifi.status == WL_CONNECTED ? String(hw::wifi.bssid) : String("");
  }
  IPAddress localIP() const {
    return hw::wifi.status == WL_CONNECTED ? IPAddress(192, 168, 88, 83) : IPAddress();
  }
  IPAddress gatewayIP() const {
    return hw::wifi.status == WL_CONNECTED ? IPAddress(192, 168, 88, 1) : IPAddress();
  }
  IPAddress dnsIP() const {
    return hw::wifi.status == WL_CONNECTED ? IPAddress(208, 67, 220, 220) : IPAddress();
  }
  String macAddress() const { return String("00:70:07:25:7B:74"); }
  bool hostByName(const char* /*host*/, IPAddress& out) {
    hw::advance(hw::wifi.dnsOk ? hw::wifi.dnsDelayMs : 7000);
    out = hw::wifi.dnsOk ? hw::wifi.dnsAddr : IPAddress(0, 0, 0, 0);
    // Справжній hostByName уміє віддати true з адресою 0.0.0.0 — саме на цьому
    // попередня версія прошивки звинувачувала тунель замість DNS.
    return true;
  }
};
extern WiFiClass WiFi;

class WiFiClient {
 public:
  bool connect(IPAddress, uint16_t, unsigned long timeout) {
    hw::advance(hw::wifi.tcpOpen ? hw::wifi.tcpDelayMs : timeout);
    return hw::wifi.tcpOpen;
  }
  void stop() {}
};
