// Харнес: визначає все залізо, яке моки лише оголосили, і включає САМУ
// прошивку. Один translation unit — щоб esp32_ws.h з його глобалками існував
// рівно в одному примірнику.
#include "harness.h"

#include <stdexcept>
#include <cstdio>
#include <cstdlib>

// ===== Стан моків =========================================================
namespace hw {
unsigned long clock_ms = 0;
std::vector<BeepEvent> beeps;
std::vector<std::string> serial;
int pinLevel[64];
int pinDirection[64];
int restartCount = 0;
void (*digitalWriteHook)(int, int) = nullptr;
int (*digitalReadHook)(int) = nullptr;

WifiState wifi;
WsState ws;
NfcState nfc_state;
SdState sd;
HttpState http;
OtaState ota;
I2cState i2c;
WifiDriverConfig wifiDriver;
WebState web;
esp_reset_reason_t resetReason = ESP_RST_POWERON;

void advance(unsigned long ms) { clock_ms += ms; }

void fireWifiDisconnect(uint8_t reason) {
  wifi.status = WL_DISCONNECTED;
  if (wifi.eventCb) {
    WiFiEventInfo_t info{};
    info.wifi_sta_disconnected.reason = reason;
    wifi.eventCb(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, info);
  }
}

void queueCard(const uint8_t* uid, uint8_t len) {
  Card c{};
  memcpy(c.uid, uid, len);
  c.len = len;
  nfc_state.cards.push_back(c);
}

std::vector<std::string> sdLines(const char* path) {
  std::vector<std::string> out;
  auto it = sd.files.find(path);
  if (it == sd.files.end()) return out;
  std::string cur;
  for (char c : it->second) {
    if (c == '\n') { out.push_back(cur); cur.clear(); }
    else cur += c;
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}
}  // namespace hw

SerialMock Serial;
EspClass ESP;
WiFiClass WiFi;
TwoWire Wire;
SPIClass SPI;
SDClass SD;
HTTPUpdateClass httpUpdate;

esp_err_t esp_wifi_get_config(wifi_interface_t, wifi_config_t* conf) {
  if (hw::wifiDriver.getFails) return -1;
  *conf = hw::wifiDriver.stored;
  return ESP_OK;
}
esp_err_t esp_wifi_set_config(wifi_interface_t, wifi_config_t* conf) {
  if (hw::wifi.connecting) {
    // Те саме, що друкує драйвер: "sta is connecting, cannot set config".
    // Конфігурація НЕ зберігається — рівно так воно й поводиться.
    hw::wifiDriver.rejectedWhileConnecting++;
    return -1;
  }
  hw::wifiDriver.stored = *conf;
  hw::wifiDriver.setCalls++;
  return ESP_OK;
}

esp_err_t esp_wifi_connect() {
  hw::wifi.connecting = (hw::wifi.status != WL_CONNECTED);
  return ESP_OK;
}

wl_status_t WiFiClass::begin(const char* ssid, const char* pass, int32_t,
                             const uint8_t*, bool tryConnect) {
  hw::wifi.beginCalls++;
  hw::wifi.beginArgs.push_back(
      std::string(ssid ? ssid : "") + "|" + (pass ? pass : ""));
  // begin() робить memset усієї конфігурації станції — разом із
  // failure_retry_cnt, який прошивка могла туди покласти раніше.
  hw::wifiDriver.stored = wifi_config_t{};
  if (tryConnect) hw::wifi.connecting = (hw::wifi.status != WL_CONNECTED);
  return (wl_status_t) hw::wifi.status;
}
esp_reset_reason_t esp_reset_reason() { return hw::resetReason; }

// ===== Зумер ==============================================================
// beep() у прошивці смикає ніжку й чекає, тож подію ловимо на рівні ніжки:
// перехід у активний рівень відкриває сигнал, назад — закриває.
#define BUZZER_GPIO 25
#define SDA_GPIO 21
#define SCL_GPIO 22

static unsigned long beepStartedAt = 0;
static bool beepOn = false;

static void pinWriteWatcher(int pin, int value) {
  if (pin == BUZZER_GPIO) {
    // BUZZER_INVERTED == true, тож LOW вмикає.
    bool on = (value == LOW);
    if (on && !beepOn) { beepOn = true; beepStartedAt = hw::clock_ms; }
    else if (!on && beepOn) {
      beepOn = false;
      hw::beeps.push_back({beepStartedAt, (int) (hw::clock_ms - beepStartedAt)});
    }
    return;
  }
  // Відтворення залиплої шини: дев'ять тактів на SCL відпускають PN532.
  if (pin == SCL_GPIO && value == HIGH && hw::nfc_state.busStuck) {
    if (++hw::nfc_state.sclPulsesSinceStuck >= 9) {
      hw::nfc_state.busStuck = false;
      hw::nfc_state.sclPulsesSinceStuck = 0;
    }
  }
}

static int pinReadWatcher(int pin) {
  if (pin == SDA_GPIO && hw::nfc_state.busStuck) return LOW;
  return -1;   // -1 = нічого не підміняємо
}

// ===== Сама прошивка ======================================================
#include "esp32_ws.h"

// ===== Реалізація інтерфейсу для тестів ===================================
namespace fw {

std::string firmwareVersion() { return FIRMWARE_VERSION; }

std::string nextFirmwareVersion() {
  std::string v = FIRMWARE_VERSION;
  size_t dot = v.rfind('.');
  if (dot == std::string::npos) return v + ".1";
  int last = atoi(v.substr(dot + 1).c_str());
  return v.substr(0, dot + 1) + std::to_string(last + 1);
}

void resetMocks() {
  hw::clock_ms = 0;
  hw::beeps.clear();
  hw::serial.clear();
  hw::restartCount = 0;
  for (int i = 0; i < 64; i++) { hw::pinLevel[i] = LOW; hw::pinDirection[i] = INPUT; }
  hw::digitalWriteHook = pinWriteWatcher;
  hw::digitalReadHook = pinReadWatcher;
  hw::wifi = hw::WifiState{};
  hw::ws = hw::WsState{};
  hw::nfc_state = hw::NfcState{};
  hw::sd = hw::SdState{};
  hw::http = hw::HttpState{};
  hw::ota = hw::OtaState{};
  hw::i2c = hw::I2cState{};
  hw::web = hw::WebState{};
  hw::wifiDriver = hw::WifiDriverConfig{};
  hw::resetReason = ESP_RST_POWERON;
  beepOn = false;
}

void boot() {
  for (int attempt = 0; attempt < 12; attempt++) {
    try {
      setup();
      return;
    } catch (hw::RestartRequested&) {
      // Наступне завантаження — програмний рестарт. RTC-памʼять не чіпаємо.
      hw::resetReason = ESP_RST_SW;
    }
  }
  throw std::runtime_error("boot(): плата рестартує без кінця");
}

void run(unsigned long ms) {
  // Рахуємо ПРОЙДЕНИЙ час, а не абсолютну межу: інакше сам харнес спотикався б
  // на переповненні лічильника, і тест на переповнення перевіряв би харнес.
  unsigned long start = hw::clock_ms;
  while ((unsigned long) (hw::clock_ms - start) < ms) {
    unsigned long before = hw::clock_ms;
    try {
      loop();
    } catch (hw::RestartRequested&) {
      hw::resetReason = ESP_RST_SW;
      try {
        setup();
      } catch (hw::RestartRequested&) {
        // Рестарт просто в setup() — хай наступна ітерація спробує знову.
      }
    }
    if (hw::clock_ms == before) hw::advance(1);   // жодних вічних циклів
  }
}

void wifiUp() {
  hw::wifi.status = WL_CONNECTED;
  hw::wifi.connecting = false;   // асоціація вдалась
}

void wifiDown(uint8_t reason) { hw::fireWifiDisconnect(reason); }

void serverUp() { hw::ws.serverReachable = true; }

void serverDown() { hw::ws.serverReachable = false; }

void serverReply(const char* json, unsigned long afterMs) {
  hw::ws.inbox.push_back({hw::clock_ms + afterMs, json});
}

void tapCard(const char* uidHexColon) {
  uint8_t uid[10] = {0};
  uint8_t len = 0;
  const char* p = uidHexColon;
  while (*p && len < 10) {
    if (*p == ':') { p++; continue; }
    char pair[3] = {p[0], p[1], 0};
    uid[len++] = (uint8_t) strtol(pair, nullptr, 16);
    p += 2;
  }
  hw::queueCard(uid, len);
}

// Один запит до міні-сервера: кладемо його в чергу і крутимо loop(), доки
// handleClient() його не забере. Ніякого TCP тут немає й бути не може.
static std::string doRequest(int method, const char* path,
                             const std::map<std::string, std::string>& args) {
  size_t before = hw::web.responses.size();
  hw::WebRequest req;
  req.method = method;
  req.path = path;
  req.args = args;
  hw::web.pending.push_back(req);

  run(50);

  if (hw::web.responses.size() <= before) return "";
  return hw::web.responses.back().body;
}

std::string httpGet(const char* path) {
  return doRequest(HTTP_GET, path, {});
}

std::string httpPost(const char* path,
                     const std::map<std::string, std::string>& args) {
  return doRequest(HTTP_POST, path, args);
}

int lastHttpCode() {
  return hw::web.responses.empty() ? 0 : hw::web.responses.back().code;
}

std::vector<std::string> log() { return hw::sdLines("/pinokio_log.txt"); }

int logCount(const char* needle) {
  int n = 0;
  for (const auto& line : log())
    if (line.find(needle) != std::string::npos) n++;
  return n;
}

bool logHas(const char* needle) { return logCount(needle) > 0; }

std::string logFind(const char* needle) {
  for (const auto& line : log())
    if (line.find(needle) != std::string::npos) return line;
  return "";
}

std::vector<int> beepPattern() {
  std::vector<int> out;
  for (const auto& b : hw::beeps) out.push_back(b.ms);
  return out;
}

}  // namespace fw

// ===== Фреймворк ==========================================================
namespace tf {

std::vector<Case>& registry() {
  static std::vector<Case> cases;
  return cases;
}

Register::Register(const char* n, void (*f)()) { registry().push_back({n, f}); }

struct Failure { std::string what; };
struct Skipped { std::string why; };

void fail(const char* file, int line, const std::string& what) {
  char buf[64];
  snprintf(buf, sizeof buf, "%s:%d: ", file, line);
  throw Failure{std::string(buf) + what};
}

void skip(const std::string& why) { throw Skipped{why}; }

}  // namespace tf

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--list") {
    for (const auto& c : tf::registry()) printf("%s\n", c.name);
    return 0;
  }
  if (argc < 2) {
    printf("вжиток: fwtest --list | fwtest <назва_тесту>\n");
    return 2;
  }
  for (const auto& c : tf::registry()) {
    if (std::string(argv[1]) != c.name) continue;
    fw::resetMocks();
    try {
      c.fn();
    } catch (tf::Failure& f) {
      printf("%s\n", f.what.c_str());
      return 1;
    } catch (tf::Skipped& s) {
      printf("%s", s.why.c_str());
      return 3;
    } catch (std::exception& e) {
      printf("виняток: %s\n", e.what());
      return 1;
    }
    return 0;
  }
  printf("немає такого тесту: %s\n", argv[1]);
  return 2;
}
