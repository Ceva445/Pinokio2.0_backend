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
};
extern SdState sd;
std::vector<std::string> sdLines(const char* path);
}  // namespace hw

class File {
 public:
  File() {}
  File(const std::string& path, bool append) : path_(path), valid_(true) {
    if (!append && !hw::sd.files.count(path)) { valid_ = false; return; }
    if (append && !hw::sd.files.count(path)) hw::sd.files[path] = "";
  }
  explicit operator bool() const { return valid_; }
  bool operator!() const { return !valid_; }

  int available() {
    if (!valid_) return 0;
    return (int) (hw::sd.files[path_].size() - pos_);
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
    if (valid_) hw::sd.files[path_] += line.s + "\n";
  }
  // Прошивка пише буфер цілим шматком: кілька рядків за одне відкриття файлу.
  void print(const String& chunk) {
    if (valid_) hw::sd.files[path_] += chunk.s;
  }
  uint32_t size() const {
    if (!valid_) return 0;
    return (uint32_t) hw::sd.files[path_].size();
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
  File open(const char* path) { return File(path, false); }
  File open(const char* path, const char* mode) {
    return File(path, mode && mode[0] == 'a');
  }
  bool remove(const char* path) { return hw::sd.files.erase(path) > 0; }
  bool rename(const char* from, const char* to) {
    auto it = hw::sd.files.find(from);
    if (it == hw::sd.files.end()) return false;
    hw::sd.files[to] = it->second;
    hw::sd.files.erase(it);
    return true;
  }
};
extern SDClass SD;
