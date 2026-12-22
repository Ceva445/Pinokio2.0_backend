/*
  ESP32 RFID → FastAPI (Pinokio 2.0)
  ТРАНСПОРТ: WebSocket (постійне зʼєднання) замість HTTP POST.

  Чому швидше:
    - TLS/TCP-хендшейк відбувається ОДИН раз при конекті, а не на кожен скан;
    - кожен RFID — це маленький текстовий фрейм у вже відкритому сокеті → затримка ~RTT;
    - сервер сам тримає інстанс "теплим" (немає cold start).

  Протокол:
    ESP → сервер:  {"rfid":"AA:BB:CC:DD"}
    сервер → ESP:  {"type":"ack","status":"success|error|info|warning","message":"..."}
                   → ESP пікає відповідним тоном (фідбек користувачу).

  ДІАГНОСТИКА РОЗРИВІВ (цей файл — її головне джерело):
    Читачі раз на кілька десятків хвилин втрачають зʼєднання. Сервер бачить
    лише те, що сокет закрився без прощання (код 1006) — і більше нічого. Тому
    плата сама описує КОЖНУ втрату звʼязку на картці SD:
      - причина розриву з боку WiFi (код драйвера, напр. BEACON_TIMEOUT),
      - повний контекст: мережа, точка доступу (BSSID), канал, адреси, хост
        сервера, порт і шлях, джерело конфігурації,
      - рівень сигналу за останню хвилину, щоб було видно, чи він просідав,
      - тест після події: DNS і відкриття TCP до сервера,
      - висновок, який шар упав: радіо / мережа / шлях до сервера.
    Вранці досить прочитати файл із картки — відтворювати подію не треба.

  Потрібна бібліотека: "WebSockets" by Markus Sattler (Links2004/arduinoWebSockets).
*/

#include <WiFi.h>
// Потрібен лише для того, щоб звеліти драйверу повторювати асоціацію більше
// одного разу — Arduino цього налаштування не виставляє.
#include <esp_wifi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include <WebSocketsClient.h>
#include <Wire.h>
#include <Adafruit_PN532.h>
#include <SPI.h>
#include <SD.h>
#include <time.h>        // годинник NTP для міток часу в лозі
#include <esp_system.h>  // esp_reset_reason() — причина останнього рестарту

// ===== WiFi =====
const char* WIFI_SSID = "Pinokio2";
const char* WIFI_PASS = "13243546";
const char* DEVICE_ID = "E-2";

// ===== Сервер (WebSocket) =====
// Підключення через публічний домен по wss:// (TLS). Один TLS-хендшейк на конект,
// далі кожен скан — маленький фрейм у відкритому сокеті.
//
// Домен лишається тут як ЗАПАСНИЙ варіант і це свідомо: прошивка їде на
// плати по OTA, а на їхніх SD-картках майже певно є лише DEVICE_ID= (тільки
// він мусив різнитися між платами — хост був зашитий у 1.0.7). Порожнє
// значення означало б, що після OTA кожен читач нікуди не підключиться.
// Карта й далі перекриває це значення (стенд ходить на pinokio-test).
const char*   SERVER_HOST = "pinokio.piatek-magazyn.com";  // SD перекриває (SERVER_HOST=)
const uint16_t SERVER_PORT = 443;   // wss:// за замовчуванням; SD може перекрити (SERVER_PORT=)
const bool    WS_USE_TLS   = true;  // true → beginSSL (wss://)

// ===== OTA (лишається по HTTP — не критично до затримки) =====
// Ця версія має ЗБІГАТИСЯ з тим, що адмін вписав при заливці прошивки.
#define FIRMWARE_VERSION "1.0.12"
const char* OTA_DOWNLOAD_PATH = "/api/firmware/download";
// Плата називає себе в кожному запиті про оновлення. Без цього сервер не може
// роздавати версію вибірково: запити приходять через тунель, тож у журналі
// видно лише docker-шлюз, однаковий для всіх читачів. Відповідь залежить від
// цього заголовка — кому не призначено, той дістає version: null і нічого не
// качає.
const char* OTA_DEVICE_HEADER = "X-Device-Id";
// Дешевий ендпоінт: віддає саме {"version":"1.0.10"}, кілька десятків байтів.
const char* OTA_VERSION_PATH  = "/api/firmware/version";

unsigned long lastOtaCheck = 0;
bool otaFirstCheckDone = false;
const unsigned long OTA_CHECK_INTERVAL = 30UL * 60UL * 1000UL; // 30 хв
// Перша перевірка — аж через 5 хвилин, а не в setup(). Три з чотирьох панік
// E-2 від 14.12 випали при uptime 6–96 с, тобто саме на перевірці при старті:
// плата піднімала другий контекст TLS, поки перший ще не встояв.
const unsigned long OTA_FIRST_CHECK_MS = 5UL * 60UL * 1000UL;
const uint16_t OTA_HTTP_TIMEOUT_MS = 5000;
// Поріг вільної памʼяті. При живому WSS лишається близько 137 кБ, тож 90 кБ не
// заважають нормальній роботі, зате відтинають спробу оновлення тоді, коли
// другий контекст TLS просто немає з чого збудувати.
const uint32_t OTA_MIN_FREE_HEAP = 90000;

// OTA приводить плату до тієї версії, що лежить на сервері — у БУДЬ-ЯКИЙ бік,
// бо порівняння йде на збіг, а не на "новіша". Для тестового білда, залитого
// по USB, це означає відкат через кілька секунд після старту.
// Свідомо не #define: макрос з таким іменем конфліктує в збірці Arduino.
//
// ЛИШАЄТЬСЯ УВІМКНЕНИМ, І ЦЕ ВАЖЛИВО. Читачі стоять на версії з робочим OTA,
// тож наступна дійде до них без USB. Якби колись залити на сервер bin, зібраний
// із false, усі плати втратили б OTA назавжди — кожне наступне оновлення лише
// кабелем, по черзі до кожної. Паніки лікуються тим, ЯК ми перевіряємо
// (див. checkForOTA), а не вимкненням самої перевірки.
const bool OTA_ENABLED = true;

// ===== Діагностика звʼязку =====
// Відповідь, повільніша за цей поріг, потрапляє на SD: зростаючі затримки
// просто перед розривом скажуть більше, ніж сам розрив.
const unsigned long ACK_SLOW_MS = 1000;

// Рядок стану: рівень сигналу, час роботи, лічильники розривів.
const unsigned long STATUS_INTERVAL_MS = 60000;

// Рівень сигналу заміряємо раз на кілька секунд. При розриві лог дістає цілу
// останню хвилину — одразу видно, чи сигнал просідав, чи урвався на повній силі.
const unsigned long RSSI_SAMPLE_MS = 5000;
const uint8_t RSSI_HISTORY_LEN = 12;      // 12 x 5 с = остання хвилина

// Тест після розриву: скільки чекаємо на DNS і на відкриття TCP до сервера.
const unsigned long DIAG_TCP_TIMEOUT_MS = 3000;

// Коли звʼязок лежить довше, бібліотека пробує підключитись кожні 3 с. Без
// цього обмеження кожна невдала спроба — окремий рядок, і картка заповнюється
// за чверть години.
const unsigned long DIAG_REPEAT_MS = 30000;

// ===== Лог на картку SD =====
// Монітор порту показує лише те, що діялось при підключеному кабелі. Файл на SD
// переживає ніч і рестарт плати — вранці видно, що сталося о 3:17.
const bool SD_LOG_ENABLED = true;
const char* SD_LOG_PATH = "/pinokio_log.txt";

// Попередній файл після ротації. Два покоління — і картка не росте без краю,
// і вчорашній день лишається під рукою.
const char* SD_LOG_PREV_PATH = "/pinokio_log.1.txt";
const uint32_t SD_LOG_MAX_BYTES = 2UL * 1024UL * 1024UL;

// Рядки лягають на картку пачками, а не поштучно. Кожен open+append+close —
// синхронна транзакція до SD, під час якої loop() стоїть: картка має право
// задуматись на сотні мілісекунд, а зношена — на секунди. Поки вона думає,
// плата не читає сокет і не відповідає на ping — а бібліотека за це рве звʼязок.
// Ціна буфера: при зникненні живлення гинуть останні кілька секунд логу. Тому
// важливі місця (рестарт, вхід в OTA) скидають буфер примусово.
const unsigned long SD_FLUSH_MS = 5000;
const size_t SD_BUFFER_LIMIT = 900;


// ===== SD =====
#define SD_CS 5

String sd_WIFI_SSID;
String sd_WIFI_PASS;
String sd_DEVICE_ID;
String sd_SERVER_HOST;
String sd_SERVER_PORT;
bool configLoaded = false;

// ===== RFID (PN532) =====
#define SDA_PIN 21
#define SCL_PIN 22
Adafruit_PN532 nfc(SDA_PIN, SCL_PIN);

// Чи озвався читач. Без нього плата не виконує своєї роботи взагалі: усе
// запаяно в одну друковану плату, тож відійти там нема чому — мовчання PN532
// означає або залиплу шину, або несправність. Перше лікується рестартом, тому
// рестартуємо, але з лічильником: вічний цикл завантажень гірший за мертвий
// читач, бо плата не доживає навіть до першої перевірки OTA (та аж на пʼятій
// хвилині) — і єдиним шляхом лишається похід із кабелем.
bool nfcReady = false;
const unsigned long NFC_RETRY_MS = 60UL * 1000UL;
unsigned long lastNfcRetryAt = 0;
const uint8_t NFC_MAX_RESTARTS = 3;
// Лічильник мусить пережити ESP.restart(), але не зникнення живлення: після
// того, як плату віднесли в сервіс і ввімкнули наново, рахунок має початись з
// нуля. Саме це дає RTC_NOINIT_ATTR — секція, якої не чіпає ні завантажувач,
// ні програмний рестарт. Ціна: при першому ввімкненні там лежить сміття, тож
// значення треба перевіряти (див. setup).
RTC_NOINIT_ATTR uint8_t nfcBootFailures;

// ===== Buzzer =====
#define BUZZER_PIN 25
#define BUZZER_INVERTED true

// Сигнал звучить ПІСЛЯ відповіді сервера: тільки тоді відомо, що саме сталося.
// Звичайний скан — короткий тон, невідома картка — помітно довший.
#define BEEP_OK_MS       300
#define BEEP_UNKNOWN_MS  1000
// Якщо відповідь не прийшла (немає мережі або сервера) — усе одно пікаємо
// коротко, щоб людина не гадала, чи картку взагалі прочитано.
#define ACK_TIMEOUT_MS   2500
// Прикладання, яке нікуди не поїхало, бо сокет лежить: три швидкі піки.
// Навмисне не схоже на звичайне «прийнято» — інакше людина йде з думкою, що
// видачу записано, а в базі її немає.
#define BEEP_LOST_MS     120
#define BEEP_LOST_COUNT  3

// ===== WebSocket =====
WebSocketsClient webSocket;
bool wsConnected = false;
// Чи сокет хоч раз стояв від часу старту плати. Без цього прапорця перший у
// житті конект описувався як «WS WROCIL po 0s niedostepnosci», бо wsDownSince
// ставиться вже в setupWebSocket() — щоб невдалі спроби мали від чого рахувати.
// Через це рядок «WS POLACZONY» з повним контекстом мережі не траплявся в лозі
// ЖОДНОГО разу (перевірено на чотирьох добах журналу E-3), хоч саме він мав
// бути першим орієнтиром після старту: мережа, точка доступу, адреси, ціль.
bool wsEverConnected = false;

// Анти-дубль
String lastUID = "";
unsigned long lastSend = 0;
const unsigned long SEND_DELAY = 1000;

// Останній скан чекає на вердикт сервера.
bool awaitingAck = false;
unsigned long ackDeadline = 0;
unsigned long scanSentAt = 0;   // для заміру, скільки йшла відповідь
// Пікає loop(), а не WS-колбек: beep() блокує на delay(), а тримати сокет
// заблокованим цілу секунду не можна.
int pendingBeepMs = 0;
uint8_t pendingBeepCount = 1;   // скільки разів пікнути: патерн розрізняє події

// Повторне підключення WiFi. Двадцять секунд, а не пʼять: WIFI_ALL_CHANNEL_SCAN
// триває 2–3 с, а failure_retry_cnt застосовується аж із наступної спроби
// асоціації. При короткому інтервалі ми вбивали спробу на півдорозі, і драйвер
// ніколи не встигав скористатися дозволеними йому пʼятьма — тобто попередній
// фікс сам собі заважав працювати.
unsigned long lastWifiCheck = 0;
const unsigned long WIFI_RECONNECT_INTERVAL = 20000;

// Драйвер WiFi уміє заклинити намертво:
//   "wifi:Association refused too many times, max allowed 1"
// Точка доступу відмовляє в асоціації, драйвер робить РІВНО одну спробу і лишає
// радіо в стані, з якого сам WiFi.begin() уже не виходить — плата не вертається
// в мережу аж до висмикування живлення. Тому після хвилини без мережі
// перезавантажуємось самі: це єдине, що цей стан лікує, а коштує кілька секунд
// запуску. Перед рестартом — довгий сигнал, щоб обслуга в цеху знала, що саме
// сталося з читачем.
unsigned long wifiDownSince = 0;                 // відколи немає мережі (0 = є)
const unsigned long WIFI_RESTART_AFTER = 60UL * 1000UL;  // хвилина -> рестарт плати
const uint16_t WIFI_RESTART_BEEP_MS = 1500;
const uint8_t WIFI_ASSOC_RETRIES = 5;    // замість драйверного "max allowed 1"
// Скільки чекаємо на мережу в setup(). Після цього йдемо далі БЕЗ неї — лічильник
// хвилини однаково тікає від старту плати, тож рестарт прийде вчасно.
const unsigned long SETUP_WIFI_TIMEOUT = 20UL * 1000UL;

// ===== Стан діагностики =====
// Розділені лічильники відповідають на єдине питання, яке тут щось означає:
// чи впала мережа WiFi (тоді винні роутер або рівень сигналу), чи сокет
// закрився при живій мережі (тоді шлях до сервера або сам сервер).
unsigned long wsConnectedAt = 0;
unsigned long wsDrops = 0;
unsigned long wifiDrops = 0;
bool wifiWasUp = true;
unsigned long lastStatusAt = 0;
bool sdReady = false;

// Лог на картку: буфер, час останнього скидання, заміри тривалості запису.
String logBuffer;
unsigned long lastLogFlushAt = 0;
unsigned long sdWriteLastMs = 0;
unsigned long sdWriteMaxMs = 0;       // найдовший запис від останнього рядка стану
uint32_t logSizeBytes = 0;

// Найдовший оберт loop() від останнього рядка стану. Будь-що понад кілька
// секунд означає, що плата в цей час не обслуговувала сокет.
unsigned long loopMaxMs = 0;
unsigned long lastLoopAt = 0;

unsigned long lastAckAt = 0;        // коли сервер востаннє хоч щось відповів
unsigned long ackMisses = 0;        // скільки разів відповідь не прийшла взагалі
unsigned long wsFailedAttempts = 0; // невдалі спроби підключення (не розриви)
unsigned long wsDownSince = 0;      // відколи лежить сокет
unsigned long lastAttemptLogAt = 0; // обмежувач рядків при довгій аварії

// Рівень сигналу за останню хвилину.
int8_t rssiHistory[RSSI_HISTORY_LEN];
uint8_t rssiIndex = 0;
bool rssiFull = false;
unsigned long lastRssiSampleAt = 0;

// Точка доступу, до якої ми причеплені. Зміна BSSID при тій самій назві мережі
// — це роумінг між антенами: у цеху типова причина розривів, а з боку сервера
// нерозпізнавана.
String lastBssid = "";

// Події WiFi приходять з іншого потоку, ніж loop(). Запис на картку SD із
// колбека — це спільний доступ до SPI, тому тут лише відкладаємо номер причини,
// а рядок до логу складає loop().
volatile bool wifiEventToLog = false;
volatile uint8_t wifiDisconnectReason = 0;

// Розрив сокета бібліотека теж повідомляє зі свого контексту, а тест звʼязку
// (DNS + TCP) блокує на кілька секунд. Відкладаємо його до loop().
volatile bool diagPending = false;
String diagReason = "";

// Назви подій WiFi з ядра Arduino-ESP32 3.x (тут зібрано на 3.3.11). У ядрі 1.x
// вони звались SYSTEM_EVENT_STA_DISCONNECTED і info.disconnected — якби хтось
// повернувся на таке старе ядро, ці два рядки треба підмінити.
// Свідомо без #if defined(...): це константи перелічення, а не макроси, тож
// препроцесор їх не бачить і умова завжди вибрала б хибну гілку.
#define PINOKIO_EV_WIFI_OFF ARDUINO_EVENT_WIFI_STA_DISCONNECTED
#define PINOKIO_REASON(info) ((info).wifi_sta_disconnected.reason)

// Прототипи: setup() і loop() кличуть функції, визначені нижче, а цей файл не є
// скетчем .ino, тож Arduino не допише їх саме.
void checkForOTA();
String fetchServerVersion();
void setAssocRetryCount();
void startWifiConnect();
void beep(int duration);
bool initNfc();
void recoverI2cBus();
String serverOrigin();
void logLine(const String& text);
void flushLog(bool force);
void rotateLog();
String networkContext();
String rssiHistoryLine();
void diagnoseLink(const String& reason);


// =======================
// КОНФІГУРАЦІЯ (перекриття з SD або вшиті значення)
// =======================
String cfgDeviceId() {
  return (configLoaded && sd_DEVICE_ID.length()) ? sd_DEVICE_ID : String(DEVICE_ID);
}
String cfgHost() {
  return (configLoaded && sd_SERVER_HOST.length()) ? sd_SERVER_HOST : String(SERVER_HOST);
}
uint16_t cfgPort() {
  if (configLoaded && sd_SERVER_PORT.length()) {
    long port = sd_SERVER_PORT.toInt();
    // toInt() на сміттєвому рядку вертає 0, і плата стукала б у порт 0. Краще
    // вшите значення, ніж свідомо неможливий конект.
    if (port > 0 && port <= 65535) return (uint16_t) port;
  }
  return SERVER_PORT;
}
String cfgSsid() {
  return (configLoaded && sd_WIFI_SSID.length()) ? sd_WIFI_SSID : String(WIFI_SSID);
}
String cfgPass() {
  return (configLoaded && sd_WIFI_PASS.length()) ? sd_WIFI_PASS : String(WIFI_PASS);
}
// Які налаштування прийшли з картки, а які з вшитих. Найчастіша тиха аварія в
// полі — стара картка з іншим SSID або іншим хостом: тоді плата підключається
// «не туди», і в журналі сервера її просто немає.
String cfgSource() {
  if (!configLoaded) return "wbudowane (brak config.txt na SD)";
  String src = "SD:";
  if (sd_WIFI_SSID.length())   src += " SSID";
  if (sd_WIFI_PASS.length())   src += " PASS";
  if (sd_DEVICE_ID.length())   src += " DEVICE_ID";
  if (sd_SERVER_HOST.length()) src += " HOST";
  if (sd_SERVER_PORT.length()) src += " PORT";
  if (src == "SD:") src += " (plik pusty)";
  return src;
}

// =======================
// ЧИТАННЯ КОНФІГУРАЦІЇ З КАРТКИ SD
// =======================
void loadConfigFromSD() {
  if (!SD.begin(SD_CS)) {
    Serial.println("SD not found → defaults");
    return;
  }
  sdReady = true;

  File file = SD.open("/config.txt");
  if (!file) {
    Serial.println("config.txt not found → defaults");
    return;
  }

  Serial.println("Reading config.txt");

  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();

    if (line.startsWith("WIFI_SSID="))
      sd_WIFI_SSID = line.substring(10);

    else if (line.startsWith("WIFI_PASS="))
      sd_WIFI_PASS = line.substring(10);

    else if (line.startsWith("DEVICE_ID="))
      sd_DEVICE_ID = line.substring(10);

    else if (line.startsWith("SERVER_HOST="))
      sd_SERVER_HOST = line.substring(12);

    else if (line.startsWith("SERVER_PORT="))
      sd_SERVER_PORT = line.substring(12);
  }

  file.close();
  configLoaded = true;

  Serial.println("Config loaded from SD");
}

// =======================
// ЛОГ: монітор порту + картка SD
// =======================
// Час з NTP, щоб рядки можна було звірити з журналом сервера. Поки годинник не
// прийшов (перші секунди після старту), лишається сам час роботи плати.
String timestamp() {
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm t;
    localtime_r(&now, &t);
    char buf[20];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &t);
    return String(buf);
  }
  return "+" + String(millis() / 1000) + "s";
}

// Лог виріс понад межу — відсуваємо його в друге покоління. Попереднє гине:
// на складі важливі останні дні, а не вся історія плати.
void rotateLog() {
  SD.remove(SD_LOG_PREV_PATH);
  if (SD.rename(SD_LOG_PATH, SD_LOG_PREV_PATH)) {
    logSizeBytes = 0;
    Serial.println("LOG: rotacja pliku");
  }
}

// Скидає буфер на картку. force — коли далі буде рестарт або довга операція і
// втрачати рядки не можна. Заміряє, скільки тривав сам запис: саме цей час
// потім видно в рядку стану й у телеметрії.
void flushLog(bool force) {
  if (!SD_LOG_ENABLED || !sdReady || logBuffer.length() == 0) return;
  if (!force && logBuffer.length() < SD_BUFFER_LIMIT
      && millis() - lastLogFlushAt < SD_FLUSH_MS) {
    return;
  }

  lastLogFlushAt = millis();
  unsigned long began = millis();
  File f = SD.open(SD_LOG_PATH, FILE_APPEND);
  if (!f) {
    // Картки немає або вона відмовила: буфер викидаємо, інакше він ростиме
    // доти, доки не зʼїсть усю купу.
    logBuffer = "";
    return;
  }
  f.print(logBuffer);
  logSizeBytes = f.size();
  f.close();

  sdWriteLastMs = millis() - began;
  if (sdWriteLastMs > sdWriteMaxMs) sdWriteMaxMs = sdWriteLastMs;
  logBuffer = "";

  if (logSizeBytes > SD_LOG_MAX_BYTES) rotateLog();
}

void logLine(const String& text) {
  String line = timestamp() + " " + text;
  Serial.println(line);

  if (!SD_LOG_ENABLED || !sdReady) return;

  logBuffer += line;
  logBuffer += "\n";
  flushLog(false);
}

// Причина останнього рестарту. Якщо плата вночі гасне сама, саме тут видно
// чому: brownout — слабкий блок живлення, panic/WDT — помилка прошивки.
const char* resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "wlaczenie zasilania";
    case ESP_RST_SW:       return "restart programowy (np. po OTA)";
    case ESP_RST_PANIC:    return "panic / wyjatek";
    case ESP_RST_INT_WDT:  return "watchdog przerwan";
    case ESP_RST_TASK_WDT: return "watchdog zadania";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "BROWNOUT - spadek napiecia";
    case ESP_RST_DEEPSLEEP:return "wybudzenie z deep sleep";
    case ESP_RST_EXT:      return "reset zewnetrzny";
    default:               return "nieznany";
  }
}

// Причина розриву, яку подав драйвер WiFi. Це найважливіше число в усій
// діагностиці: воно вирішує, чи це ми втратили точку доступу, чи точка доступу
// викинула нас сама.
// Номери сталі (802.11 + діапазон 200+ від Espressif), тому switch по числу
// стійкіший до перейменувань у наступних версіях ядра.
String wifiReasonName(uint8_t code) {
  const char* name;
  switch (code) {
    case 1:   name = "nieokreslony"; break;
    case 2:   name = "wygasla autoryzacja"; break;
    case 3:   name = "AP wylogowal (deauth)"; break;
    case 4:   name = "wygaslo powiazanie (brak ruchu do AP)"; break;
    case 5:   name = "AP ma za duzo klientow"; break;
    case 6:   name = "ramka od niezautoryzowanego"; break;
    case 7:   name = "ramka od niepowiazanego"; break;
    case 8:   name = "AP rozwiazal powiazanie (disassoc)"; break;
    case 9:   name = "niezautoryzowany przy powiazaniu"; break;
    case 14:  name = "blad MIC (szyfrowanie)"; break;
    case 15:  name = "timeout 4-way handshake (zle haslo albo slaby sygnal)"; break;
    case 16:  name = "timeout odnowienia klucza grupowego"; break;
    case 23:  name = "odrzucenie przez 802.1X"; break;
    case 24:  name = "odrzucony zestaw szyfrow"; break;
    case 200: name = "BEACON TIMEOUT - przestalismy slyszec AP"; break;
    case 201: name = "NIE ZNALEZIONO AP (poza zasiegiem / wylaczony)"; break;
    case 202: name = "AUTH FAIL - odrzucone haslo"; break;
    case 203: name = "ASSOC FAIL - AP odmowil powiazania"; break;
    case 204: name = "HANDSHAKE TIMEOUT"; break;
    case 205: name = "nieudane polaczenie"; break;
    case 206: name = "AP zrestartowal licznik TSF"; break;
    case 207: name = "ROAMING - przejscie na inny AP"; break;
    default:  name = "inny"; break;
  }
  return String(code) + " (" + name + ")";
}

// Подія з потоку WiFi. Лише відкладаємо номер — запис на SD робить loop().
void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == PINOKIO_EV_WIFI_OFF) {
    wifiDisconnectReason = PINOKIO_REASON(info);
    wifiEventToLog = true;
  }
}

// Повний опис того, ЧИМ і ДЕ плата була підключена в мить події.
// Пароль свідомо лише довжиною: картка SD їде в цех і вертається через руки
// кількох людей, а пароль до мережі в текстовому файлі — готовий витік. Довжини
// досить, щоб зловити найчастішу помилку — порожній чи обрізаний пароль.
String networkContext() {
  String s;
  s += "SSID '" + cfgSsid() + "'";
  s += " haslo " + String(cfgPass().length()) + " znakow";
  s += " | zrodlo konfiguracji: " + cfgSource();
  s += " | AP " + (WiFi.BSSIDstr().length() ? WiFi.BSSIDstr() : String("brak"));
  s += " kanal " + String(WiFi.channel());
  s += " | RSSI " + String(WiFi.RSSI()) + " dBm";
  s += " | IP " + WiFi.localIP().toString();
  s += " brama " + WiFi.gatewayIP().toString();
  s += " DNS " + WiFi.dnsIP().toString();
  s += " | MAC " + WiFi.macAddress();
  s += " | cel " + String(WS_USE_TLS ? "wss" : "ws") + "://" + cfgHost()
       + ":" + String(cfgPort()) + "/ws/device/" + cfgDeviceId();
  s += " | wolna pamiec " + String(ESP.getFreeHeap()) + " B";
  return s;
}

// Рівень сигналу за останню хвилину, від найстарішого заміру. Просідання в
// останні секунди перед розривом означає проблему з покриттям; рівна лінія при
// сильному сигналі означає, що радіо було здорове, а впало щось далі.
String rssiHistoryLine() {
  if (!rssiFull && rssiIndex == 0) return "brak probek";
  String s;
  uint8_t count = rssiFull ? RSSI_HISTORY_LEN : rssiIndex;
  for (uint8_t i = 0; i < count; i++) {
    uint8_t idx = rssiFull ? (rssiIndex + i) % RSSI_HISTORY_LEN : i;
    s += String(rssiHistory[idx]);
    if (i + 1 < count) s += " ";
  }
  return s + " dBm (co " + String(RSSI_SAMPLE_MS / 1000) + "s, najstarsza pierwsza)";
}

// Тест звʼязку після події. Блокує до кількох секунд, тому кличеться з loop() і
// тільки після розриву: сокет уже закритий, затримувати нічого, а бібліотека
// однаково вертається до підключення через 3 с.
void diagnoseLink(const String& reason) {
  logLine("DIAG (" + reason + ") " + networkContext());
  logLine("DIAG zasieg: " + rssiHistoryLine());

  if (WiFi.status() != WL_CONNECTED) {
    logLine("DIAG wniosek: padla SIEC WIFI - szukaj przy punkcie dostepowym,"
            " zasiegu albo zasilaniu plytki (serwer i tunel sa tu bez winy)");
    return;
  }

  String host = cfgHost();
  if (host.length() == 0) {
    logLine("DIAG wniosek: brak SERVER_HOST - dopisz 'SERVER_HOST=...' do /config.txt na SD");
    return;
  }

  IPAddress addr;
  unsigned long t0 = millis();
  bool dnsOk = WiFi.hostByName(host.c_str(), addr);
  // hostByName уміє повернути true і вписати 0.0.0.0. Попередня версія йшла
  // тоді далі, стукала в порт 0.0.0.0:443 і звинувачувала тунель: шість
  // вердиктів «порт недосяжний» у логах E-1 і E-2 насправді були впалим DNS.
  if (dnsOk && addr == IPAddress(0, 0, 0, 0)) dnsOk = false;
  logLine("DIAG DNS " + host + " -> " + (dnsOk ? addr.toString() : String("BLAD"))
          + " w " + String(millis() - t0) + " ms");

  if (!dnsOk) {
    logLine("DIAG wniosek: WiFi zyje, ale nazwa serwera sie nie rozwiazuje -"
            " padl DNS albo wyjscie do internetu po stronie routera");
    return;
  }

  WiFiClient test;
  t0 = millis();
  // Саме відкриття TCP, без TLS: питання про шлях до сервера, а не про
  // сертифікат. Відповідь «відкрито» означає, що транспортний шар живий.
  bool tcpOk = test.connect(addr, cfgPort(), DIAG_TCP_TIMEOUT_MS);
  logLine("DIAG TCP " + addr.toString() + ":" + String(cfgPort()) + " -> "
          + (tcpOk ? "OTWARTE" : "ZAMKNIETE/TIMEOUT")
          + " w " + String(millis() - t0) + " ms");
  test.stop();

  if (!tcpOk) {
    logLine("DIAG wniosek: WiFi i DNS dzialaja, ale port serwera jest nieosiagalny -"
            " padl tunel/proxy albo sam serwer");
    return;
  }

  logLine("DIAG wniosek: cale lacze zdrowe (WiFi OK, DNS OK, TCP OK) -"
          " gniazdo zamknal zdalny koniec: posrednik (tunel) albo serwer."
          " Po stronie plytki nie ma tu nic do naprawiania");
}

// ===== Порятунок WiFi =====
// Драйвер типово робить одну спробу асоціації і здається («max allowed 1»).
// failure_retry_cnt велить йому повторювати; працює лише зі скануванням усіх
// каналів, тому scan_method ставимо тим самим рухом.
//
// Кликати ЛИШЕ тоді, коли станція не підключається — інакше драйвер відмовить
// («sta is connecting, cannot set config») і лічильник лишиться нулем. Правильне
// місце одне: між записом конфігурації та стартом підключення, див.
// startWifiConnect().
void setAssocRetryCount() {
  wifi_config_t conf;
  if (esp_wifi_get_config(WIFI_IF_STA, &conf) != ESP_OK) return;
  conf.sta.failure_retry_cnt = WIFI_ASSOC_RETRIES;
  conf.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  esp_wifi_set_config(WIFI_IF_STA, &conf);
}

void startWifiConnect() {
  // Порядок тут критичний, і помилка в ньому коштувала цілої версії. У 1.0.10
  // лічильник спроб виставлявся ПІСЛЯ WiFi.begin() — і не виставлявся ніколи:
  //   E (986)  wifi:sta is connecting, cannot set config
  //   E (1408) wifi:Association refused too many times, max allowed 1
  // Бо begin() робить memset усієї конфігурації станції (разом із
  // failure_retry_cnt) і одразу кличе esp_wifi_connect(); поки станція
  // підключається, драйвер відхиляє будь-яку зміну конфігурації.
  //
  // Тому: записуємо конфігурацію БЕЗ підключення (останній аргумент
  // tryConnect = false), тоді вставляємо лічильник спроб, і аж тоді
  // підключаємось самі.
  WiFi.begin(cfgSsid().c_str(), cfgPass().c_str(), 0, nullptr, false);
  WiFi.setSleep(false);  // без modem sleep: менша затримка радіо
  setAssocRetryCount();
  esp_wifi_connect();
}

// ===== Нагляд за WiFi =====
void checkWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasUp) {
      wifiWasUp = true;
      logLine("WiFi WROCILO | " + networkContext());
    }
    wifiDownSince = 0;
    // Роумінг: та сама мережа, інша антена. З боку сервера це звичайний
    // розрив без причини, а тут видно, що плата перескочила на іншу точку.
    String bssid = WiFi.BSSIDstr();
    if (bssid.length() && bssid != lastBssid) {
      if (lastBssid.length()) {
        logLine("WiFi ZMIANA AP (roaming) " + lastBssid + " -> " + bssid
                + " | kanal " + String(WiFi.channel())
                + " | RSSI " + String(WiFi.RSSI()) + " dBm");
      }
      lastBssid = bssid;
    }
    return;
  }

  if (wifiWasUp) {
    wifiWasUp = false;
    wifiDrops++;
    // Причина вже в цьому рядку, тож окремий запис про подію був би дублем.
    wifiEventToLog = false;
    logLine("WiFi PADLO | powod " + wifiReasonName(wifiDisconnectReason)
            + " | zerwan WiFi=" + String(wifiDrops) + " WS=" + String(wsDrops));
    diagReason = "po utracie WiFi";
    diagPending = true;
  }

  unsigned long now = millis();
  // Також тоді, коли setup() вийшов без мережі: wifiWasUp уже був хибним, тож
  // гілка вище лічильника не виставила.
  if (!wifiDownSince) wifiDownSince = now;
  unsigned long downFor = now - wifiDownSince;

  // Хвилина без мережі. Програмний рестарт робить те саме, що висмикування
  // живлення, тільки без походу в цех — і лишає по собі рядок у лозі, тож
  // вранці видно, що плата рятувала себе сама. Довгий сигнал іде ПЕРЕД
  // рестартом, інакше його б ніхто не почув.
  if (downFor > WIFI_RESTART_AFTER) {
    logLine("WiFi RESTART PLYTKI po " + String(downFor / 1000)
            + "s bez sieci | powod ostatniego rozlaczenia "
            + wifiReasonName(wifiDisconnectReason));
    beep(WIFI_RESTART_BEEP_MS);
    flushLog(true);  // хай останній рядок устигне лягти на картку
    ESP.restart();
  }

  if (now - lastWifiCheck < WIFI_RECONNECT_INTERVAL) return;
  lastWifiCheck = now;

  WiFi.disconnect();
  startWifiConnect();
}

// ===== Зумер =====
void beep(int duration) {
  digitalWrite(BUZZER_PIN, BUZZER_INVERTED ? LOW : HIGH);
  delay(duration);
  digitalWrite(BUZZER_PIN, BUZZER_INVERTED ? HIGH : LOW);
}

// ===== Читач RFID =====
// Відновлення шини I2C. Найімовірніша причина мовчання запаяного PN532: плата
// перезавантажилась посеред транзакції, читач лишився в середині передачі байта
// і тримає SDA притиснутою до землі. Шина виглядає зайнятою, читач — мертвим,
// а наступний рестарт відтворює той самий стан: цикл сам себе годує.
// Девʼять тактів на SCL дають веденому дотягнути байт до кінця, після чого STOP
// повертає шину у спокій. Робиться ПЕРЕД тим, як визнати читача несправним.
void recoverI2cBus() {
  Wire.end();
  pinMode(SDA_PIN, INPUT_PULLUP);
  pinMode(SCL_PIN, OUTPUT);
  for (uint8_t i = 0; i < 9 && digitalRead(SDA_PIN) == LOW; i++) {
    digitalWrite(SCL_PIN, LOW);
    delayMicroseconds(5);
    digitalWrite(SCL_PIN, HIGH);
    delayMicroseconds(5);
  }
  // STOP: SDA з низького у високий, поки SCL тримається високим.
  pinMode(SDA_PIN, OUTPUT);
  digitalWrite(SDA_PIN, LOW);
  delayMicroseconds(5);
  digitalWrite(SCL_PIN, HIGH);
  delayMicroseconds(5);
  digitalWrite(SDA_PIN, HIGH);
  delayMicroseconds(5);
  Wire.begin(SDA_PIN, SCL_PIN);
}

// Підняти PN532 і перевірити, що він справді відповідає. Кличеться і в setup(),
// і згодом із loop(), коли читача на старті не було.
bool initNfc() {
  nfc.begin();
  if (!nfc.getFirmwareVersion()) return false;
  nfc.SAMConfig();
  return true;
}

// ===== Обробник подій WebSocket =====
void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      wsConnected = true;
      wsConnectedAt = millis();
      if (wsEverConnected) {
        logLine("WS WROCIL po " + String((millis() - wsDownSince) / 1000)
                + "s niedostepnosci | nieudanych prob " + String(wsFailedAttempts)
                + " | RSSI " + String(WiFi.RSSI()) + " dBm");
      } else {
        logLine("WS POLACZONY | " + networkContext());
      }
      wsEverConnected = true;
      wsDownSince = 0;
      // Порожній "hello" одразу після конекту — щоб пристрій зʼявився в списку
      // (сервер трактує повідомлення без "rfid" як реєстрацію без RFID-логіки).
      // Спрацьовує і при старті (живлення), і після кожного авто-реконекту.
      webSocket.sendTXT("{}");
      break;

    case WStype_DISCONNECTED: {
      // Бібліотека повідомляє про розʼєднання і після невдалої спроби
      // підключення, тож сесії рахуємо лише тоді, коли вона справді стояла.
      bool wasConnected = wsConnected;
      wsConnected = false;

      if (wasConnected) {
        wsDrops++;
        wsDownSince = millis();
        unsigned long lasted = (millis() - wsConnectedAt) / 1000;
        String sinceAck = lastAckAt ? (String((millis() - lastAckAt) / 1000) + "s temu")
                                 : String("nigdy nie przyszla");
        // Стан WiFi у тому ж рядку — увесь сенс діагностики: «WiFi OK»
        // означає, що радіо жило, а впав шлях до сервера або сам сервер.
        logLine("WS ZERWANY po " + String(lasted) + "s | WiFi "
                + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
                + " | ostatnia odpowiedz serwera " + sinceAck
                + " | zerwan WS=" + String(wsDrops) + " WiFi=" + String(wifiDrops)
                + " | bez odpowiedzi=" + String(ackMisses));
        diagReason = "po zerwaniu gniazda";
        diagPending = true;
      } else {
        wsFailedAttempts++;
        // При довшій аварії бібліотека пробує кожні 3 с. Повний рядок раз на
        // пів хвилини описує стан, замість засипати картку однаковим текстом.
        if (!lastAttemptLogAt || millis() - lastAttemptLogAt >= DIAG_REPEAT_MS) {
          lastAttemptLogAt = millis();
          logLine("WS proba polaczenia nieudana (" + String(wsFailedAttempts)
                  + " z rzedu, lezy " + String(wsDownSince ? (millis() - wsDownSince) / 1000 : 0)
                  + "s) | " + networkContext());
        }
      }
      break;
    }

    case WStype_TEXT: {
      // Формуємо рядок строго по довжині (payload не завжди null-terminated)
      String msg;
      msg.reserve(length + 1);
      for (size_t i = 0; i < length; i++) msg += (char) payload[i];

      Serial.println("WS ack: " + msg);
      lastAckAt = millis();

      // Сервер шле машинний код поруч із текстом — орієнтуємось на код, щоб
      // переформулювання повідомлення не зламало звук.
      bool unknownCard = msg.indexOf("\"code\": \"unknown_rfid\"") >= 0
                      || msg.indexOf("\"code\":\"unknown_rfid\"") >= 0;
      unsigned long ackAfter = millis() - scanSentAt;

      if (awaitingAck) {
        awaitingAck = false;
        pendingBeepMs = unknownCard ? BEEP_UNKNOWN_MS : BEEP_OK_MS;
        // На SD ідуть тільки повільні або дивні відповіді: зростаючі затримки
        // — перша ознака звʼязку, що починає захлинатись.
        if (ackAfter >= ACK_SLOW_MS || unknownCard) {
          logLine("ACK WOLNY po " + String(ackAfter) + " ms"
                  + (unknownCard ? " | nieznana karta" : "")
                  + " | RSSI " + String(WiFi.RSSI()) + " dBm");
        } else {
          Serial.printf("ACK po %lu ms\n", ackAfter);
        }
      } else if (unknownCard) {
        // Відповідь спізнилась — коротким піком уже озвався таймаут. Але
        // сказати «картка невідома» все одно треба, інакше сенс губиться.
        pendingBeepMs = BEEP_UNKNOWN_MS;
        Serial.printf("BEEP: запізнілий ack за %lu ms — додаю довгий сигнал\n", ackAfter);
      }
      break;
    }

    default:
      break;
  }
}

// ===== Налаштування WebSocket =====
void setupWebSocket() {
  String path = "/ws/device/" + cfgDeviceId();
  String host = cfgHost();
  uint16_t port = cfgPort();

  if (host.length() == 0) {
    logLine("WS BLAD KONFIGURACJI: brak SERVER_HOST - dopisz 'SERVER_HOST=...'"
            " do /config.txt na SD. Plytka nie ma gdzie sie laczyc.");
    return; // без хоста не підключаємось
  }

  Serial.printf("WS target: %s://%s:%u%s\n",
                WS_USE_TLS ? "wss" : "ws", host.c_str(), port, path.c_str());

  if (WS_USE_TLS) {
    webSocket.beginSSL(host.c_str(), port, path.c_str());
  } else {
    webSocket.begin(host.c_str(), port, path.c_str());
  }

  // Відтепер сокет «лежить» — інакше невдалі спроби одразу після старту
  // рапортували б час 0 с.
  wsDownSince = millis();

  webSocket.onEvent(onWsEvent);
  webSocket.setReconnectInterval(3000);        // автопере-підключення
  // Ping раз на 20 с, pong чекаємо 10 с, рвемо після трьох промахів поспіль.
  // Було 15/3/2 — і це виявилось головним запобіжником усієї системи: трисекундної
  // затримки (затин картки SD, мить перевантаженого каналу) вистачало, щоб плата
  // САМА обірвала TCP без кадру закриття. Сервер бачив код 1006 і звинувачував
  // мережу, а DIAG щоразу повідомляв, що лінія здорова — бо так і було.
  webSocket.enableHeartbeat(20000, 10000, 3);
}

// ===== Setup =====
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Pinokio ESP firmware " FIRMWARE_VERSION " ===");

  // Лічильник рестартів через читача приходить із попереднього життя плати.
  // Будь-який старт, окрім програмного рестарту, — це нова історія (живлення,
  // паніка, сторож), тож рахунок обнуляємо; заразом відсікаємо сміття, яке
  // лежить у RTC-памʼяті при першому ввімкненні.
  if (esp_reset_reason() != ESP_RST_SW || nfcBootFailures > NFC_MAX_RESTARTS) {
    nfcBootFailures = 0;
  }

  loadConfigFromSD();

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, BUZZER_INVERTED ? HIGH : LOW);

  // Слухаємо події WiFi ПЕРШ НІЖ почнемо підключатись: інакше причина першої
  // невдалої спроби пропаде, а саме вона каже, чи проблема в паролі, чи в
  // покритті.
  WiFi.onEvent(onWifiEvent);

  // WiFi. Лічильник рушає одразу: хвилина до рестарту має спливати від старту
  // плати, а не аж від виходу з циклу нижче.
  wifiDownSince = millis();
  startWifiConnect();

  // Жодного чекання до нескінченності. При заклиненому драйвері плата стояла в
  // цьому циклі без кінця: лог не доїжджав на картку, сокет не піднімався, OTA
  // не працювало — ззовні звичайний труп, а єдиним порятунком було висмикнути
  // живлення. Після SETUP_WIFI_TIMEOUT ідемо далі без мережі, а про підключення
  // дбає вже checkWiFi() у loop() — разом із рестартом плати, якщо й це не
  // допоможе.
  Serial.print("WiFi connecting");
  unsigned long waitStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - waitStart < SETUP_WIFI_TIMEOUT) {
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected");
    lastBssid = WiFi.BSSIDstr();
  } else {
    Serial.println("\nWiFi NIE wstalo w setup - loop() probuje dalej");
    wifiWasUp = false;
  }

  // Годинник з NTP: без нього лог на SD має лише час роботи плати, і звірити
  // його з журналом сервера неможливо. Зона з правилом переходу на літній час,
  // тож зміна часу залагоджується сама.
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 20 && time(nullptr) < 1700000000; i++) delay(100);

  logLine(String("=== START ") + FIRMWARE_VERSION + " | " + cfgDeviceId()
          + " | powod restartu: " + resetReasonName()
          + " | OTA " + (OTA_ENABLED ? "WLACZONE" : "WYLACZONE") + " ===");
  // Повний контекст одразу під стартом: вранці це перший рядок, який каже, чи
  // плата взагалі читала потрібну картку й цілилась у потрібний сервер.
  logLine("START siec: " + networkContext());
  if (!sdReady) Serial.println("UWAGA: brak karty SD - log zostaje tylko na monitorze");

  // RFID (PN532)
  Wire.begin(SDA_PIN, SCL_PIN);
  nfcReady = initNfc();
  if (!nfcReady) {
    // Спершу розчищаємо шину, а аж потім робимо висновки: залипла SDA виглядає
    // точно так само, як несправний читач, але коштує одну мілісекунду.
    recoverI2cBus();
    nfcReady = initNfc();
    if (nfcReady) logLine("PN532 odezwal sie po odblokowaniu magistrali I2C");
  }
  lastNfcRetryAt = millis();

  if (nfcReady) {
    nfcBootFailures = 0;   // читач живий — рахунок починається заново
    Serial.println("PN532 ready");
  } else if (nfcBootFailures < NFC_MAX_RESTARTS) {
    // Тут колись стояв while(1) — найтихіший зі способів убити читач намертво.
    // Сторож loop-таска в Arduino типово вимкнений, а idle-таск другого ядра не
    // підписаний на Task WDT, тож ресету не ставалося ніколи: ні логу, ні
    // сокета, ні OTA. Рестарт робить те саме, що висмикування живлення, але сам
    // і лишає по собі рядок у лозі.
    nfcBootFailures++;
    Serial.println("PN532 not found - restart");
    logLine("START BLAD: PN532 nie odpowiada - restart plytki ("
            + String(nfcBootFailures) + " z " + String(NFC_MAX_RESTARTS) + ")");
    for (uint8_t i = 0; i < 3; i++) {
      if (i) delay(150);
      beep(300);
    }
    flushLog(true);   // хай рядок устигне лягти на картку
    ESP.restart();
  } else {
    // Рестарти вичерпано: читач або несправний, або тримає шину так, що її не
    // розчистити. Плата лишається піднятою НЕ для роботи — карток вона не
    // прийме — а щоб її було видно в адмінці й щоб OTA лишалось відкритим:
    // інакше кожне наступне виправлення довелося б возити кабелем.
    Serial.println("PN532 dead - plytka zyje tylko dla logu, podgladu i OTA");
    logLine("START BLAD: PN532 nie odpowiada po " + String(nfcBootFailures)
            + " restartach - CZYTNIK NIE DZIALA i plytka nie przyjmie zadnej"
            " karty. Zostaje podniesiona wylacznie po to, zeby bylo ja widac w"
            " panelu i zeby dalo sie wgrac OTA. Wszystko jest wlutowane w jedna"
            " plytke, wiec to nie jest luzne polaczenie - plytka idzie do"
            " serwisu. Proba ozywienia czytnika co " + String(NFC_RETRY_MS / 1000) + "s");
  }

  // Жодного OTA в setup(): першу перевірку робить loop() через пʼять хвилин.
  lastOtaCheck = millis();
  if (!OTA_ENABLED) {
    Serial.println("OTA: ВИМКНЕНО — плата лишається на цій прошивці");
  }

  // Відкриваємо постійний WebSocket
  setupWebSocket();

  // Два коротких сигнали — пристрій готовий. Мертвий читач — три довгих: плата
  // в такому стані роботи не виконує, і в цеху це має бути чутно з порога.
  if (nfcReady) {
    beep(100);
    delay(150);
    beep(100);
  } else {
    for (uint8_t i = 0; i < 3; i++) {
      if (i) delay(200);
      beep(600);
    }
  }
}

// ===== Надіслати RFID через WebSocket =====
// Вертає true, лише якщо фрейм справді пішов у сокет. Від цього залежить, чи
// вмикати очікування відповіді: раніше воно вмикалося завжди, тож КОЖНЕ
// втрачене прикладання давало за 2.5 с ще й фальшивий «ACK BRAK | WS OFF» і
// плюс один до лічильника «без відповіді». Лічильник, який має означати
// «сокет живий, а відповіді немає», показував у полі рівно протилежне.
bool sendRFID(const String& uid) {
  if (!wsConnected) {
    // Прикладання під час перерви у звʼязку просто пропадає — і це саме те, що
    // люди повідомляють як «читач не зреагував». Тому кожне таке прикладання
    // лишає слід у лозі.
    logLine("PRZYLOZENIE STRACONE (brak WS) karta " + uid
            + " | WiFi " + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
            + " | gniazdo lezy " + String(wsDownSince ? (millis() - wsDownSince) / 1000 : 0) + "s");
    return false;
  }
  String body = "{\"rfid\":\"" + uid + "\"}";
  webSocket.sendTXT(body);
  return true;
}

// ===== Loop =====
void loop() {
  // Довжина оберту loop(). Поки оберт триває, плата не читає сокет і не
  // відповідає на ping — тож будь-що понад кілька секунд тут і є причина
  // розриву. Міряємо проміжок між входами: так до заміру потрапляє і те,
  // що блокує всередині, і ранні return нижче.
  unsigned long loopAt = millis();
  if (lastLoopAt && loopAt - lastLoopAt > loopMaxMs) loopMaxMs = loopAt - lastLoopAt;
  lastLoopAt = loopAt;

  checkWiFi();

  // Розʼєднання настільки коротке, що checkWiFi() не встиг його побачити. Для
  // сокета цього досить, щоб він упав, — тож воно мусить бути в лозі.
  if (wifiEventToLog) {
    wifiEventToLog = false;
    logLine("WiFi krotkie rozlaczenie | powod " + wifiReasonName(wifiDisconnectReason)
            + " | polaczenie wrocilo samo | RSSI " + String(WiFi.RSSI()) + " dBm");
  }

  webSocket.loop(); // ОБОВʼЯЗКОВО: обслуговує сокет, heartbeat, reconnect

  // Накопичені рядки — на картку. Саме тут, після сокета: якщо картка
  // задумається, ping уже відповіли.
  flushLog(false);

  // Тест звʼязку після події. Блокує кілька секунд, тому аж тут, а не в
  // колбеку бібліотеки.
  if (diagPending) {
    diagPending = false;
    diagnoseLink(diagReason);
  }

  // Відкладений сигнал із WS-колбека.
  if (pendingBeepMs > 0) {
    int duration = pendingBeepMs;
    uint8_t times = pendingBeepCount;
    pendingBeepMs = 0;
    pendingBeepCount = 1;
    for (uint8_t i = 0; i < times; i++) {
      if (i) delay(120);
      beep(duration);
    }
  }

  // Відповіді немає — підтверджуємо хоча б сам скан.
  if (awaitingAck && (long)(millis() - ackDeadline) >= 0) {
    awaitingAck = false;
    ackMisses++;
    // Відсутня відповідь при живому сокеті — перша ознака звʼязку, що
    // захлинається: часто її видно за мить до розриву.
    logLine("ACK BRAK po " + String(ACK_TIMEOUT_MS) + " ms | WS "
            + (wsConnected ? "ON" : "OFF")
            + " | WiFi " + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
            + " | RSSI " + String(WiFi.RSSI()) + " dBm"
            + " | bez odpowiedzi=" + String(ackMisses));
    beep(BEEP_OK_MS);
  }

  // Замір рівня сигналу. При розриві лог дістає цілу останню хвилину.
  if (millis() - lastRssiSampleAt >= RSSI_SAMPLE_MS) {
    lastRssiSampleAt = millis();
    rssiHistory[rssiIndex] = (int8_t) WiFi.RSSI();
    rssiIndex = (rssiIndex + 1) % RSSI_HISTORY_LEN;
    if (rssiIndex == 0) rssiFull = true;
  }

  // OTA: періодична перевірка оновлень
  unsigned long otaInterval = otaFirstCheckDone ? OTA_CHECK_INTERVAL
                                                : OTA_FIRST_CHECK_MS;
  if (OTA_ENABLED && millis() - lastOtaCheck > otaInterval) {
    checkForOTA();
  }

  // Рядок стану раз на хвилину. Вранці саме він показує, чи ніч була спокійна:
  // безперервне зростання «WS od ...» означає одне зʼєднання на всі вісім годин.
  if (millis() - lastStatusAt >= STATUS_INTERVAL_MS) {
    lastStatusAt = millis();
    logLine("STATUS uptime " + String(millis() / 1000) + "s"
            + (nfcReady ? "" : " | CZYTNIK NIE DZIALA") + " | WS "
            + (wsConnected ? "ON" : "OFF") + " od "
            + String(wsConnected ? (millis() - wsConnectedAt) / 1000 : 0) + "s"
            + " | WiFi " + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
            + " | RSSI " + String(WiFi.RSSI()) + " dBm"
            + " | AP " + WiFi.BSSIDstr() + " kanal " + String(WiFi.channel())
            + " | zerwan WS=" + String(wsDrops) + " WiFi=" + String(wifiDrops)
            + " | bez odpowiedzi=" + String(ackMisses)
            + " | najdluzszy obrot " + String(loopMaxMs) + " ms"
            + " | zapis SD " + String(sdWriteMaxMs) + " ms"
            + " | log " + String(logSizeBytes) + " B"
            + " | wolna pamiec " + String(ESP.getFreeHeap()) + " B");

    // Те саме серверу — щоб стан читача було видно без виймання картки.
    // Сервер трактує кадр із полем "diag" як телеметрію, а не як прикладання.
    if (wsConnected) {
      webSocket.sendTXT(String("{\"diag\":{\"ver\":\"" FIRMWARE_VERSION "\"")
                        + ",\"up\":" + String(millis() / 1000)
                        + ",\"rssi\":" + String(WiFi.RSSI())
                        + ",\"chan\":" + String(WiFi.channel())
                        + ",\"bssid\":\"" + WiFi.BSSIDstr() + "\""
                        + ",\"wsDrops\":" + String(wsDrops)
                        + ",\"wifiDrops\":" + String(wifiDrops)
                        + ",\"ackMisses\":" + String(ackMisses)
                        + ",\"loopMaxMs\":" + String(loopMaxMs)
                        + ",\"sdMaxMs\":" + String(sdWriteMaxMs)
                        + ",\"logBytes\":" + String(logSizeBytes)
                        + ",\"heap\":" + String(ESP.getFreeHeap())
                        + ",\"nfc\":" + (nfcReady ? "true" : "false")
                        + "}}");
    }

    // Заміри — за минулу хвилину, тож лічильники починають наступну з нуля.
    loopMaxMs = 0;
    sdWriteMaxMs = 0;
  }

  // Читача, який так і не озвався, пробуємо підняти ще раз — уже без рестарту,
  // бо рестарти вичерпано. Коштує мілісекунди, а шанс є: шина могла розчиститись
  // сама, щойно PN532 дотягнув свій байт.
  if (!nfcReady && millis() - lastNfcRetryAt >= NFC_RETRY_MS) {
    lastNfcRetryAt = millis();
    recoverI2cBus();
    if (initNfc()) {
      nfcReady = true;
      nfcBootFailures = 0;
      logLine("PN532 ODPOWIEDZIAL - czytnik dziala, karty znowu beda czytane");
      pendingBeepMs = 100;
      pendingBeepCount = 2;
    }
  }

  // Без читача карток не шукаємо — але лог, сокет і OTA далі живуть.
  if (!nfcReady) return;

  // ISO14443A допускає NFCID1 завдовжки 4, 7 або 10 байтів, а бібліотека копіює
  // рівно стільки, скільки повідомив PN532. На семибайтовому буфері десятибайтна
  // картка затирала б сусідні змінні на стеку.
  uint8_t uid[10] = {0};
  uint8_t uidLength = 0;

  if (!nfc.readPassiveTargetID(PN532_MIFARE_ISO14443A, uid, &uidLength, 100)) {
    return;
  }

  // UID → string
  String uidStr = "";
  for (byte i = 0; i < uidLength; i++) {
    if (uid[i] < 0x10) uidStr += "0";
    uidStr += String(uid[i], HEX);
    if (i < uidLength - 1) uidStr += ":";
  }
  uidStr.toUpperCase();

  unsigned long now = millis();
  if (uidStr == lastUID && now - lastSend < SEND_DELAY) {
    return;
  }

  lastUID = uidStr;
  lastSend = now;

  Serial.println("RFID: " + uidStr);

  // Відправляємо і мовчимо: тон дасть відповідь сервера (onWsEvent), а якщо
  // вона не прийде за ACK_TIMEOUT_MS — коротким піком озветься loop().
  if (sendRFID(uidStr)) {
    awaitingAck = true;
    scanSentAt = millis();
    ackDeadline = scanSentAt + ACK_TIMEOUT_MS;
  } else {
    // Нікуди не поїхало — чекати нема на що. Сигнал іде одразу, а не через
    // 2.5 с, і звучить інакше, ніж прийняте прикладання.
    pendingBeepMs = BEEP_LOST_MS;
    pendingBeepCount = BEEP_LOST_COUNT;
  }
}

// ===== Побудувати базовий origin сервера для OTA =====
// Схема узгоджена з WS_USE_TLS: wss → https, ws → http.
String serverOrigin() {
  String scheme = WS_USE_TLS ? "https" : "http";
  return scheme + "://" + cfgHost() + ":" + String(cfgPort());
}

// Легке питання «що лежить на сервері»: кілька десятків байтів замість цілого
// образу. Порожній результат означає, що спитати не вдалося — тоді важкого
// завантаження не рушаємо, бо однаково не знаємо, чи є за чим.
String fetchServerVersion() {
  String url = serverOrigin() + String(OTA_VERSION_PATH);
  HTTPClient http;
  int code = 0;
  String body;

  if (url.startsWith("https")) {
    WiFiClientSecure client;
    client.setInsecure();
    if (!http.begin(client, url)) return String();
    http.setConnectTimeout(OTA_HTTP_TIMEOUT_MS);
    http.setTimeout(OTA_HTTP_TIMEOUT_MS);
    http.addHeader(OTA_DEVICE_HEADER, cfgDeviceId());
    code = http.GET();
    if (code == HTTP_CODE_OK) body = http.getString();
    http.end();
  } else {
    WiFiClient client;
    if (!http.begin(client, url)) return String();
    http.setConnectTimeout(OTA_HTTP_TIMEOUT_MS);
    http.setTimeout(OTA_HTTP_TIMEOUT_MS);
    http.addHeader(OTA_DEVICE_HEADER, cfgDeviceId());
    code = http.GET();
    if (code == HTTP_CODE_OK) body = http.getString();
    http.end();
  }

  if (code != HTTP_CODE_OK) {
    logLine("OTA pytanie o wersje nieudane (HTTP " + String(code) + ")");
    return String();
  }

  // {"version":"1.0.10"} — вручну, щоб не тягнути парсер JSON заради одного
  // поля. Сервер може відповісти {"version":null}: це не помилка, а «цій платі
  // нічого не призначено» (роздачу вимкнено або її немає в переліку). Лапок
  // після двокрапки тоді немає, ми повертаємо порожньо — і checkForOTA() мовчки
  // виходить, не чіпаючи мегабайтного образу.
  int keyAt = body.indexOf("\"version\"");
  if (keyAt < 0) return String();
  int colonAt = body.indexOf(':', keyAt);
  if (colonAt < 0) return String();
  int a = body.indexOf('"', colonAt + 1);
  int b = (a < 0) ? -1 : body.indexOf('"', a + 1);
  if (a < 0 || b < 0) return String();
  return body.substring(a + 1, b);
}

// ===== OTA: завантажити й прошити активну версію з сервера =====
void checkForOTA() {
  if (WiFi.status() != WL_CONNECTED) return;

  lastOtaCheck = millis();
  otaFirstCheckDone = true;

  // Другий контекст TLS поруч із живим WSS — головний підозрюваний у паніках.
  // Якщо памʼяті мало, краще пропустити цей цикл, ніж перезавантажити читач.
  uint32_t freeHeap = ESP.getFreeHeap();
  if (freeHeap < OTA_MIN_FREE_HEAP) {
    logLine("OTA odlozone: wolnej pamieci " + String(freeHeap) + " B, prog "
            + String(OTA_MIN_FREE_HEAP) + " B");
    return;
  }

  String onServer = fetchServerVersion();
  if (onServer.length() == 0) return;   // причина вже в лозі
  logLine("OTA sprawdzenie: serwer " + onServer + ", plytka " FIRMWARE_VERSION);
  if (onServer == FIRMWARE_VERSION) return;   // робити нічого, без завантаження

  String url = serverOrigin() + String(OTA_DOWNLOAD_PATH);
  // Аж звідси починається блокуюче завантаження в тому самому циклі, що
  // обслуговує сокет, — і тільки тоді, коли версії справді різні.
  logLine("OTA aktualizacja " FIRMWARE_VERSION " -> " + onServer
          + " | wolna pamiec " + String(freeHeap) + " B");

  // HTTPUpdate сам складає запит, тож свій заголовок додаємо через колбек, який
  // бібліотека кличе перед відправкою. Інакше сервер не знав би, кому віддає
  // образ, і адресна роздача працювала б лише наполовину.
  HTTPUpdateRequestCB addDeviceHeader = [](HTTPClient* http) {
    http->addHeader(OTA_DEVICE_HEADER, cfgDeviceId());
  };

  t_httpUpdate_return ret;
  if (url.startsWith("https")) {
    WiFiClientSecure client;
    client.setInsecure();
    httpUpdate.rebootOnUpdate(true);
    ret = httpUpdate.update(client, url, FIRMWARE_VERSION, addDeviceHeader);
  } else {
    WiFiClient client;
    httpUpdate.rebootOnUpdate(true);
    ret = httpUpdate.update(client, url, FIRMWARE_VERSION, addDeviceHeader);
  }

  switch (ret) {
    case HTTP_UPDATE_NO_UPDATES:
      Serial.println("OTA: вже актуальна");
      break;
    case HTTP_UPDATE_FAILED:
      Serial.printf("OTA FAILED (%d): %s\n",
        httpUpdate.getLastError(),
        httpUpdate.getLastErrorString().c_str());
      logLine("OTA NIEUDANE (" + String(httpUpdate.getLastError()) + "): "
              + httpUpdate.getLastErrorString());
      break;
    case HTTP_UPDATE_OK:
      Serial.println("OTA OK");
      break;
  }
}
