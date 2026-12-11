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

  Потрібна бібліотека: "WebSockets" by Markus Sattler (Links2004/arduinoWebSockets).
*/

#include <WiFi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include <WebSocketsClient.h>
#include <Wire.h>
#include <Adafruit_PN532.h>
#include <SPI.h>
#include <SD.h>
#include <time.h>        // zegar NTP do stempli w logu
#include <esp_system.h>  // esp_reset_reason() - powod ostatniego restartu

// ===== WiFi =====
const char* WIFI_SSID = "Pinokio2";
const char* WIFI_PASS = "13243546";
const char* DEVICE_ID = "E-2";

// ===== Server (WebSocket) =====
// Підключення через публічний домен по wss:// (TLS). Один TLS-хендшейк на конект,
// далі кожен скан — маленький фрейм у відкритому сокеті.
//
// БЕЗПЕКА: адресу сервера НЕ хардкодимо у вихідник (він лежить у git-репо).
// Реальний домен задається у /config.txt на SD-карті:
//     SERVER_HOST=twoj-domen.example.com
//     SERVER_PORT=443
const char*   SERVER_HOST = "pinokio.piatek-magazyn.com";    // порожньо → береться з SD config.txt (SERVER_HOST=)
const uint16_t SERVER_PORT = 443;  // wss:// за замовчуванням; SD може перекрити (SERVER_PORT=)
const bool    WS_USE_TLS   = true;  // true → beginSSL (wss://)

// ===== OTA (лишається по HTTP — не критично до затримки) =====
// Ця версія має ЗБІГАТИСЯ з тим, що адмін вписав при заливці прошивки.
#define FIRMWARE_VERSION "1.0.7"
const char* OTA_DOWNLOAD_PATH = "/api/firmware/download";

unsigned long lastOtaCheck = 0;
const unsigned long OTA_CHECK_INTERVAL = 30UL * 60UL * 1000UL; // 30 хв

// OTA приводить плату до тієї версії, що лежить на сервері — у БУДЬ-ЯКИЙ бік,
// бо порівняння йде на збіг, а не на "новіша". Для тестового білда, залитого
// по USB, це означає відкат через кілька секунд після старту.
// Постав false, щоб плата лишилась на тому, що ти прошив. У продакшні — true.
// Свідомо не #define: макрос з таким іменем конфліктує в збірці Arduino.
const bool OTA_ENABLED = true;

// ===== Tryb testowy: symulacja pracy zmiany + diagnostyka polaczenia =====
// Plytka odgrywa to, co robi czlowiek przy czytniku: przyklada karte, bierze
// skaner i drukarke, po jakims czasie oba oddaje - i tak w kolko. Dzieki temu
// nocny test obciaza lacze tak samo jak prawdziwa zmiana, a rano w logu widac
// i rejestracje, i zwroty, i kazde zerwanie sokieta.
// Na produkcji zostaw false: czytnik zaczalby sam wydawac sprzet pracownikowi.
const bool SIM_SCANS_ENABLED = false;

// UID-y z bazy TEJ instancji (inaczej kazdy skan to "nieznana karta").
const char* SIM_EMPLOYEE_UID = "4A:E0:A7:9A";             // P-BABIUK1
const char* SIM_SCANNER_UID  = "04:DD:1E:22:02:1E:90";    // skaner NEWTEST2
const char* SIM_PRINTER_UID  = "42:02:51:06";             // drukarka NEWTEST

// Odstep miedzy przylozeniami w jednej sesji. MUSI byc krotszy niz timeout
// rejestracji na serwerze (7 s), inaczej sesja zgasnie miedzy karta a sprzetem
// i sprzet nie zostanie na nikogo zapisany.
const unsigned long SIM_STEP_MS = 2500;
// Jak dlugo sprzet "jest u pracownika" i ile trwa przerwa do nastepnej zmiany.
const unsigned long SIM_HOLD_MS = 5UL * 60UL * 1000UL;
const unsigned long SIM_IDLE_MS = 3UL * 60UL * 1000UL;

// Linia stanu: zasieg, czas pracy, liczniki zerwan.
const unsigned long STATUS_INTERVAL_MS = 60000;

// ===== Log na karte SD =====
// Monitor szeregowy pokazuje tylko to, co dzialo sie przy podlaczonym kablu.
// Plik na SD przezywa noc i restart plytki - rano widac, co sie stalo o 3:17.
const bool SD_LOG_ENABLED = true;
const char* SD_LOG_PATH = "/pinokio_log.txt";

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

// ===== WebSocket =====
WebSocketsClient webSocket;
bool wsConnected = false;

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

// WiFi reconnect
unsigned long lastWifiCheck = 0;
const unsigned long WIFI_RECONNECT_INTERVAL = 5000;

// Diagnostyka zerwan. Rozdzielenie licznikow odpowiada na jedyne pytanie, ktore
// tu cos znaczy: czy padla siec WiFi (wtedy winny jest router/zasieg), czy
// gniazdo zamknelo sie przy zywej sieci (wtedy droga do serwera albo serwer).
unsigned long wsConnectedAt = 0;
unsigned long wsDrops = 0;
unsigned long wifiDrops = 0;
bool wifiWasUp = true;
unsigned long lastStatusAt = 0;
bool sdReady = false;

// Symulacja: numer kroku w scenariuszu i czas nastepnego przylozenia.
uint8_t simKrok = 0;
unsigned long simNastepny = 0;


// =======================
// CONFIG HELPERS (SD override або дефолти)
// =======================
String cfgDeviceId() {
  return (configLoaded && sd_DEVICE_ID.length()) ? sd_DEVICE_ID : String(DEVICE_ID);
}
String cfgHost() {
  return (configLoaded && sd_SERVER_HOST.length()) ? sd_SERVER_HOST : String(SERVER_HOST);
}
uint16_t cfgPort() {
  return (configLoaded && sd_SERVER_PORT.length()) ? (uint16_t) sd_SERVER_PORT.toInt() : SERVER_PORT;
}

// =======================
// LOAD CONFIG FROM SD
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
// LOG: monitor szeregowy + karta SD
// =======================
// Czas z NTP, zeby linie dalo sie zestawic z logiem serwera. Zanim zegar
// przyjdzie (pierwsze sekundy po starcie), zostaje sam czas pracy plytki.
String czas() {
  time_t teraz = time(nullptr);
  if (teraz > 1700000000) {
    struct tm t;
    localtime_r(&teraz, &t);
    char bufor[20];
    strftime(bufor, sizeof(bufor), "%Y-%m-%d %H:%M:%S", &t);
    return String(bufor);
  }
  return "+" + String(millis() / 1000) + "s";
}

void logLine(const String& tekst) {
  String linia = czas() + " " + tekst;
  Serial.println(linia);

  if (!SD_LOG_ENABLED || !sdReady) return;

  File plik = SD.open(SD_LOG_PATH, FILE_APPEND);
  if (!plik) return;
  plik.println(linia);
  // Zamykamy po kazdej linii: zanik zasilania to tu normalny koniec pracy,
  // a niezamkniety plik znaczy log urwany dokladnie w ciekawym miejscu.
  plik.close();
}

// Powod ostatniego restartu. Jesli plytka gasnie w nocy sama, to wlasnie tu
// widac dlaczego: brownout to slaby zasilacz, panic/WDT to blad oprogramowania.
const char* powodRestartu() {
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

// ===== WiFi check =====
void checkWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasUp) {
      wifiWasUp = true;
      logLine("WiFi WROCILO | RSSI " + String(WiFi.RSSI()) + " dBm");
    }
    return;
  }

  if (wifiWasUp) {
    wifiWasUp = false;
    wifiDrops++;
    logLine("WiFi PADLO | zerwan WiFi=" + String(wifiDrops));
  }

  unsigned long now = millis();
  if (now - lastWifiCheck < WIFI_RECONNECT_INTERVAL) return;

  lastWifiCheck = now;
  WiFi.disconnect();

  const char* ssid = (configLoaded && sd_WIFI_SSID.length()) ? sd_WIFI_SSID.c_str() : WIFI_SSID;
  const char* pass = (configLoaded && sd_WIFI_PASS.length()) ? sd_WIFI_PASS.c_str() : WIFI_PASS;

  WiFi.begin(ssid, pass);
}

// ===== Buzzer =====
void beep(int duration = 100) {
  digitalWrite(BUZZER_PIN, BUZZER_INVERTED ? LOW : HIGH);
  delay(duration);
  digitalWrite(BUZZER_PIN, BUZZER_INVERTED ? HIGH : LOW);
}

// ===== WebSocket event handler =====
void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      wsConnected = true;
      wsConnectedAt = millis();
      logLine("WS POLACZONY | RSSI " + String(WiFi.RSSI()) + " dBm | IP "
              + WiFi.localIP().toString() + " | uptime " + String(millis() / 1000) + "s");
      // Порожній "hello" одразу після конекту — щоб пристрій зʼявився в списку
      // (сервер трактує повідомлення без "rfid" як реєстрацію без RFID-логіки).
      // Спрацьовує і при старті (живлення), і після кожного авто-реконекту.
      webSocket.sendTXT("{}");
      break;

    case WStype_DISCONNECTED: {
      // Biblioteka melduje rozlaczenie takze po nieudanej probie polaczenia,
      // wiec sesje liczymy tylko wtedy, gdy wczesniej naprawde stala.
      bool byloPolaczenie = wsConnected;
      wsConnected = false;
      if (byloPolaczenie) {
        wsDrops++;
        unsigned long trwalo = (millis() - wsConnectedAt) / 1000;
        // Stan WiFi w tej samej linii to caly sens diagnostyki: "WiFi OK"
        // znaczy, ze radio zylo, a padla droga do serwera albo serwer.
        logLine("WS ZERWANY po " + String(trwalo) + "s | WiFi "
                + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
                + " | RSSI " + String(WiFi.RSSI()) + " dBm"
                + " | zerwan WS=" + String(wsDrops) + " WiFi=" + String(wifiDrops));
      }
      break;
    }

    case WStype_TEXT: {
      // Формуємо рядок строго по довжині (payload не завжди null-terminated)
      String msg;
      msg.reserve(length + 1);
      for (size_t i = 0; i < length; i++) msg += (char) payload[i];

      Serial.println("WS ack: " + msg);

      // Сервер шле машинний код поруч із текстом — орієнтуємось на код, щоб
      // переформулювання повідомлення не зламало звук.
      bool unknownCard = msg.indexOf("\"code\": \"unknown_rfid\"") >= 0
                      || msg.indexOf("\"code\":\"unknown_rfid\"") >= 0;
      unsigned long ackAfter = millis() - scanSentAt;

      if (awaitingAck) {
        awaitingAck = false;
        pendingBeepMs = unknownCard ? BEEP_UNKNOWN_MS : BEEP_OK_MS;
        Serial.printf("BEEP: %d ms (ack за %lu ms, unknown=%d)\n",
                      pendingBeepMs, ackAfter, unknownCard ? 1 : 0);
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

// ===== WebSocket setup =====
void setupWebSocket() {
  String path = "/ws/device/" + cfgDeviceId();
  String host = cfgHost();
  uint16_t port = cfgPort();

  if (host.length() == 0) {
    Serial.println("WS: SERVER_HOST не заданий — додай 'SERVER_HOST=...' у /config.txt на SD");
    return; // без хоста не підключаємось
  }

  Serial.printf("WS target: %s://%s:%u%s\n",
                WS_USE_TLS ? "wss" : "ws", host.c_str(), port, path.c_str());

  if (WS_USE_TLS) {
    webSocket.beginSSL(host.c_str(), port, path.c_str());
  } else {
    webSocket.begin(host.c_str(), port, path.c_str());
  }

  webSocket.onEvent(onWsEvent);
  webSocket.setReconnectInterval(3000);        // автопере-підключення
  webSocket.enableHeartbeat(15000, 3000, 2);   // ping кожні 15с, timeout 3с, 2 промахи → reconnect
}

// ===== Setup =====
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Pinokio ESP firmware " FIRMWARE_VERSION " ===");

  loadConfigFromSD();

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, BUZZER_INVERTED ? HIGH : LOW);

  // WiFi
  const char* ssid = (configLoaded && sd_WIFI_SSID.length()) ? sd_WIFI_SSID.c_str() : WIFI_SSID;
  const char* pass = (configLoaded && sd_WIFI_PASS.length()) ? sd_WIFI_PASS.c_str() : WIFI_PASS;

  WiFi.begin(ssid, pass);
  WiFi.setSleep(false); // вимкнути modem sleep → менша затримка радіо

  Serial.print("WiFi connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi connected");

  // Zegar z NTP: bez niego log na SD ma tylko czas pracy plytki i nie da sie
  // go zestawic z logiem serwera. Strefa z regula DST, wiec zmiana czasu
  // zalatwia sie sama.
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 20 && time(nullptr) < 1700000000; i++) delay(100);

  logLine(String("=== START ") + FIRMWARE_VERSION + " | " + cfgDeviceId()
          + " | powod restartu: " + powodRestartu()
          + " | RSSI " + String(WiFi.RSSI()) + " dBm ===");

  // RFID (PN532)
  Wire.begin(SDA_PIN, SCL_PIN);
  nfc.begin();

  uint32_t version = nfc.getFirmwareVersion();
  if (!version) {
    Serial.println("PN532 not found!");
    while (1);
  }

  nfc.SAMConfig();
  Serial.println("PN532 ready");

  // Перевірка OTA при старті (по HTTP)
  if (OTA_ENABLED) {
    checkForOTA();
  } else {
    Serial.println("OTA: ВИМКНЕНО (тестовий білд) — плата лишається на цій прошивці");
  }

  // Відкриваємо постійний WebSocket
  setupWebSocket();

  // Два коротких сигнали — пристрій готовий
  beep(100);
  delay(150);
  beep(100);
}

// ===== Надіслати RFID через WebSocket =====
void sendRFID(const String& uid) {
  if (!wsConnected) {
    Serial.println("WS not connected → skip send");
    return;
  }
  String body = "{\"rfid\":\"" + uid + "\"}";
  webSocket.sendTXT(body);
}

// ===== Symulacja zmiany =====
// Pelen cykl, taki jak u czlowieka: karta -> skaner -> drukarka -> (praca)
// -> zwrot skanera -> zwrot drukarki -> (przerwa) -> od nowa.
// Zwroty celowo ida PO wygasnieciu sesji: tak samo robi pracownik, ktory
// oddaje sprzet bez przykladania swojej karty.
void simTick() {
  if (!SIM_SCANS_ENABLED || !wsConnected) return;
  // Odejmowanie, a nie "millis() < x": po ~49 dniach licznik sie przekreca
  // i porownanie wprost zatrzymaloby symulacje na zawsze.
  if ((long)(millis() - simNastepny) < 0) return;

  const char* uid;
  const char* opis;
  unsigned long pauza = SIM_STEP_MS;

  switch (simKrok) {
    case 0: uid = SIM_EMPLOYEE_UID; opis = "karta pracownika"; break;
    case 1: uid = SIM_SCANNER_UID;  opis = "pobranie skanera"; break;
    case 2: uid = SIM_PRINTER_UID;  opis = "pobranie drukarki"; pauza = SIM_HOLD_MS; break;
    case 3: uid = SIM_SCANNER_UID;  opis = "zwrot skanera";    break;
    default: uid = SIM_PRINTER_UID; opis = "zwrot drukarki";   pauza = SIM_IDLE_MS; break;
  }

  simKrok = (simKrok + 1) % 5;
  simNastepny = millis() + pauza;

  logLine(String("SIM ") + opis + " (" + uid + ")");
  sendRFID(uid);
  awaitingAck = true;
  scanSentAt = millis();
  ackDeadline = scanSentAt + ACK_TIMEOUT_MS;
}

// ===== Loop =====
void loop() {
  checkWiFi();
  webSocket.loop(); // ОБОВʼЯЗКОВО: обслуговує сокет, heartbeat, reconnect

  // Відкладений сигнал із WS-колбека.
  if (pendingBeepMs > 0) {
    int duration = pendingBeepMs;
    pendingBeepMs = 0;
    beep(duration);
  }

  // Відповіді немає — підтверджуємо хоча б сам скан.
  if (awaitingAck && (long)(millis() - ackDeadline) >= 0) {
    awaitingAck = false;
    // Brak odpowiedzi przy zywym sokiecie to pierwszy objaw zatykajacego sie
    // lacza - czesto widac go chwile przed zerwaniem.
    logLine("ACK BRAK po " + String(ACK_TIMEOUT_MS) + " ms | WS "
            + (wsConnected ? "ON" : "OFF") + " | RSSI " + String(WiFi.RSSI()) + " dBm");
    beep(BEEP_OK_MS);
  }

  // OTA: періодична перевірка оновлень
  if (OTA_ENABLED && millis() - lastOtaCheck > OTA_CHECK_INTERVAL) {
    checkForOTA();
  }

  // Linia stanu raz na minute. Rano to ona pokazuje, czy noc byla spokojna:
  // ciagly wzrost "WS od ..." znaczy jedno polaczenie przez cale osiem godzin.
  if (millis() - lastStatusAt >= STATUS_INTERVAL_MS) {
    lastStatusAt = millis();
    logLine("STATUS uptime " + String(millis() / 1000) + "s | WS "
            + (wsConnected ? "ON" : "OFF") + " od "
            + String(wsConnected ? (millis() - wsConnectedAt) / 1000 : 0) + "s"
            + " | RSSI " + String(WiFi.RSSI()) + " dBm"
            + " | zerwan WS=" + String(wsDrops) + " WiFi=" + String(wifiDrops));
  }

  simTick();

  uint8_t uid[] = {0, 0, 0, 0, 0, 0, 0};
  uint8_t uidLength;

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
  sendRFID(uidStr);
  awaitingAck = true;
  scanSentAt = millis();
  ackDeadline = scanSentAt + ACK_TIMEOUT_MS;
}

// ===== Побудувати базовий origin сервера для OTA =====
// Схема узгоджена з WS_USE_TLS: wss → https, ws → http.
String serverOrigin() {
  String scheme = WS_USE_TLS ? "https" : "http";
  return scheme + "://" + cfgHost() + ":" + String(cfgPort());
}

// ===== OTA: завантажити й прошити активну версію з сервера =====
void checkForOTA() {
  if (WiFi.status() != WL_CONNECTED) return;

  lastOtaCheck = millis();

  String url = serverOrigin() + String(OTA_DOWNLOAD_PATH);
  // OTA to blokujace pobieranie w tej samej petli, ktora obsluguje sokiet.
  // Jesli przeciagnie sie ponad dwa pingi, biblioteka zerwie polaczenie sama -
  // dlatego kazde sprawdzenie zostawia slad w logu, obok zerwan.
  logLine("OTA sprawdzenie " + url + " (wersja " FIRMWARE_VERSION ")");

  t_httpUpdate_return ret;
  if (url.startsWith("https")) {
    WiFiClientSecure client;
    client.setInsecure();
    httpUpdate.rebootOnUpdate(true);
    ret = httpUpdate.update(client, url, FIRMWARE_VERSION);
  } else {
    WiFiClient client;
    httpUpdate.rebootOnUpdate(true);
    ret = httpUpdate.update(client, url, FIRMWARE_VERSION);
  }

  switch (ret) {
    case HTTP_UPDATE_NO_UPDATES:
      Serial.println("OTA: вже актуальна");
      break;
    case HTTP_UPDATE_FAILED:
      Serial.printf("OTA FAILED (%d): %s\n",
        httpUpdate.getLastError(),
        httpUpdate.getLastErrorString().c_str());
      break;
    case HTTP_UPDATE_OK:
      Serial.println("OTA OK");
      break;
  }
}
