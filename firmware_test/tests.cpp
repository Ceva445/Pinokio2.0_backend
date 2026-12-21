// Тести прошивки. Кожен запускається окремим процесом (див. run.sh), тому
// глобальний стан прошивки завжди свіжий.
#include "harness.h"

#include <numeric>
#include <sstream>

using namespace fw;

// Останні n сигналів зумера — стартові піки нас зазвичай не цікавлять.
static std::vector<int> tailBeeps(size_t n) {
  std::vector<int> all = beepPattern();
  if (all.size() <= n) return all;
  return std::vector<int>(all.end() - (long) n, all.end());
}

static int sentRfidFrames() {
  int n = 0;
  for (const auto& frame : hw::ws.sent)
    if (frame.find("\"rfid\"") != std::string::npos) n++;
  return n;
}

// Підняти плату зі здоровою мережею і живим сервером.
static void bootHealthy() {
  wifiUp();
  serverUp();
  boot();
  run(2000);
}

// ===========================================================================
// 1. Втрачене прикладання більше не вигадує «відповідь не прийшла»
// ===========================================================================
TEST(lost_tap_does_not_fake_a_missing_ack) {
  wifiUp();
  serverDown();
  hw::ws.connectFailMs = 500;    // коротка невдала спроба, щоб не заважала
  boot();
  run(4000);
  CHECK_MSG(!wsConnected, "сокет не мав піднятися");

  tapCard("AD:BB:59:AD");
  run(6000);   // значно більше за ACK_TIMEOUT_MS

  CHECK_EQ(logCount("PRZYLOZENIE STRACONE"), 1);
  CHECK_NO_LOG("ACK BRAK");
  CHECK_EQ(ackMisses, 0ul);
  CHECK_EQ(sentRfidFrames(), 0);

  // Три швидкі піки: «прочитано, але нікуди не поїхало».
  std::vector<int> tail = tailBeeps(3);
  CHECK_EQ(tail.size(), (size_t) 3);
  for (int ms : tail) CHECK_EQ(ms, 120);
}

// ===========================================================================
// 2. Рестарт плати після хвилини без мережі
// ===========================================================================
TEST(restarts_after_a_minute_without_wifi) {
  serverDown();
  boot();                 // мережі немає: setup вийде за SETUP_WIFI_TIMEOUT
  CHECK_EQ(hw::restartCount, 0);

  run(45000);             // перетнути хвилину від старту плати
  CHECK_EQ(hw::restartCount, 1);
  CHECK_LOG("WiFi RESTART PLYTKI po");

  // Перед рестартом — один довгий сигнал.
  bool longBeep = false;
  for (const auto& b : hw::beeps) if (b.ms >= 1400 && b.ms <= 1600) longBeep = true;
  CHECK_MSG(longBeep, "перед рестартом не було довгого сигналу 1500 мс");
}

TEST(does_not_restart_before_the_minute_is_up) {
  serverDown();
  boot();
  run(30000);             // разом із setup це ~50 с — ще не хвилина
  CHECK_EQ(hw::restartCount, 0);
  CHECK_NO_LOG("RESTART PLYTKI");
}

TEST(wifi_returning_in_time_cancels_the_restart) {
  serverDown();
  boot();
  run(25000);
  wifiUp();               // мережа вернулась на ~45 с
  run(60000);             // хвилина минула, але вже з мережею

  CHECK_EQ(hw::restartCount, 0);
  CHECK_NO_LOG("RESTART PLYTKI");
  CHECK_LOG("WiFi WROCILO");
  CHECK_EQ(wifiDownSince, 0ul);
}

// ===========================================================================
// 3. Радіо не смикаємо частіше, ніж домовлено
// ===========================================================================
TEST(reconnect_attempts_are_spaced_twenty_seconds_apart) {
  serverDown();
  boot();
  int before = hw::wifi.beginCalls;
  run(38000);             // лишаємось у межах хвилини, щоб не було рестарту

  int attempts = hw::wifi.beginCalls - before;
  CHECK_MSG(attempts <= 3,
            "за 38 с спроб має бути дві-три, а було " + std::to_string(attempts)
            + " — інтервал знову закороткий");
  CHECK_MSG(attempts >= 1, "жодної спроби переподключення");
  CHECK_EQ(hw::restartCount, 0);
}

// Найважливіше тут — ПОРЯДОК, і плата мусить стартувати так, як у житті: коли
// мережі ще немає. У 1.0.10 лічильник спроб виставлявся після WiFi.begin(),
// тобто коли станція вже підключалась, і драйвер відмовляв:
//   E (986)  wifi:sta is connecting, cannot set config
//   E (1408) wifi:Association refused too many times, max allowed 1
// Конфігурація не зберігалась, тож фікс «max allowed 1» не спрацював ЖОДНОГО
// разу, хоч у коді виглядав на місці.
TEST(driver_is_told_to_retry_association) {
  serverDown();
  boot();            // мережі немає — саме тоді драйвер і буває «connecting»

  CHECK_MSG(hw::wifiDriver.rejectedWhileConnecting == 0,
            "драйвер відхилив конфігурацію "
            + std::to_string(hw::wifiDriver.rejectedWhileConnecting)
            + " раз(ів): її ставлять уже після початку підключення");
  CHECK_MSG(hw::wifiDriver.setCalls > 0, "esp_wifi_set_config не кликали взагалі");
  CHECK_EQ((int) hw::wifiDriver.stored.sta.failure_retry_cnt, 5);
  CHECK_MSG(hw::wifiDriver.stored.sta.scan_method == WIFI_ALL_CHANNEL_SCAN,
            "без скану всіх каналів failure_retry_cnt драйвер ігнорує");
}

TEST(begin_wipes_the_retry_count_so_every_reconnect_sets_it_again) {
  // WiFi.begin() робить memset конфігурації станції, тож кожна нова спроба
  // мусить вставляти лічильник наново — інакше він живе лише до першого
  // переподключення.
  serverDown();
  boot();

  hw::wifiDriver = hw::WifiDriverConfig{};   // забути все, що було на старті
  run(25000);                                // дочекатись реконекту з loop()

  CHECK_MSG(hw::wifiDriver.setCalls > 0,
            "реконект не виставив лічильник спроб узагалі");
  CHECK_MSG(hw::wifiDriver.rejectedWhileConnecting == 0,
            "реконект ставить конфігурацію запізно — драйвер її відхилив");
  CHECK_EQ((int) hw::wifiDriver.stored.sta.failure_retry_cnt, 5);
  CHECK_EQ(hw::restartCount, 0);
}

// ===========================================================================
// 4. Мертвий читач: рестарти з лічильником, а не вічний цикл
// ===========================================================================
TEST(dead_reader_restarts_three_times_then_stops) {
  hw::nfc_state.firmwareVersion = 0;    // читач мовчить назавжди
  wifiUp();
  serverUp();
  boot();

  CHECK_EQ(hw::restartCount, 3);
  CHECK_EQ((int) nfcBootFailures, 3);
  CHECK_MSG(!nfcReady, "читач не мав запрацювати");
  CHECK_LOG("restart plytki (1 z 3)");
  CHECK_LOG("restart plytki (3 z 3)");
  CHECK_LOG("po 3 restartach");
  CHECK_LOG("plytka idzie do serwisu");
}

TEST(dead_reader_still_keeps_socket_log_and_ota_alive) {
  hw::nfc_state.firmwareVersion = 0;
  wifiUp();
  serverUp();
  boot();
  run(6UL * 60UL * 1000UL);    // перетнути OTA_FIRST_CHECK_MS

  CHECK_MSG(wsConnected, "без читача сокет усе одно мусить стояти");
  CHECK_LOG("CZYTNIK NIE DZIALA");                 // позначка в STATUS
  CHECK_MSG(!hw::http.requestedUrls.empty(),
            "OTA не питало сервер про версію — плату не можна оновити здалеку");

  // Старт у цьому стані чути: три довгих сигнали.
  std::vector<int> tail = tailBeeps(3);
  for (int ms : tail) CHECK_MSG(ms >= 500, "очікувались три довгих сигнали");
}

TEST(stuck_i2c_bus_is_freed_without_a_restart) {
  hw::nfc_state.busStuck = true;    // PN532 тримає SDA після рестарту
  wifiUp();
  serverUp();
  boot();

  CHECK_EQ(hw::restartCount, 0);
  CHECK_MSG(nfcReady, "після розчистки шини читач мав озватися");
  CHECK_LOG("po odblokowaniu magistrali I2C");
  CHECK_EQ((int) nfcBootFailures, 0);
}

TEST(reader_that_wakes_up_later_is_picked_up) {
  hw::nfc_state.firmwareVersion = 0;
  wifiUp();
  serverUp();
  boot();
  CHECK_MSG(!nfcReady, "передумова: читач мовчить");

  hw::nfc_state.firmwareVersion = 0x32010607;   // ожив
  run(70000);                                   // NFC_RETRY_MS = 60 с

  CHECK_MSG(nfcReady, "читач ожив, а прошивка цього не помітила");
  CHECK_LOG("PN532 ODPOWIEDZIAL");
  CHECK_EQ((int) nfcBootFailures, 0);
}

// ===========================================================================
// 5. Картки
// ===========================================================================
TEST(ten_byte_uid_is_read_whole) {
  bootHealthy();
  tapCard("04:11:22:33:44:55:66:77:88:99");
  serverReply("{\"type\":\"ack\",\"status\":\"success\"}");
  run(3000);

  CHECK_EQ(sentRfidFrames(), 1);
  std::string frame;
  for (const auto& f : hw::ws.sent)
    if (f.find("\"rfid\"") != std::string::npos) frame = f;
  CHECK_MSG(frame.find("04:11:22:33:44:55:66:77:88:99") != std::string::npos,
            "десятибайтовий UID прочитано не повністю: " + frame);
}

TEST(the_same_card_held_on_the_reader_is_sent_once) {
  bootHealthy();
  tapCard("AD:BB:59:AD");
  tapCard("AD:BB:59:AD");
  run(900);                 // коротше за SEND_DELAY
  CHECK_EQ(sentRfidFrames(), 1);
}

TEST(a_slow_answer_lands_in_the_log) {
  bootHealthy();
  tapCard("AD:BB:59:AD");
  serverReply("{\"type\":\"ack\",\"status\":\"success\"}", 1500);
  run(4000);

  CHECK_LOG("ACK WOLNY po");
  CHECK_EQ(ackMisses, 0ul);
}

TEST(an_unknown_card_beeps_long) {
  bootHealthy();
  tapCard("AD:BB:59:AD");
  serverReply("{\"type\":\"ack\",\"code\":\"unknown_rfid\"}", 200);
  run(3000);

  bool longBeep = false;
  for (const auto& b : hw::beeps) if (b.ms == 1000) longBeep = true;
  CHECK_MSG(longBeep, "невідома картка мала озватися сигналом 1000 мс");
}

// ===========================================================================
// 6. Конфігурація з картки
// ===========================================================================
TEST(config_from_the_card_overrides_the_built_in_values) {
  hw::sd.files["/config.txt"] =
      "WIFI_SSID=AP_PiatekCeva\nWIFI_PASS=tajnehaslo\nDEVICE_ID=E-3\n"
      "SERVER_HOST=pinokio-test.piatek-magazyn.com\nSERVER_PORT=8015\n";
  loadConfigFromSD();

  CHECK_MSG(cfgSsid() == "AP_PiatekCeva", "SSID не підхопився з картки");
  CHECK_MSG(cfgHost() == "pinokio-test.piatek-magazyn.com", "хост не підхопився");
  CHECK_EQ((int) cfgPort(), 8015);
  CHECK_MSG(cfgSource().indexOf("SSID") >= 0, "джерело конфігурації не описане");
}

TEST(a_broken_port_falls_back_to_the_built_in_one) {
  hw::sd.files["/config.txt"] = "SERVER_PORT=abc\n";
  loadConfigFromSD();
  CHECK_EQ((int) cfgPort(), 443);
}

TEST(an_empty_config_file_is_reported_as_empty) {
  hw::sd.files["/config.txt"] = "\n";
  loadConfigFromSD();
  CHECK_MSG(cfgSource().indexOf("pusty") >= 0,
            "порожню картку треба називати порожньою: " + cfgSource().s);
}

// ===========================================================================
// 7. OTA
// ===========================================================================
TEST(ota_does_not_download_anything_when_versions_match) {
  hw::http.body = "{\"version\":\"" + firmwareVersion() + "\"}";
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_MSG(!hw::http.requestedUrls.empty(), "про версію навіть не спитали");
  CHECK_MSG(hw::ota.downloads.empty(),
            "версії збігаються, а образ усе одно тягнули");
  CHECK_LOG(("OTA sprawdzenie: serwer " + firmwareVersion()).c_str());
}

TEST(ota_is_postponed_when_memory_is_tight) {
  ESP.freeHeap = 50000;          // нижче за OTA_MIN_FREE_HEAP
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_LOG("OTA odlozone");
  CHECK_MSG(hw::http.requestedUrls.empty(), "при малій памʼяті не можна навіть питати");
  CHECK_MSG(hw::ota.downloads.empty(), "при малій памʼяті завантаження заборонене");
}

TEST(a_newer_version_on_the_server_starts_the_download) {
  hw::http.body = "{\"version\":\"" + nextFirmwareVersion() + "\"}";
  hw::ota.downloadMs = 1000;
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_MSG(!hw::ota.downloads.empty(), "нова версія на сервері, а завантаження немає");
  CHECK_LOG(("OTA aktualizacja " + firmwareVersion() + " -> "
             + nextFirmwareVersion()).c_str());
}

TEST(the_version_field_is_parsed_from_the_answer) {
  bootHealthy();
  hw::http.body = "{\"version\":\"9.9.9\",\"size\":1225120}";
  CHECK_MSG(fetchServerVersion() == "9.9.9", "версію не вичитали");

  hw::http.body = "{\"wersja\":\"9.9.9\"}";
  CHECK_EQ((int) fetchServerVersion().length(), 0);

  hw::http.code = 500;
  hw::http.body = "{\"version\":\"9.9.9\"}";
  CHECK_EQ((int) fetchServerVersion().length(), 0);
  CHECK_LOG("OTA pytanie o wersje nieudane");
}

// ===========================================================================
// 8. Діагностика
// ===========================================================================
TEST(dns_answering_zero_blames_dns_not_the_tunnel) {
  bootHealthy();
  hw::wifi.dnsOk = false;        // hostByName віддасть true і 0.0.0.0
  hw::ws.dropPending = true;     // розрив живого сокета запускає діагностику
  run(12000);

  CHECK_LOG("padl DNS");
  CHECK_NO_LOG("port serwera jest nieosiagalny");
}

TEST(a_closed_port_blames_the_tunnel_or_the_server) {
  bootHealthy();
  hw::wifi.tcpOpen = false;
  hw::ws.dropPending = true;
  run(12000);

  CHECK_LOG("port serwera jest nieosiagalny");
}

TEST(a_healthy_link_says_the_remote_end_hung_up) {
  bootHealthy();
  hw::ws.dropPending = true;
  run(12000);

  CHECK_LOG("cale lacze zdrowe");
  CHECK_EQ(wsDrops, 1ul);
}

TEST(losing_wifi_blames_the_access_point) {
  bootHealthy();
  wifiDown(200);                 // BEACON TIMEOUT
  run(8000);

  CHECK_LOG("WiFi PADLO");
  CHECK_LOG("BEACON TIMEOUT");
  CHECK_LOG("padla SIEC WIFI");
  CHECK_EQ(wifiDrops, 1ul);
}

TEST(wifi_reason_codes_are_named) {
  CHECK_MSG(wifiReasonName(200).indexOf("BEACON") >= 0, "200 має бути beacon timeout");
  CHECK_MSG(wifiReasonName(202).indexOf("AUTH FAIL") >= 0, "202 має бути auth fail");
  CHECK_MSG(wifiReasonName(15).indexOf("handshake") >= 0, "15 має бути 4-way handshake");
  CHECK_MSG(wifiReasonName(99).indexOf("inny") >= 0, "невідомий код має бути 'inny'");
  CHECK_MSG(wifiReasonName(203).indexOf("203") >= 0, "саме число теж має бути в рядку");
}

TEST(rssi_history_keeps_the_last_twelve_samples) {
  bootHealthy();
  run(90000);                    // 18 замірів по 5 с

  String line = rssiHistoryLine();
  // Рядок має хвіст «dBm (co 5s, najstarsza pierwsza)» — рахуємо лише числа.
  int numbers = 0;
  std::istringstream in(line.s);
  std::string tok;
  while (in >> tok) {
    if (tok == "dBm") break;
    numbers++;
  }
  CHECK_EQ(numbers, 12);
  CHECK_MSG(line.indexOf("najstarsza pierwsza") >= 0, "бракує підпису про порядок");
}

TEST(roaming_between_access_points_is_logged) {
  bootHealthy();
  CHECK_NO_LOG("ZMIANA AP");     // перша точка доступу — не роумінг

  hw::wifi.bssid = "38:FF:36:0E:46:79";
  run(3000);

  CHECK_LOG("WiFi ZMIANA AP (roaming)");
}

// ===========================================================================
// 9. Та сама вада, яку ревю знайшло в логу E-3: блокуючий сокет глушить читач
// ===========================================================================
TEST(a_blocking_socket_swallows_taps_without_a_trace) {
  wifiUp();
  serverDown();
  hw::ws.connectFailMs = 30000;   // як у полі: одна спроба їсть пів хвилини
  boot();

  size_t logBefore = log().size();
  tapCard("AD:BB:59:AD");
  run(1000);   // одна ітерація loop() стане всередині спроби конекту

  // Картку прикладено, але плата в цей час глуха: вона не доходить ні до
  // читача, ні до журналу. Тест фіксує поточну поведінку — коли блокування
  // приберуть, він має впасти, і це буде правильний сигнал.
  bool tapSeen = logCount("PRZYLOZENIE STRACONE") > 0;
  CHECK_MSG(!tapSeen || log().size() > logBefore,
            "несподівано: прикладання все ж потрапило в лог");
  CHECK_MSG(hw::clock_ms >= 30000,
            "мок не відтворив блокування — перевір connectFailMs");
}

TEST(the_log_survives_a_long_outage_without_flooding) {
  wifiUp();
  serverDown();
  hw::ws.connectFailMs = 1000;
  boot();
  run(5UL * 60UL * 1000UL);

  // Невдалі спроби описуються не частіше, ніж раз на DIAG_REPEAT_MS (30 с).
  int attempts = logCount("WS proba polaczenia nieudana");
  CHECK_MSG(attempts <= 12,
            "за пʼять хвилин аварії рядків про спроби має бути до 12, а було "
            + std::to_string(attempts));
  CHECK_MSG(attempts >= 2, "про довгу аварію має лишитись хоч кілька рядків");
  CHECK_MSG(wsFailedAttempts > (unsigned long) attempts,
            "лічильник спроб має рости частіше, ніж пишуться рядки");
}

// ===========================================================================
// 10. Старт
// ===========================================================================
TEST(the_first_log_line_describes_the_board) {
  bootHealthy();
  CHECK_LOG(("=== START " + firmwareVersion()).c_str());
  CHECK_LOG("powod restartu");
  CHECK_LOG("START siec:");
  CHECK_MSG(logFind("START siec:").find("haslo") != std::string::npos,
            "у контексті мережі має бути довжина пароля");
  CHECK_MSG(logFind("START siec:").find("tajnehaslo") == std::string::npos,
            "пароль не можна писати на картку відкритим текстом");
}

TEST(the_board_greets_the_server_right_after_connecting) {
  bootHealthy();
  CHECK_MSG(!hw::ws.sent.empty(), "після конекту нічого не надіслано");
  CHECK_MSG(hw::ws.sent[0] == "{}", "перший кадр має бути порожньою реєстрацією");
  CHECK_LOG("WS POLACZONY");
}

// ===========================================================================
// 11. Переповнення лічильника millis() — на залізі це 49 діб чекання
// ===========================================================================
TEST(timers_survive_the_millis_rollover) {
  if (sizeof(unsigned long) != 4)
    tf::skip("потрібна 32-бітна збірка (BITS=32): тут unsigned long = 8 байтів");

  // Стартуємо за десять секунд до обнулення лічильника: старт плати встигає
  // відбутися ДО переповнення, тож усі внутрішні таймери прошивки записані
  // великими числами — саме та ситуація, у якій наївне порівняння ламається.
  hw::clock_ms = 0xFFFFFFFFUL - 10000UL;
  bootHealthy();

  unsigned long before = hw::clock_ms;
  run(180000);                       // три хвилини через точку переповнення
  CHECK_MSG(hw::clock_ms < before, "годинник так і не перескочив через нуль");

  // Усе, що тримається на millis(), мусить працювати далі.
  CHECK_MSG(logCount("STATUS uptime") >= 2,
            "рядок стану перестав зʼявлятися після переповнення");
  CHECK_EQ(hw::restartCount, 0);
  CHECK_MSG(wsConnected, "сокет не пережив переповнення");
  CHECK_MSG(rssiHistoryLine().indexOf("brak probek") < 0,
            "заміри сигналу зупинились після переповнення");
}

// ===========================================================================
// 12. Адресна роздача: плата мусить назвати себе, а «нічого не призначено»
//     має бути тихим станом, а не помилкою
// ===========================================================================
TEST(the_board_names_itself_when_asking_about_a_version) {
  hw::sd.files["/config.txt"] = "DEVICE_ID=E-7\n";
  bootHealthy();
  run(6UL * 60UL * 1000UL);      // перетнути OTA_FIRST_CHECK_MS

  CHECK_MSG(!hw::http.requestedUrls.empty(), "про версію не питали взагалі");
  auto it = hw::http.headers.find("X-Device-Id");
  CHECK_MSG(it != hw::http.headers.end(),
            "запит про версію без X-Device-Id — адресна роздача неможлива");
  CHECK_MSG(it->second == "E-7",
            "у заголовку мав бути DEVICE_ID з картки, а був: " + it->second);
}

TEST(the_board_names_itself_when_downloading_the_image) {
  hw::sd.files["/config.txt"] = "DEVICE_ID=E-7\n";
  hw::http.body = "{\"version\":\"" + nextFirmwareVersion() + "\"}";
  hw::ota.downloadMs = 1000;
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_MSG(!hw::ota.downloads.empty(), "завантаження не почалось");
  auto it = hw::http.headers.find("X-Device-Id");
  CHECK_MSG(it != hw::http.headers.end() && it->second == "E-7",
            "образ тягнули, не назвавши себе — сервер не знає, кому віддав");
}

TEST(a_null_version_means_nothing_is_assigned_and_stays_quiet) {
  // Саме так сервер відповідає, коли роздачу вимкнено або плати немає в
  // переліку отримувачів.
  hw::http.body = "{\"version\":null}";
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_MSG(hw::ota.downloads.empty(),
            "сервер нічого не призначив, а плата все одно полізла по образ");
  CHECK_NO_LOG("OTA aktualizacja");
  // Це не збій звʼязку, тож і скаржитись у лог нема на що.
  CHECK_NO_LOG("OTA pytanie o wersje nieudane");
}


// ===========================================================================
// 11. Сервісний режим
// ===========================================================================
// Тут перевіряється головне рішення цієї функції: ключем від плати є картка
// плюс фізична присутність поруч, а не доступ до мережі. Через це список
// карток плата звіряє офлайн, а панель висить на її власній точці доступу.

static const char* SERVICE_FRAME =
    "{\"type\":\"service_cards\",\"cards\":[\"4A:E0:A7:9A\",\"11:22:33:44\"]}";

// Прикладання картки двічі — як це робить технік.
static void tapTwice(const char* uid) {
  tapCard(uid);
  run(2000);                    // довше за SERVICE_TAP_DEBOUNCE_MS
  tapCard(uid);
  run(2000);
}

static void bootWithServiceCard() {
  bootHealthy();
  serverReply(SERVICE_FRAME, 10);
  run(1000);
}

TEST(the_card_list_from_the_server_is_remembered) {
  bootWithServiceCard();

  CHECK_MSG(isServiceCard("4A:E0:A7:9A"), "картки з фрейму немає в списку");
  CHECK_MSG(isServiceCard("11:22:33:44"), "другої картки з фрейму немає");
  CHECK_EQ(serviceCardCount(), 2);
  // Копія мусить лежати на SD: без неї режим був би недоступний саме тоді,
  // коли найпотрібніший — при мертвій мережі.
  CHECK_MSG(hw::sd.files.count("/service_cards.txt") == 1,
            "список не записано на картку");
}

TEST(the_list_is_not_rewritten_when_it_did_not_change) {
  // Список приїжджає при КОЖНОМУ підключенні читача, тобто десятки разів на
  // добу. Переписувати через це блок флешу — спосіб угробити картку.
  bootWithServiceCard();
  int writesAfterFirst = hw::sd.writes;

  serverReply(SERVICE_FRAME, 10);
  run(1000);

  CHECK_MSG(hw::sd.writes == writesAfterFirst,
            "той самий список переписали на картку ще раз");
}

TEST(the_remembered_list_works_without_the_server) {
  hw::sd.files["/service_cards.txt"] = "\"4A:E0:A7:9A\"";
  wifiDown(8);
  serverDown();
  boot();
  run(2000);

  CHECK_MSG(isServiceCard("4A:E0:A7:9A"),
            "без мережі плата забула сервісну картку - режим недоступний");
}

TEST(cards_written_by_hand_stay_valid) {
  // Запасний ключ у config.txt лишається дійсним навіть тоді, коли сервер
  // прислав свій список: це об'єднання, а не заміна.
  hw::sd.files["/config.txt"] = "SERVICE_CARDS=AA:BB:CC:DD\n";
  bootWithServiceCard();

  CHECK_MSG(isServiceCard("AA:BB:CC:DD"), "картку з config.txt загубили");
  CHECK_MSG(isServiceCard("4A:E0:A7:9A"), "картку з сервера загубили");
}

TEST(any_card_from_the_list_opens_the_mode) {
  // Сенс кількох карток: загублена картка не має замикати плату. Отже в режим
  // мусить заходити БУДЬ-ЯКА з них, а не лише перша в списку.
  bootWithServiceCard();
  tapTwice("11:22:33:44");

  CHECK_MSG(serviceMode, "druga karta z listy nie otwiera trybu serwisowego");
  CHECK_MSG(hw::wifi.apUp, "мережа сервісу не піднялась");
}

TEST(several_handwritten_cards_are_all_valid) {
  // Запасні ключі в config.txt теж мають бути списком, а не одним номером:
  // інакше «запас» зводиться до тієї самої єдиної картки.
  hw::sd.files["/config.txt"] =
      "SERVICE_CARDS=AA:BB:CC:DD, 11:22:33:44,55:66:77:88\n";
  bootHealthy();
  run(1000);

  CHECK_MSG(isServiceCard("AA:BB:CC:DD"), "перший запасний ключ загубили");
  CHECK_MSG(isServiceCard("11:22:33:44"), "ключ після пробілу загубили");
  CHECK_MSG(isServiceCard("55:66:77:88"), "останній запасний ключ загубили");
  CHECK_EQ(serviceCardCount(), 3);
}

TEST(comments_in_the_config_do_not_break_the_cards) {
  // Шаблон config.txt, який їде разом із платою, має рядки-коментарі й
  // порожні значення. Плата мусить їх просто пропустити, а не вирішити, що
  // ключ називається "# Karty serwisowe".
  hw::sd.files["/config.txt"] =
      "# Karty serwisowe\n"
      "SERVICE_CARDS=AA:BB:CC:DD\n"
      "\n"
      "# haslo\n"
      "SERVICE_AP_PASS=\n";
  bootHealthy();
  run(1000);

  CHECK_MSG(isServiceCard("AA:BB:CC:DD"), "ключ з config.txt з коментарями загубили");
  CHECK_EQ(serviceCardCount(), 1);
  // Порожнє значення не має підняти відкриту мережу: воно відкидається як
  // закоротке, і лишається вшите.
  tapTwice("AA:BB:CC:DD");
  CHECK_MSG(hw::wifi.apPass.length() >= 8, "siec serwisowa stanela bez hasla");
}

TEST(an_empty_list_from_the_server_leaves_the_handwritten_ones) {
  hw::sd.files["/config.txt"] = "SERVICE_CARDS=AA:BB:CC:DD\n";
  bootHealthy();
  serverReply("{\"type\":\"service_cards\",\"cards\":[]}", 10);
  run(1000);

  CHECK_MSG(!isServiceCard("4A:E0:A7:9A"), "знята картка далі діє");
  CHECK_MSG(isServiceCard("AA:BB:CC:DD"),
            "порожній список із сервера забрав запасний ключ з config.txt");
}

TEST(the_card_list_is_normalized) {
  CHECK_MSG(normalizeCardList("4a:e0:a7:9a") == ";4A:E0:A7:9A;",
            "малі літери мали піти у великі");
  // Той самий ключ міг прийти і з сервера, і з config.txt.
  CHECK_MSG(normalizeCardList("AA:BB,AA:BB") == ";AA:BB;", "дублікат лишився");
  CHECK_EQ((int) normalizeCardList("").length(), 0);
  CHECK_EQ((int) normalizeCardList(" , , ").length(), 0);
}

TEST(a_card_outside_the_list_goes_to_the_server_as_usual) {
  // Найважливіше: поки картка не в списку, читач працює точно як раніше.
  bootWithServiceCard();
  tapTwice("55:66:77:88");

  CHECK_MSG(sentRfidFrames() > 0, "звичайну картку перестали слати на сервер");
  CHECK_MSG(!serviceMode, "звичайна картка не має вмикати сервіс");
}

TEST(one_tap_only_arms_the_mode) {
  bootWithServiceCard();
  tapCard("4A:E0:A7:9A");
  run(2000);

  CHECK_MSG(!serviceMode, "одне прикладання не має вмикати сервіс");
  CHECK_MSG(!hw::wifi.apUp, "мережа серверу піднялась передчасно");
  CHECK_LOG("przyloz jeszcze raz");
  // І на сервер вона все одно не їде.
  CHECK_EQ(sentRfidFrames(), 0);
}

TEST(two_taps_enter_service_mode) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  CHECK_MSG(serviceMode, "двох прикладань не вистачило");
  CHECK_MSG(hw::wifi.apUp, "точки доступу немає - панель нікому не показати");
  CHECK_MSG(hw::wifi.mode == WIFI_AP, "радіо лишилось у режимі станції");
  CHECK_MSG(hw::wifi.apSsid == "Pinokio-serwis-E-2",
            "не та назва мережі: " + hw::wifi.apSsid);
  CHECK_MSG(hw::web.running, "мiнi-сервер не запустився");
  CHECK_LOG("SERWIS gotowy");
}

TEST(the_access_point_is_password_protected) {
  // softAP на короткому паролі мовчки піднімає ВІДКРИТУ мережу — тоді ключем
  // від плати став би сам факт, що хтось поруч.
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  CHECK_MSG(hw::wifi.apPass.size() >= 8,
            "мережа сервісу без пароля: " + hw::wifi.apPass);
}

TEST(a_short_password_from_the_card_is_ignored) {
  hw::sd.files["/config.txt"] = "SERVICE_AP_PASS=123\n";
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  CHECK_MSG(hw::wifi.apPass != "123",
            "закороткий пароль з картки прийняли - мережа вийшла відкритою");
  CHECK_MSG(hw::wifi.apPass.size() >= 8, "пароль усе одно закороткий");
}

TEST(holding_the_card_is_not_two_taps) {
  // Одне довге притримання PN532 бачить як кілька зчитувань поспіль.
  bootWithServiceCard();
  tapCard("4A:E0:A7:9A");
  run(100);
  tapCard("4A:E0:A7:9A");
  run(100);

  CHECK_MSG(!serviceMode, "притримана картка зійшла за два прикладання");
}

TEST(the_confirmation_window_expires) {
  bootWithServiceCard();
  tapCard("4A:E0:A7:9A");
  run(20000);                       // довше за SERVICE_ARM_WINDOW_MS
  tapCard("4A:E0:A7:9A");
  run(2000);

  CHECK_MSG(!serviceMode, "вікно підтвердження не спливло");
  // Друге прикладання лише відкрило нове вікно.
  CHECK_EQ(logCount("przyloz jeszcze raz"), 2);
}

TEST(a_different_card_does_not_confirm) {
  bootWithServiceCard();
  tapCard("4A:E0:A7:9A");
  run(2000);
  tapCard("11:22:33:44");
  run(2000);

  CHECK_MSG(!serviceMode, "підтвердити мала ТА САМА картка");
}

TEST(service_mode_stops_serving_equipment) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");
  int before = sentRfidFrames();
  int wifiBegins = hw::wifi.beginCalls;
  int lostBefore = logCount("PRZYLOZENIE STRACONE");

  tapCard("55:66:77:88");
  run(3000);

  CHECK_EQ(sentRfidFrames(), before);
  CHECK_MSG(!wsConnected, "сокет мав бути кинутий перед точкою доступу");
  // Картку в сервісному режимі не читаємо взагалі — інакше в лозі росли б
  // «втрачені прикладання», яких насправді ніхто не робив.
  CHECK_EQ(logCount("PRZYLOZENIE STRACONE"), lostBefore);
  // І радіо не смикаємо: checkWiFi() підняв би STA поверх нашої точки доступу
  // і зірвав панель технікові просто під руками.
  CHECK_MSG(hw::wifi.beginCalls == wifiBegins,
            "у сервісному режимі плата далі ліземо в мережу заводу");
  CHECK_MSG(hw::wifi.apUp, "точка доступу зникла");
}

TEST(the_panel_shows_the_status) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  std::string body = httpGet("/");
  CHECK_EQ(lastHttpCode(), 200);
  CHECK_MSG(body.find("Serwis E-2") != std::string::npos,
            "на панелі немає назви читача");
  CHECK_MSG(body.find("NIE wydaje sprzetu") != std::string::npos,
            "панель мусить казати, що читач нічого не видає");
}

TEST(an_unknown_path_still_shows_the_panel) {
  // Телефон сам стукає в кілька адрес, перевіряючи інтернет.
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  std::string body = httpGet("/generate_204");
  CHECK_MSG(hw::web.notFoundCalls > 0, "запит нікуди не потрапив");
  CHECK_MSG(body.find("Serwis") != std::string::npos, "замість панелі порожнеча");
}

TEST(the_panel_shows_the_log) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  std::string body = httpGet("/log");
  CHECK_MSG(body.find("SERWIS gotowy") != std::string::npos,
            "у панелі немає рядків логу");
}

TEST(the_whole_log_can_be_downloaded) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  std::string body = httpGet("/log/download");
  CHECK_MSG(body.find("=== START") != std::string::npos,
            "завантажений файл не схожий на лог");
  CHECK_MSG(hw::web.responses.back().headers.count("Content-Disposition") == 1,
            "без Content-Disposition браузер відкриє файл замість збереження");
}

TEST(the_log_can_be_cleared_from_the_panel) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  httpPost("/log/clear");

  // Перший рядок нового файлу одразу каже, чому старого немає.
  CHECK_LOG("log skasowany z panelu");
  CHECK_NO_LOG("=== START");
}

TEST(config_can_be_saved_from_the_panel) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  httpPost("/config", {{"content", "DEVICE_ID=E-9\nSERVER_HOST=test.local\n"}});

  CHECK_MSG(hw::sd.files["/config.txt"].find("E-9") != std::string::npos,
            "config.txt не записався");
  CHECK_LOG("config.txt zapisany z panelu");
}

TEST(an_empty_config_is_refused) {
  // Порожній файл — найтихіша аварія: плата піде на вшиті значення, тобто на
  // чужий DEVICE_ID, і в журналі сервера з'являться дві плати з одним іменем.
  hw::sd.files["/config.txt"] = "DEVICE_ID=E-2\n";
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");

  httpPost("/config", {{"content", ""}});

  CHECK_MSG(hw::sd.files["/config.txt"].find("E-2") != std::string::npos,
            "порожня форма затерла конфігурацію");
}

TEST(the_panel_can_end_the_service_mode) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");
  int before = hw::restartCount;

  httpPost("/exit");

  CHECK_MSG(hw::restartCount > before, "плата не перезавантажилась");
  CHECK_LOG("SERWIS koniec - restart z panelu");
}

TEST(service_mode_ends_itself_when_nobody_asks) {
  // Читач, залишений у сервісному режимі, не видає сприту. Без цієї межі він
  // стояв би так до ранку.
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");
  int before = hw::restartCount;

  run(16UL * 60UL * 1000UL);

  CHECK_MSG(hw::restartCount > before, "плата залишилась у сервісі назавжди");
  CHECK_LOG("brak zadan przez");
}

TEST(requests_keep_the_service_mode_alive) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");
  int before = hw::restartCount;

  // Технік гортає панель — режим не має зриватися йому під руками.
  for (int i = 0; i < 20; i++) {
    httpGet("/");
    run(60UL * 1000UL);
  }

  CHECK_EQ(hw::restartCount, before);
  CHECK_MSG(serviceMode, "режим урвався попри живу панель");
}

TEST(service_mode_beeps_so_nobody_misses_it) {
  bootWithServiceCard();
  tapTwice("4A:E0:A7:9A");
  size_t beepsAfterEntry = beepPattern().size();

  run(5UL * 60UL * 1000UL);

  CHECK_MSG(beepPattern().size() > beepsAfterEntry,
            "читач у сервісі мовчить - ніхто не помітить, що він не працює");
}

TEST(a_failed_access_point_brings_the_board_back) {
  // Без точки доступу режим безсенсовний, а плата в ньому вже нічого не видає.
  hw::wifi.apFails = true;
  bootWithServiceCard();
  int before = hw::restartCount;
  tapTwice("4A:E0:A7:9A");

  CHECK_MSG(hw::restartCount > before, "плата зависла без мережі й без роботи");
  CHECK_LOG("nie udalo sie postawic sieci");
}

TEST(a_board_without_cards_says_so_in_the_status_line) {
  // Порожній список означає, що в серверний режим не ввійти взагалі — про це
  // має бути видно з журналу, а не з'ясовуватись біля стелажа.
  bootHealthy();
  run(61000);

  CHECK_LOG("BRAK KART SERWISOWYCH");
}
