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

  DIAGNOSTYKA ZERWAN (ten plik jest jej glownym zrodlem):
    Czytniki co kilkadziesiat minut traca polaczenie. Serwer widzi tylko tyle,
    ze gniazdo zamknelo sie bez pozegnania (kod 1006) - i nic wiecej. Dlatego
    plytka sama opisuje KAZDA utrate lacza na karcie SD:
      - powod rozlaczenia od strony WiFi (kod sterownika, np. BEACON_TIMEOUT),
      - pelny kontekst: siec, punkt dostepowy (BSSID), kanal, adresy, host
        serwera, port i sciezka, zrodlo konfiguracji,
      - zasieg z ostatniej minuty, zeby bylo widac, czy sygnal siadal,
      - test po zdarzeniu: DNS i otwarcie TCP do serwera,
      - wniosek, ktora warstwa padla: radio / siec / droga do serwera.
    Rano wystarczy przeczytac plik z karty - nie trzeba odtwarzac zdarzenia.

  Potrzebna biblioteka: "WebSockets" by Markus Sattler (Links2004/arduinoWebSockets).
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
#define FIRMWARE_VERSION "1.0.9"
const char* OTA_DOWNLOAD_PATH = "/api/firmware/download";
// Tani endpoint: oddaje samo {"version":"1.0.9"}, kilkadziesiat bajtow.
const char* OTA_VERSION_PATH  = "/api/firmware/version";

unsigned long lastOtaCheck = 0;
bool otaPierwszeZrobione = false;
const unsigned long OTA_CHECK_INTERVAL = 30UL * 60UL * 1000UL; // 30 хв
// Pierwsze sprawdzenie dopiero po 5 minutach, a nie w setup(). Trzy z czterech
// panik E-2 z 14.12 wypadly przy uptime 6-96 s, czyli dokladnie na sprawdzeniu
// przy starcie - plytka podnosila drugi kontekst TLS, zanim pierwszy sie ustal.
const unsigned long OTA_PIERWSZE_SPRAWDZENIE_MS = 5UL * 60UL * 1000UL;
const uint16_t OTA_HTTP_TIMEOUT_MS = 5000;
// Prog wolnej pamieci. Przy zywym WSS zostaje okolo 137 kB, wiec 90 kB nie
// przeszkadza normalnej pracy, a odcina probe aktualizacji wtedy, gdy drugiego
// kontekstu TLS po prostu nie ma z czego zbudowac.
const uint32_t OTA_MIN_WOLNEJ_PAMIECI = 90000;

// OTA приводить плату до тієї версії, що лежить на сервері — у БУДЬ-ЯКИЙ бік,
// бо порівняння йде на збіг, а не на "новіша". Для тестового білда, залитого
// по USB, це означає відкат через кілька секунд після старту.
// Свідомо не #define: макрос з таким іменем конфліктує в збірці Arduino.
//
// ZOSTAJE WLACZONE I TO JEST WAZNE. Czytniki stoja na 1.0.8 z dzialajacym OTA,
// wiec 1.0.9 dojdzie do nich bez USB. Gdyby kiedykolwiek wgrac na serwer bin
// zbudowany z false, wszystkie plytki stracilyby OTA na stale - kazda kolejna
// aktualizacja tylko z kablem, po kolei do kazdej. Leczenie panik polega na
// tym, JAK sprawdzamy (patrz checkForOTA), a nie na wylaczeniu sprawdzania.
const bool OTA_ENABLED = true;

// ===== Diagnostyka lacza =====
// Odpowiedz wolniejsza niz to trafia na SD: rosnace opoznienia tuz przed
// zerwaniem powiedza wiecej niz samo zerwanie.
const unsigned long ACK_SLOW_MS = 1000;

// Linia stanu: zasieg, czas pracy, liczniki zerwan.
const unsigned long STATUS_INTERVAL_MS = 60000;

// Zasieg probkowany co kilka sekund. Przy zerwaniu log dostaje cala ostatnia
// minute, wiec od razu widac, czy sygnal siadal, czy urwal sie w pelni mocy.
const unsigned long RSSI_PROBKA_MS = 5000;
const uint8_t RSSI_HISTORIA = 12;      // 12 x 5 s = ostatnia minuta

// Test po zerwaniu: ile czekamy na DNS i na otwarcie TCP do serwera.
const unsigned long DIAG_TCP_TIMEOUT_MS = 3000;

// Gdy lacze lezy dluzej, biblioteka probuje sie laczyc co 3 s. Bez tego limitu
// kazda nieudana proba to osobna linia i karta zapelnia sie w kwadrans.
const unsigned long DIAG_POWTORKA_MS = 30000;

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

// ===== Stan diagnostyki =====
// Rozdzielenie licznikow odpowiada na jedyne pytanie, ktore tu cos znaczy:
// czy padla siec WiFi (wtedy winny jest router/zasieg), czy gniazdo zamknelo
// sie przy zywej sieci (wtedy droga do serwera albo serwer).
unsigned long wsConnectedAt = 0;
unsigned long wsDrops = 0;
unsigned long wifiDrops = 0;
bool wifiWasUp = true;
unsigned long lastStatusAt = 0;
bool sdReady = false;

unsigned long lastAckAt = 0;        // kiedy ostatnio serwer cokolwiek odpowiedzial
unsigned long ackBrakow = 0;        // ile razy odpowiedz nie przyszla wcale
unsigned long wsNieudanychProb = 0; // nieudane proby polaczenia (nie zerwania)
unsigned long wsDownOd = 0;         // od kiedy lezy gniazdo
unsigned long ostatniLogProby = 0;  // limiter linii przy dlugiej awarii

// Zasieg z ostatniej minuty.
int8_t rssiHistoria[RSSI_HISTORIA];
uint8_t rssiIndeks = 0;
bool rssiPelna = false;
unsigned long ostatniaProbkaRssi = 0;

// Punkt dostepowy, do ktorego jestesmy przyczepieni. Zmiana BSSID przy tej
// samej nazwie sieci to roaming miedzy antenami - na hali typowa przyczyna
// zerwan, a od strony serwera nierozpoznawalna.
String ostatniBssid = "";

// Zdarzenia WiFi przychodza z innego watku niz loop(). Zapis na karte SD z
// callbacku to wspolny dostep do SPI - dlatego tu tylko odkladamy numer
// powodu, a linie do logu sklada loop().
volatile bool wifiZdarzenieDoLogu = false;
volatile uint8_t wifiPowodRozlaczenia = 0;

// Zerwanie sokieta rowniez zglasza biblioteka ze swojego kontekstu, a test
// lacza (DNS + TCP) blokuje na kilka sekund. Odkladamy go do loop().
volatile bool diagDoWykonania = false;
String diagPowod = "";

// Nazwy zdarzen WiFi z rdzenia Arduino-ESP32 3.x (tu zbudowane na 3.3.11).
// W rdzeniu 1.x nazywaly sie SYSTEM_EVENT_STA_DISCONNECTED i info.disconnected
// - gdyby ktos wrocil na tak stary rdzen, te dwie linie trzeba podmienic.
// Swiadomie bez #if defined(...): to stale wyliczeniowe, a nie makra, wiec
// preprocesor ich nie widzi i warunek zawsze wybralby zla galez.
#define PINOKIO_EV_WIFI_OFF ARDUINO_EVENT_WIFI_STA_DISCONNECTED
#define PINOKIO_POWOD(info) ((info).wifi_sta_disconnected.reason)

// Prototypy: setup() i loop() wolaja funkcje zdefiniowane nizej, a ten plik
// nie jest szkicem .ino, wiec Arduino nie dopisze ich samo.
void checkForOTA();
String wersjaNaSerwerze();
String serverOrigin();
void logLine(const String& tekst);
String kontekstSieci();
String historiaRssi();
void diagnostykaLacza(const String& powod);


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
String cfgSsid() {
  return (configLoaded && sd_WIFI_SSID.length()) ? sd_WIFI_SSID : String(WIFI_SSID);
}
String cfgPass() {
  return (configLoaded && sd_WIFI_PASS.length()) ? sd_WIFI_PASS : String(WIFI_PASS);
}
// Ktore ustawienia weszly z karty, a ktore z wbudowanych. Najczestsza cicha
// awaria w terenie to stara karta z innym SSID albo innym hostem - wtedy
// plytka laczy sie "nie tam" i w logu serwera po prostu jej nie ma.
String cfgZrodlo() {
  if (!configLoaded) return "wbudowane (brak config.txt na SD)";
  String z = "SD:";
  if (sd_WIFI_SSID.length())   z += " SSID";
  if (sd_WIFI_PASS.length())   z += " PASS";
  if (sd_DEVICE_ID.length())   z += " DEVICE_ID";
  if (sd_SERVER_HOST.length()) z += " HOST";
  if (sd_SERVER_PORT.length()) z += " PORT";
  if (z == "SD:") z += " (plik pusty)";
  return z;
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

// Powod rozlaczenia podany przez sterownik WiFi. To najwazniejsza liczba w
// calej diagnostyce: rozstrzyga, czy to my stracilismy punkt dostepowy, czy
// punkt dostepowy wyrzucil nas sam.
// Numery sa stale (802.11 + zakres 200+ od Espressif), wiec switch na liczbie
// jest odporniejszy na zmiany nazw w kolejnych wersjach rdzenia.
String powodWiFi(uint8_t kod) {
  const char* opis;
  switch (kod) {
    case 1:   opis = "nieokreslony"; break;
    case 2:   opis = "wygasla autoryzacja"; break;
    case 3:   opis = "AP wylogowal (deauth)"; break;
    case 4:   opis = "wygaslo powiazanie (brak ruchu do AP)"; break;
    case 5:   opis = "AP ma za duzo klientow"; break;
    case 6:   opis = "ramka od niezautoryzowanego"; break;
    case 7:   opis = "ramka od niepowiazanego"; break;
    case 8:   opis = "AP rozwiazal powiazanie (disassoc)"; break;
    case 9:   opis = "niezautoryzowany przy powiazaniu"; break;
    case 14:  opis = "blad MIC (szyfrowanie)"; break;
    case 15:  opis = "timeout 4-way handshake (zle haslo albo slaby sygnal)"; break;
    case 16:  opis = "timeout odnowienia klucza grupowego"; break;
    case 23:  opis = "odrzucenie przez 802.1X"; break;
    case 24:  opis = "odrzucony zestaw szyfrow"; break;
    case 200: opis = "BEACON TIMEOUT - przestalismy slyszec AP"; break;
    case 201: opis = "NIE ZNALEZIONO AP (poza zasiegiem / wylaczony)"; break;
    case 202: opis = "AUTH FAIL - odrzucone haslo"; break;
    case 203: opis = "ASSOC FAIL - AP odmowil powiazania"; break;
    case 204: opis = "HANDSHAKE TIMEOUT"; break;
    case 205: opis = "nieudane polaczenie"; break;
    case 206: opis = "AP zrestartowal licznik TSF"; break;
    case 207: opis = "ROAMING - przejscie na inny AP"; break;
    default:  opis = "inny"; break;
  }
  return String(kod) + " (" + opis + ")";
}

// Zdarzenie z watku WiFi. Tylko odlozenie numeru - zapis na SD robi loop().
void onWifiEvent(WiFiEvent_t zdarzenie, WiFiEventInfo_t info) {
  if (zdarzenie == PINOKIO_EV_WIFI_OFF) {
    wifiPowodRozlaczenia = PINOKIO_POWOD(info);
    wifiZdarzenieDoLogu = true;
  }
}

// Pelny opis tego, CZYM i GDZIE plytka byla podlaczona w chwili zdarzenia.
// Haslo celowo tylko dlugoscia: karta SD jedzie na hale i wraca przez rece
// kilku osob, a haslo do sieci w pliku tekstowym to gotowy wyciek. Dlugosc
// wystarcza, zeby wylapac najczestszy blad - puste albo obciete haslo.
String kontekstSieci() {
  String s;
  s += "SSID '" + cfgSsid() + "'";
  s += " haslo " + String(cfgPass().length()) + " znakow";
  s += " | zrodlo konfiguracji: " + cfgZrodlo();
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

// Zasieg z ostatniej minuty, od najstarszej probki. Spadek w ostatnich
// sekundach przed zerwaniem oznacza problem z zasiegiem; rowna linia przy
// mocnym sygnale oznacza, ze radio bylo zdrowe i padlo cos dalej.
String historiaRssi() {
  if (!rssiPelna && rssiIndeks == 0) return "brak probek";
  String s;
  uint8_t ile = rssiPelna ? RSSI_HISTORIA : rssiIndeks;
  for (uint8_t i = 0; i < ile; i++) {
    uint8_t idx = rssiPelna ? (rssiIndeks + i) % RSSI_HISTORIA : i;
    s += String(rssiHistoria[idx]);
    if (i + 1 < ile) s += " ";
  }
  return s + " dBm (co " + String(RSSI_PROBKA_MS / 1000) + "s, najstarsza pierwsza)";
}

// Test lacza po zdarzeniu. Blokuje do kilku sekund, dlatego wolany jest z
// loop() i tylko po zerwaniu - gniazdo jest juz zamkniete, wiec nie ma czego
// opoznic, a biblioteka i tak wraca do laczenia po 3 s.
void diagnostykaLacza(const String& powod) {
  logLine("DIAG (" + powod + ") " + kontekstSieci());
  logLine("DIAG zasieg: " + historiaRssi());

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

  IPAddress adres;
  unsigned long t0 = millis();
  bool dnsOk = WiFi.hostByName(host.c_str(), adres);
  // hostByName potrafi oddac true i wpisac 0.0.0.0. Poprzednia wersja szla
  // wtedy dalej, pukala w port 0.0.0.0:443 i obwiniala tunel: szesc werdyktow
  // "port nieosiagalny" z logow E-1 i E-2 bylo w rzeczywistosci padnietym DNS.
  if (dnsOk && adres == IPAddress(0, 0, 0, 0)) dnsOk = false;
  logLine("DIAG DNS " + host + " -> " + (dnsOk ? adres.toString() : String("BLAD"))
          + " w " + String(millis() - t0) + " ms");

  if (!dnsOk) {
    logLine("DIAG wniosek: WiFi zyje, ale nazwa serwera sie nie rozwiazuje -"
            " padl DNS albo wyjscie do internetu po stronie routera");
    return;
  }

  WiFiClient test;
  t0 = millis();
  // Samo otwarcie TCP, bez TLS: pytanie jest o droge do serwera, a nie o
  // certyfikat. Odpowiedz "otwarte" oznacza, ze warstwa transportowa zyje.
  bool tcpOk = test.connect(adres, cfgPort(), DIAG_TCP_TIMEOUT_MS);
  logLine("DIAG TCP " + adres.toString() + ":" + String(cfgPort()) + " -> "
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

// ===== WiFi check =====
void checkWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasUp) {
      wifiWasUp = true;
      logLine("WiFi WROCILO | " + kontekstSieci());
    }
    // Roaming: ta sama siec, inna antena. Od strony serwera to zwykle
    // zerwanie bez powodu, a tutaj widac, ze plytka przeskoczyla na inny AP.
    String bssid = WiFi.BSSIDstr();
    if (bssid.length() && bssid != ostatniBssid) {
      if (ostatniBssid.length()) {
        logLine("WiFi ZMIANA AP (roaming) " + ostatniBssid + " -> " + bssid
                + " | kanal " + String(WiFi.channel())
                + " | RSSI " + String(WiFi.RSSI()) + " dBm");
      }
      ostatniBssid = bssid;
    }
    return;
  }

  if (wifiWasUp) {
    wifiWasUp = false;
    wifiDrops++;
    // Powod jest juz w tej linii, wiec osobny wpis o zdarzeniu bylby duplikatem.
    wifiZdarzenieDoLogu = false;
    logLine("WiFi PADLO | powod " + powodWiFi(wifiPowodRozlaczenia)
            + " | zerwan WiFi=" + String(wifiDrops) + " WS=" + String(wsDrops));
    diagPowod = "po utracie WiFi";
    diagDoWykonania = true;
  }

  unsigned long now = millis();
  if (now - lastWifiCheck < WIFI_RECONNECT_INTERVAL) return;

  lastWifiCheck = now;
  WiFi.disconnect();

  String ssid = cfgSsid();
  String pass = cfgPass();
  WiFi.begin(ssid.c_str(), pass.c_str());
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
      if (wsDownOd) {
        logLine("WS WROCIL po " + String((millis() - wsDownOd) / 1000)
                + "s niedostepnosci | nieudanych prob " + String(wsNieudanychProb)
                + " | RSSI " + String(WiFi.RSSI()) + " dBm");
        wsDownOd = 0;
      } else {
        logLine("WS POLACZONY | " + kontekstSieci());
      }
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
        wsDownOd = millis();
        unsigned long trwalo = (millis() - wsConnectedAt) / 1000;
        String odAck = lastAckAt ? (String((millis() - lastAckAt) / 1000) + "s temu")
                                 : String("nigdy nie przyszla");
        // Stan WiFi w tej samej linii to caly sens diagnostyki: "WiFi OK"
        // znaczy, ze radio zylo, a padla droga do serwera albo serwer.
        logLine("WS ZERWANY po " + String(trwalo) + "s | WiFi "
                + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
                + " | ostatnia odpowiedz serwera " + odAck
                + " | zerwan WS=" + String(wsDrops) + " WiFi=" + String(wifiDrops)
                + " | bez odpowiedzi=" + String(ackBrakow));
        diagPowod = "po zerwaniu gniazda";
        diagDoWykonania = true;
      } else {
        wsNieudanychProb++;
        // Przy dluzszej awarii biblioteka probuje co 3 s. Pelna linia raz na
        // pol minuty opisuje stan, zamiast zasypywac karte identycznym tekstem.
        if (!ostatniLogProby || millis() - ostatniLogProby >= DIAG_POWTORKA_MS) {
          ostatniLogProby = millis();
          logLine("WS proba polaczenia nieudana (" + String(wsNieudanychProb)
                  + " z rzedu, lezy " + String(wsDownOd ? (millis() - wsDownOd) / 1000 : 0)
                  + "s) | " + kontekstSieci());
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
        // Na SD ida tylko odpowiedzi wolne albo dziwne: rosnace opoznienia sa
        // pierwszym objawem zatykajacego sie lacza.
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

// ===== WebSocket setup =====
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

  // Od tej chwili gniazdo "lezy" - inaczej nieudane proby zaraz po starcie
  // raportowalyby czas 0 s.
  wsDownOd = millis();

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

  // Nasluch zdarzen WiFi ZANIM zaczniemy sie laczyc: inaczej powod pierwszego
  // nieudanego polaczenia przepadnie, a to wlasnie on mowi, czy problem jest
  // w hasle, czy w zasiegu.
  WiFi.onEvent(onWifiEvent);

  // WiFi
  String ssid = cfgSsid();
  String pass = cfgPass();

  WiFi.begin(ssid.c_str(), pass.c_str());
  WiFi.setSleep(false); // вимкнути modem sleep → менша затримка радіо

  Serial.print("WiFi connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi connected");
  ostatniBssid = WiFi.BSSIDstr();

  // Zegar z NTP: bez niego log na SD ma tylko czas pracy plytki i nie da sie
  // go zestawic z logiem serwera. Strefa z regula DST, wiec zmiana czasu
  // zalatwia sie sama.
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 20 && time(nullptr) < 1700000000; i++) delay(100);

  logLine(String("=== START ") + FIRMWARE_VERSION + " | " + cfgDeviceId()
          + " | powod restartu: " + powodRestartu()
          + " | OTA " + (OTA_ENABLED ? "WLACZONE" : "WYLACZONE") + " ===");
  // Pelny kontekst zaraz pod startem: rano to pierwsza linia, ktora mowi, czy
  // plytka w ogole czytala wlasciwa karte i celowala we wlasciwy serwer.
  logLine("START siec: " + kontekstSieci());
  if (!sdReady) Serial.println("UWAGA: brak karty SD - log zostaje tylko na monitorze");

  // RFID (PN532)
  Wire.begin(SDA_PIN, SCL_PIN);
  nfc.begin();

  uint32_t version = nfc.getFirmwareVersion();
  if (!version) {
    Serial.println("PN532 not found!");
    logLine("START BLAD: PN532 nie odpowiada - czytnik nie bedzie dzialal");
    while (1);
  }

  nfc.SAMConfig();
  Serial.println("PN532 ready");

  // Zadnego OTA w setup(): pierwsze sprawdzenie robi loop() po pieciu minutach.
  lastOtaCheck = millis();
  if (!OTA_ENABLED) {
    Serial.println("OTA: ВИМКНЕНО — плата лишається на цій прошивці");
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
    // Przylozenie w trakcie przerwy w lacznosci po prostu przepada - i to jest
    // dokladnie to, co ludzie zglaszaja jako "czytnik nie zareagowal".
    // Dlatego kazde takie przylozenie zostawia slad w logu.
    logLine("PRZYLOZENIE STRACONE (brak WS) karta " + uid
            + " | WiFi " + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
            + " | gniazdo lezy " + String(wsDownOd ? (millis() - wsDownOd) / 1000 : 0) + "s");
    return;
  }
  String body = "{\"rfid\":\"" + uid + "\"}";
  webSocket.sendTXT(body);
}

// ===== Loop =====
void loop() {
  checkWiFi();

  // Rozlaczenie tak krotkie, ze checkWiFi() nie zdazyl go zobaczyc. Dla
  // gniazda wystarczajace, zeby padlo - wiec musi byc w logu.
  if (wifiZdarzenieDoLogu) {
    wifiZdarzenieDoLogu = false;
    logLine("WiFi krotkie rozlaczenie | powod " + powodWiFi(wifiPowodRozlaczenia)
            + " | polaczenie wrocilo samo | RSSI " + String(WiFi.RSSI()) + " dBm");
  }

  webSocket.loop(); // ОБОВʼЯЗКОВО: обслуговує сокет, heartbeat, reconnect

  // Test lacza po zdarzeniu. Blokuje kilka sekund, dlatego dopiero tutaj, a
  // nie w callbacku biblioteki.
  if (diagDoWykonania) {
    diagDoWykonania = false;
    diagnostykaLacza(diagPowod);
  }

  // Відкладений сигнал із WS-колбека.
  if (pendingBeepMs > 0) {
    int duration = pendingBeepMs;
    pendingBeepMs = 0;
    beep(duration);
  }

  // Відповіді немає — підтверджуємо хоча б сам скан.
  if (awaitingAck && (long)(millis() - ackDeadline) >= 0) {
    awaitingAck = false;
    ackBrakow++;
    // Brak odpowiedzi przy zywym sokiecie to pierwszy objaw zatykajacego sie
    // lacza - czesto widac go chwile przed zerwaniem.
    logLine("ACK BRAK po " + String(ACK_TIMEOUT_MS) + " ms | WS "
            + (wsConnected ? "ON" : "OFF")
            + " | WiFi " + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
            + " | RSSI " + String(WiFi.RSSI()) + " dBm"
            + " | bez odpowiedzi=" + String(ackBrakow));
    beep(BEEP_OK_MS);
  }

  // Probka zasiegu. Przy zerwaniu log dostaje cala ostatnia minute.
  if (millis() - ostatniaProbkaRssi >= RSSI_PROBKA_MS) {
    ostatniaProbkaRssi = millis();
    rssiHistoria[rssiIndeks] = (int8_t) WiFi.RSSI();
    rssiIndeks = (rssiIndeks + 1) % RSSI_HISTORIA;
    if (rssiIndeks == 0) rssiPelna = true;
  }

  // OTA: періодична перевірка оновлень
  unsigned long otaOdstep = otaPierwszeZrobione ? OTA_CHECK_INTERVAL
                                                : OTA_PIERWSZE_SPRAWDZENIE_MS;
  if (OTA_ENABLED && millis() - lastOtaCheck > otaOdstep) {
    checkForOTA();
  }

  // Linia stanu raz na minute. Rano to ona pokazuje, czy noc byla spokojna:
  // ciagly wzrost "WS od ..." znaczy jedno polaczenie przez cale osiem godzin.
  if (millis() - lastStatusAt >= STATUS_INTERVAL_MS) {
    lastStatusAt = millis();
    logLine("STATUS uptime " + String(millis() / 1000) + "s | WS "
            + (wsConnected ? "ON" : "OFF") + " od "
            + String(wsConnected ? (millis() - wsConnectedAt) / 1000 : 0) + "s"
            + " | WiFi " + (WiFi.status() == WL_CONNECTED ? "OK" : "PADLO")
            + " | RSSI " + String(WiFi.RSSI()) + " dBm"
            + " | AP " + WiFi.BSSIDstr() + " kanal " + String(WiFi.channel())
            + " | zerwan WS=" + String(wsDrops) + " WiFi=" + String(wifiDrops)
            + " | bez odpowiedzi=" + String(ackBrakow)
            + " | wolna pamiec " + String(ESP.getFreeHeap()) + " B");
  }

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

// Lekkie pytanie "co lezy na serwerze": kilkadziesiat bajtow zamiast calego
// obrazu. Pusty wynik znaczy, ze nie udalo sie zapytac - wtedy nie ruszamy
// ciezkiego pobierania, bo i tak nie wiemy, czy jest po co.
String wersjaNaSerwerze() {
  String url = serverOrigin() + String(OTA_VERSION_PATH);
  HTTPClient http;
  int kod = 0;
  String tresc;

  if (url.startsWith("https")) {
    WiFiClientSecure client;
    client.setInsecure();
    if (!http.begin(client, url)) return String();
    http.setConnectTimeout(OTA_HTTP_TIMEOUT_MS);
    http.setTimeout(OTA_HTTP_TIMEOUT_MS);
    kod = http.GET();
    if (kod == HTTP_CODE_OK) tresc = http.getString();
    http.end();
  } else {
    WiFiClient client;
    if (!http.begin(client, url)) return String();
    http.setConnectTimeout(OTA_HTTP_TIMEOUT_MS);
    http.setTimeout(OTA_HTTP_TIMEOUT_MS);
    kod = http.GET();
    if (kod == HTTP_CODE_OK) tresc = http.getString();
    http.end();
  }

  if (kod != HTTP_CODE_OK) {
    logLine("OTA pytanie o wersje nieudane (HTTP " + String(kod) + ")");
    return String();
  }

  // {"version":"1.0.9"} - recznie, zeby nie ciagnac parsera JSON dla jednego pola.
  int klucz = tresc.indexOf("\"version\"");
  if (klucz < 0) return String();
  int dwukropek = tresc.indexOf(':', klucz);
  if (dwukropek < 0) return String();
  int a = tresc.indexOf('"', dwukropek + 1);
  int b = (a < 0) ? -1 : tresc.indexOf('"', a + 1);
  if (a < 0 || b < 0) return String();
  return tresc.substring(a + 1, b);
}

// ===== OTA: завантажити й прошити активну версію з сервера =====
void checkForOTA() {
  if (WiFi.status() != WL_CONNECTED) return;

  lastOtaCheck = millis();
  otaPierwszeZrobione = true;

  // Drugi kontekst TLS obok zywego WSS to glowny podejrzany o paniki. Jesli
  // pamieci jest malo, lepiej odpuscic ten cykl niz zrestartowac czytnik.
  uint32_t wolne = ESP.getFreeHeap();
  if (wolne < OTA_MIN_WOLNEJ_PAMIECI) {
    logLine("OTA odlozone: wolnej pamieci " + String(wolne) + " B, prog "
            + String(OTA_MIN_WOLNEJ_PAMIECI) + " B");
    return;
  }

  String naSerwerze = wersjaNaSerwerze();
  if (naSerwerze.length() == 0) return;   // powod jest juz w logu
  logLine("OTA sprawdzenie: serwer " + naSerwerze + ", plytka " FIRMWARE_VERSION);
  if (naSerwerze == FIRMWARE_VERSION) return;   // nic do roboty, bez pobierania

  String url = serverOrigin() + String(OTA_DOWNLOAD_PATH);
  // Dopiero stad zaczyna sie blokujace pobieranie w tej samej petli, ktora
  // obsluguje sokiet - i tylko wtedy, gdy wersje naprawde sie roznia.
  logLine("OTA aktualizacja " FIRMWARE_VERSION " -> " + naSerwerze
          + " | wolna pamiec " + String(wolne) + " B");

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
      logLine("OTA NIEUDANE (" + String(httpUpdate.getLastError()) + "): "
              + httpUpdate.getLastErrorString());
      break;
    case HTTP_UPDATE_OK:
      Serial.println("OTA OK");
      break;
  }
}
