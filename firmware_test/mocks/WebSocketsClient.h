#pragma once
// Мок бібліотеки WebSockets. Найважливіша його риса: невдала спроба конекту
// ЗʼЇДАЄ ЧАС, як у житті. Саме цим харнес ловить головну ваду прошивки —
// webSocket.loop() блокує loop() на десятки секунд, і читач у цей час глухий.
#include "Arduino.h"
#include "WiFi.h"

typedef enum {
  WStype_ERROR,
  WStype_DISCONNECTED,
  WStype_CONNECTED,
  WStype_TEXT,
  WStype_BIN,
  WStype_FRAGMENT_TEXT_START,
  WStype_FRAGMENT_BIN_START,
  WStype_FRAGMENT,
  WStype_FRAGMENT_FIN,
  WStype_PING,
  WStype_PONG
} WStype_t;

typedef void (*WsEventCb)(WStype_t, uint8_t*, size_t);

namespace hw {

struct WsIncoming {
  unsigned long atMs;      // коли сервер відповість
  std::string text;
};

struct WsState {
  bool started = false;
  bool connected = false;
  // Чи піднімається сокет. false = сервер/тунель лежить.
  bool serverReachable = true;
  // Скільки часу зʼїдає спроба. Невдала — блокуюче TLS-рукостискання: у полі
  // спостерігали до 100 с (див. розриви в STATUS на логу E-3).
  unsigned long connectOkMs = 400;
  unsigned long connectFailMs = 30000;
  unsigned long reconnectIntervalMs = 3000;
  unsigned long nextAttemptAt = 0;
  bool dropPending = false;          // тест просить розірвати живий сокет
  std::vector<std::string> sent;     // усе, що прошивка віддала в сокет
  std::vector<WsIncoming> inbox;     // відповіді сервера з часом доставки
  int beginCalls = 0;
  int disconnectCalls = 0;
  bool tls = false;
  std::string host, path;
  uint16_t port = 0;
  unsigned long heartbeatPing = 0, heartbeatTimeout = 0;
  int heartbeatRetries = 0;
  WsEventCb cb = nullptr;
};
extern WsState ws;

}  // namespace hw

class WebSocketsClient {
 public:
  void begin(const char* host, uint16_t port, const char* path) {
    start(host, port, path, false);
  }
  void beginSSL(const char* host, uint16_t port, const char* path) {
    start(host, port, path, true);
  }
  void onEvent(WsEventCb cb) { hw::ws.cb = cb; }
  void setReconnectInterval(unsigned long ms) { hw::ws.reconnectIntervalMs = ms; }
  void enableHeartbeat(unsigned long ping, unsigned long timeout, int retries) {
    hw::ws.heartbeatPing = ping;
    hw::ws.heartbeatTimeout = timeout;
    hw::ws.heartbeatRetries = retries;
  }
  void disconnect() {
    hw::ws.disconnectCalls++;
    if (hw::ws.connected) {
      hw::ws.connected = false;
      emit(WStype_DISCONNECTED, "");
    }
    hw::ws.started = false;
  }
  void sendTXT(const String& text) {
    if (hw::ws.connected) hw::ws.sent.push_back(text.s);
  }

  void loop() {
    hw::WsState& w = hw::ws;
    if (!w.started) return;

    // Впала мережа — сокет не переживає цього ніколи.
    if (w.connected && hw::wifi.status != WL_CONNECTED) {
      w.connected = false;
      w.nextAttemptAt = hw::clock_ms + w.reconnectIntervalMs;
      emit(WStype_DISCONNECTED, "");
      return;
    }
    if (w.connected && w.dropPending) {
      w.dropPending = false;
      w.connected = false;
      w.nextAttemptAt = hw::clock_ms + w.reconnectIntervalMs;
      emit(WStype_DISCONNECTED, "");
      return;
    }

    if (w.connected) {
      // Віддаємо те, що сервер устиг відповісти.
      for (size_t i = 0; i < w.inbox.size(); i++) {
        if ((long) (hw::clock_ms - w.inbox[i].atMs) >= 0) {
          std::string text = w.inbox[i].text;
          w.inbox.erase(w.inbox.begin() + (long) i);
          emit(WStype_TEXT, text);
          return;
        }
      }
      return;
    }

    if (hw::wifi.status != WL_CONNECTED) return;   // без мережі навіть не пробуємо
    if ((long) (hw::clock_ms - w.nextAttemptAt) < 0) return;

    if (w.serverReachable) {
      hw::advance(w.connectOkMs);
      w.connected = true;
      emit(WStype_CONNECTED, "");
    } else {
      // Ось воно: блокуємо головний цикл на всю тривалість невдалої спроби.
      hw::advance(w.connectFailMs);
      w.nextAttemptAt = hw::clock_ms + w.reconnectIntervalMs;
      emit(WStype_DISCONNECTED, "");
    }
  }

 private:
  void start(const char* host, uint16_t port, const char* path, bool tls) {
    hw::ws.started = true;
    hw::ws.connected = false;
    hw::ws.beginCalls++;
    hw::ws.tls = tls;
    hw::ws.host = host ? host : "";
    hw::ws.path = path ? path : "";
    hw::ws.port = port;
    hw::ws.nextAttemptAt = hw::clock_ms;
  }
  void emit(WStype_t type, const std::string& text) {
    if (!hw::ws.cb) return;
    // payload навмисне БЕЗ нуля в кінці: прошивка мусить читати строго по
    // довжині, і цей мок це перевіряє на практиці.
    std::vector<uint8_t> buf(text.begin(), text.end());
    hw::ws.cb(type, buf.empty() ? nullptr : buf.data(), buf.size());
  }
};
