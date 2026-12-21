#pragma once
// Міні-сервер сервісного режиму. Справжній WebServer чекає на TCP-з'єднання;
// тут тест сам кладе запит у чергу, а handleClient() бере з неї один і кличе
// зареєстрований обробник. Відповідь лишається в hw::web.responses — саме її
// тести й читають.
#include "Arduino.h"
#include "SD.h"
#include <functional>
#include <map>

#define HTTP_GET  1
#define HTTP_POST 2
#define CONTENT_LENGTH_UNKNOWN ((size_t) -1)

typedef int HTTPMethod;
typedef std::function<void()> WebHandler;

namespace hw {

struct WebRequest {
  int method = HTTP_GET;
  std::string path = "/";
  std::map<std::string, std::string> args;
};

struct WebResponse {
  int code = 0;
  std::string contentType;
  std::string body;
  std::map<std::string, std::string> headers;
};

struct WebState {
  bool running = false;
  int port = 0;
  int handleCalls = 0;
  std::vector<WebRequest> pending;
  std::vector<WebResponse> responses;
  // Запити, для яких не знайшлося обробника, — тест має бачити, що onNotFound
  // таки спрацював, а не те, що запит зник.
  int notFoundCalls = 0;
};
extern WebState web;

}  // namespace hw

class WebServer {
 public:
  explicit WebServer(int port) { hw::web.port = port; }

  void on(const char* path, HTTPMethod method, WebHandler handler) {
    routes_[key(path, method)] = handler;
  }
  void onNotFound(WebHandler handler) { notFound_ = handler; }
  void begin() { hw::web.running = true; }
  void stop() { hw::web.running = false; }

  void handleClient() {
    hw::web.handleCalls++;
    if (hw::web.pending.empty()) return;

    current_ = hw::web.pending.front();
    hw::web.pending.erase(hw::web.pending.begin());

    auto it = routes_.find(key(current_.path.c_str(), current_.method));
    if (it != routes_.end()) {
      it->second();
    } else if (notFound_) {
      hw::web.notFoundCalls++;
      notFound_();
    }
    headers_.clear();
  }

  void send(int code, const char* contentType, const String& body) {
    hw::WebResponse r;
    r.code = code;
    r.contentType = contentType ? contentType : "";
    r.body = body.s;
    r.headers = headers_;
    hw::web.responses.push_back(r);
  }
  void sendHeader(const char* name, const char* value) {
    headers_[name ? name : ""] = value ? value : "";
  }
  void setContentLength(size_t) {}

  size_t streamFile(File& f, const char* contentType) {
    std::string body;
    int c;
    while ((c = f.read()) >= 0) body += (char) c;
    hw::WebResponse r;
    r.code = 200;
    r.contentType = contentType ? contentType : "";
    r.body = body;
    r.headers = headers_;
    hw::web.responses.push_back(r);
    return body.size();
  }

  String arg(const char* name) {
    auto it = current_.args.find(name ? name : "");
    return it == current_.args.end() ? String() : String(it->second);
  }

 private:
  static std::string key(const char* path, int method) {
    return std::to_string(method) + " " + (path ? path : "");
  }
  std::map<std::string, WebHandler> routes_;
  WebHandler notFound_;
  hw::WebRequest current_;
  std::map<std::string, std::string> headers_;
};
