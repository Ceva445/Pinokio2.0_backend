#pragma once
// Картка SD у памʼяті. Тест кладе сюди /config.txt перед стартом і читає
// /pinokio_log.txt після — журнал плати і є головним предметом перевірок.
#include "Arduino.h"
#include <map>

#define FILE_READ   "r"
#define FILE_WRITE  "w"
#define FILE_APPEND "a"

namespace hw {
struct SdState {
  bool present = true;                        // false = картки немає
  std::map<std::string, std::string> files;
  int beginCalls = 0;
  // Скільки разів прошивка щось записувала. Картка стирається блоками, а
  // список сервісних карток приїжджає при кожному підключенні читача — тому
  // «не переписувати без потреби» тут перевіряється лічильником.
  int writes = 0;
};
extern SdState sd;
std::vector<std::string> sdLines(const char* path);
}  // namespace hw

class File {
 public:
  // 'r' — тільки читання наявного файлу; 'a' — дописування (створює);
  // 'w' — запис від нуля (створює й затирає). Саме так поводиться SD у
  // прошивці, і сервісний режим користується всіма трьома.
  File() {}
  File(const std::string& path, char mode) : path_(path), valid_(true) {
    if (mode == 'r' && !hw::sd.files.count(path)) { valid_ = false; return; }
    if (mode == 'a' && !hw::sd.files.count(path)) hw::sd.files[path] = "";
    if (mode == 'w') hw::sd.files[path] = "";
  }
  explicit operator bool() const { return valid_; }
  bool operator!() const { return !valid_; }

  int available() {
    if (!valid_) return 0;
    return (int) (hw::sd.files[path_].size() - pos_);
  }
  size_t size() const {
    if (!valid_) return 0;
    auto it = hw::sd.files.find(path_);
    return it == hw::sd.files.end() ? 0 : it->second.size();
  }
  bool seek(size_t pos) {
    if (!valid_ || pos > size()) return false;
    pos_ = pos;
    return true;
  }
  int read() {
    if (!valid_) return -1;
    const std::string& body = hw::sd.files[path_];
    if (pos_ >= body.size()) return -1;
    return (unsigned char) body[pos_++];
  }
  void print(const String& text) {
    if (!valid_) return;
    hw::sd.files[path_] += text.s;
    hw::sd.writes++;
  }
  String readStringUntil(char terminator) {
    if (!valid_) return String();
    const std::string& body = hw::sd.files[path_];
    std::string out;
    while (pos_ < body.size()) {
      char c = body[pos_++];
      if (c == terminator) break;
      out += c;
    }
    return String(out);
  }
  void println(const String& line) {
    if (!valid_) return;
    hw::sd.files[path_] += line.s + "\n";
    hw::sd.writes++;
  }
  void close() {}

 private:
  std::string path_;
  bool valid_ = false;
  size_t pos_ = 0;
};

class SDClass {
 public:
  bool begin(int) { hw::sd.beginCalls++; return hw::sd.present; }
  File open(const char* path) { return File(path, 'r'); }
  File open(const char* path, const char* mode) {
    return File(path, mode && mode[0] ? mode[0] : 'r');
  }
  bool remove(const char* path) { return hw::sd.files.erase(path) > 0; }
};
extern SDClass SD;
