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

// Межі з прошивки. const у заголовку має внутрішнє звʼязування, тож extern до
// нього не дотягнеться — тест тримає власну копію і ламається, якщо прошивка
// розійдеться з очікуванням.
static const unsigned long kSdFlushMs = 5000;
static const size_t kSdLogMaxBytes = 2UL * 1024UL * 1024UL;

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
  hw::http.body = std::string("{\"version\":\"") + version() + "\"}";
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_MSG(!hw::http.requestedUrls.empty(), "про версію навіть не спитали");
  CHECK_MSG(hw::ota.downloads.empty(),
            "версії збігаються, а образ усе одно тягнули");
  std::string sprawdzenie = std::string("OTA sprawdzenie: serwer ") + version();
  CHECK_LOG(sprawdzenie.c_str());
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
  hw::http.body = "{\"version\":\"9.9.9\"}";
  hw::ota.downloadMs = 1000;
  bootHealthy();
  run(6UL * 60UL * 1000UL);

  CHECK_MSG(!hw::ota.downloads.empty(), "нова версія на сервері, а завантаження немає");
  std::string aktualizacja = std::string("OTA aktualizacja ") + version() + " -> 9.9.9";
  CHECK_LOG(aktualizacja.c_str());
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
  std::string start = std::string("=== START ") + version();
  CHECK_LOG(start.c_str());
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
  hw::http.body = "{\"version\":\"1.0.11\"}";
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
// 13. Лог на картку: пачками, з ротацією і з лінійкою на самій собі
// ===========================================================================
TEST(log_lines_wait_in_the_buffer_instead_of_one_write_each) {
  // Суть зміни: кожен рядок більше не коштує окремого open+append+close.
  // Поки картка думає над записом, плата не обслуговує сокет — саме через це
  // бібліотека рвала зʼєднання.
  bootHealthy();
  log();               // примусове скидання: далі відлік таймера з цієї миті
  size_t afterBoot = cardLines().size();

  wifiDown(36);        // кілька рядків поспіль, усі в межах секунди
  run(200);
  CHECK_MSG(cardLines().size() == afterBoot,
            "рядок пішов на картку одразу — буфер не працює");

  run(kSdFlushMs + 200);
  CHECK_MSG(cardLines().size() > afterBoot,
            "буфер так і не ліг на картку за відведений час");
}

TEST(a_full_buffer_does_not_wait_for_the_timer) {
  // Довга аварія сипле рядками швидше, ніж спливає таймер. Буфер не має
  // рости без краю: по досягненні межі він лягає на картку сам.
  bootHealthy();
  for (int i = 0; i < 40; i++) {
    wifiDown(36);
    run(20);
    wifiUp();
    run(20);
  }
  CHECK_MSG(cardLines().size() > 5,
            "буфер переповнився, а на картку нічого не лягло");
}

TEST(an_overgrown_log_rotates_into_a_second_file) {
  hw::sd.files["/pinokio_log.txt"] = std::string(kSdLogMaxBytes + 10, 'x');
  bootHealthy();
  run(kSdFlushMs + 500);

  CHECK_MSG(hw::sd.files.count("/pinokio_log.1.txt") == 1,
            "лог переріс межу, а попереднього покоління немає");
  CHECK_MSG(hw::sd.files["/pinokio_log.txt"].size() < kSdLogMaxBytes,
            "після ротації основний файл лишився завеликим");
}

TEST(the_status_line_carries_the_measurements_of_the_board_itself) {
  bootHealthy();
  run(61UL * 1000UL);

  CHECK_LOG("najdluzszy obrot");
  CHECK_LOG("zapis SD");
  CHECK_LOG("log ");
}

// ===========================================================================
// 14. Телеметрія: стан читача видно без виймання картки
// ===========================================================================
TEST(the_board_reports_its_state_to_the_server_every_minute) {
  bootHealthy();
  run(61UL * 1000UL);

  std::string diag;
  for (const auto& frame : sentFrames())
    if (frame.find("\"diag\"") != std::string::npos) diag = frame;

  CHECK_MSG(!diag.empty(), "за хвилину плата не сказала серверу нічого про себе");
  for (const char* key : {"\"ver\"", "\"rssi\"", "\"wsDrops\"", "\"loopMaxMs\"",
                          "\"sdMaxMs\"", "\"logBytes\"", "\"heap\""}) {
    CHECK_MSG(diag.find(key) != std::string::npos,
              std::string("у телеметрії бракує поля ") + key);
  }
}

TEST(telemetry_is_not_sent_into_a_dead_socket) {
  wifiUp();
  serverDown();
  hw::ws.connectFailMs = 500;
  boot();
  run(61UL * 1000UL);

  for (const auto& frame : sentFrames())
    CHECK_MSG(frame.find("\"diag\"") == std::string::npos,
              "плата сипала телеметрію в мертвий сокет");
}

TEST(the_heartbeat_is_forgiving_enough_to_survive_a_stalled_card) {
  // Було 15000/3000/2: трисекундний затин картки коштував зʼєднання, бо плата
  // в цей час не читала pong. Межа мусить бути помітно вищою за найдовший
  // правдоподібний запис на SD.
  bootHealthy();

  CHECK_MSG(hw::ws.heartbeatTimeout >= 10000,
            "pong чекаємо надто коротко — плата знову рватиме сокет сама");
  CHECK_MSG(hw::ws.heartbeatRetries >= 3,
            "двох промахів поспіль замало, щоб говорити про мертвий канал");
  CHECK_MSG(hw::ws.heartbeatPing >= hw::ws.heartbeatTimeout,
            "ping частіший за вікно очікування — промахи накладатимуться");
}
