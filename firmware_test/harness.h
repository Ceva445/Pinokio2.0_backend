#pragma once
// Публічний інтерфейс харнесу: те, чим користуються самі тести.
#include <string>
#include <vector>
#include <cstdint>
#include <map>

#include "mocks/Arduino.h"
#include "mocks/WiFi.h"
#include "mocks/WebSocketsClient.h"
#include "mocks/Adafruit_PN532.h"
#include "mocks/Wire.h"
#include "mocks/SPI.h"
#include "mocks/SD.h"
#include "mocks/WebServer.h"
#include "mocks/HTTPClient.h"
#include "mocks/HTTPUpdate.h"
#include "mocks/esp_wifi.h"
#include "mocks/esp_system.h"

namespace fw {

// --- керування платою ------------------------------------------------------
// Викликає setup(). Якщо прошивка просить рестарт, харнес її перезавантажує
// (як справжня плата) і кличе setup() знову — RTC-памʼять при цьому свідомо
// НЕ чіпається, бо саме так поводиться залізо.
void boot();

// Крутить loop(), поки керований годинник не просунеться на ms. Рестарт
// усередині обробляється так само, як у boot().
void run(unsigned long ms);

// Підсунути картку й дати платі її прочитати (одна ітерація loop() і трохи
// часу на відповідь сервера).
void tapCard(const char* uidHexColon);

// --- стан мереж ------------------------------------------------------------
void wifiUp();
void wifiDown(uint8_t reason);     // reason потрапить у лог як причина розриву
void serverUp();
void serverDown();
void serverReply(const char* json, unsigned long afterMs = 120);

// --- сервісний режим -------------------------------------------------------
// Запит до міні-сервера плати. Повертає тіло відповіді (порожнє, якщо
// сервер не піднятий або нічого не відповів).
std::string httpGet(const char* path);
std::string httpPost(const char* path,
                     const std::map<std::string, std::string>& args = {});
int lastHttpCode();

// --- журнал ----------------------------------------------------------------
std::vector<std::string> log();
int logCount(const char* needle);
bool logHas(const char* needle);
std::string logFind(const char* needle);   // перший рядок із підрядком, або ""

// --- зумер -----------------------------------------------------------------
std::vector<int> beepPattern();            // тривалості всіх сигналів по порядку

void resetMocks();

// Версія прошивки, як її бачить сама прошивка. Тести порівнюють із нею, а не
// з вписаним числом: інакше кожне підняття версії ламало б тести про OTA, бо
// «та сама версія» і «новіша» міняються місцями.
std::string firmwareVersion();
std::string nextFirmwareVersion();   // та сама, але з +1 на останній цифрі

}  // namespace fw

// Глобалки прошивки, які перевіряють тести.
extern bool serviceMode;
extern String serviceCards;
extern bool nfcReady;
extern bool wsConnected;
extern uint8_t nfcBootFailures;
extern unsigned long ackMisses;
extern unsigned long wsDrops;
extern unsigned long wifiDrops;
extern unsigned long wsFailedAttempts;
extern unsigned long wifiDownSince;
extern String lastBssid;

// Функції прошивки, які тести кличуть напряму.
uint16_t cfgPort();
String cfgHost();
String cfgSsid();
String cfgSource();
String wifiReasonName(uint8_t code);
String rssiHistoryLine();
String fetchServerVersion();
void loadConfigFromSD();
void recoverI2cBus();
bool isServiceCard(const String& uid);
String normalizeCardList(const String& raw);
int serviceCardCount();

// --- крихітний тестовий фреймворк ------------------------------------------
namespace tf {
struct Case { const char* name; void (*fn)(); };
std::vector<Case>& registry();
struct Register { Register(const char* n, void (*f)()); };
void fail(const char* file, int line, const std::string& what);
// Пропустити тест, який у цій збірці не має сенсу (напр. переповнення
// millis() поза 32-бітним режимом).
void skip(const std::string& why);
}  // namespace tf

#define TEST(name)                                                   \
  static void name();                                                \
  static tf::Register reg_##name(#name, name);                       \
  static void name()

#define CHECK(cond)                                                  \
  do { if (!(cond)) tf::fail(__FILE__, __LINE__, "CHECK(" #cond ")"); } while (0)

#define CHECK_MSG(cond, msg)                                         \
  do { if (!(cond)) tf::fail(__FILE__, __LINE__, std::string(msg)); } while (0)

#define CHECK_EQ(actual, expected)                                               \
  do {                                                                           \
    auto a_ = (actual); auto e_ = (expected);                                     \
    if (!(a_ == e_))                                                              \
      tf::fail(__FILE__, __LINE__, std::string(#actual) + " = "                   \
               + std::to_string(a_) + ", очікувалось " + std::to_string(e_));     \
  } while (0)

#define CHECK_LOG(needle)                                                        \
  do {                                                                           \
    if (!fw::logHas(needle))                                                      \
      tf::fail(__FILE__, __LINE__, std::string("у лозі немає: ") + (needle));     \
  } while (0)

#define CHECK_NO_LOG(needle)                                                     \
  do {                                                                           \
    if (fw::logHas(needle))                                                       \
      tf::fail(__FILE__, __LINE__, std::string("у лозі зайве: ") + (needle)       \
               + "\n  -> " + fw::logFind(needle));                                \
  } while (0)
