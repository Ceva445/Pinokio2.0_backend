#pragma once
// Мок ядра Arduino для нативних тестів прошивки.
//
// Головна ідея всього харнесу: ГОДИННИК КЕРОВАНИЙ. millis() вертає hw::clock_ms,
// а кожна блокуюча операція (delay, читання картки, спроба сокета, HTTP) сама
// просуває цей годинник. Завдяки цьому «хвилина без мережі» перевіряється за
// мікросекунди, а переповнення лічильника через 49 діб — узагалі без чекання.
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include <type_traits>

typedef uint8_t byte;

#define RTC_NOINIT_ATTR
#define HEX 16
#define DEC 10
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define LOW 0
#define HIGH 1

namespace hw {

struct BeepEvent {
  unsigned long at;   // показ годинника на момент сигналу
  int ms;             // тривалість
};

extern unsigned long clock_ms;
extern std::vector<BeepEvent> beeps;
extern std::vector<std::string> serial;
extern int pinLevel[64];
extern int pinDirection[64];

// Гачки, якими периферія підслуховує смикання ніжок. Потрібні рівно для одного:
// відтворити залиплу шину I2C (PN532 тримає SDA) і перевірити, що дев'ять
// тактів на SCL її відпускають.
extern void (*digitalWriteHook)(int pin, int value);
extern int (*digitalReadHook)(int pin);

// Кинуте з ESP.restart(). Рестарт не вертається, тож виняток моделює його точно.
struct RestartRequested {};
extern int restartCount;

void advance(unsigned long ms);

}  // namespace hw

inline unsigned long millis() { return hw::clock_ms; }
inline void delay(unsigned long ms) { hw::advance(ms); }
inline void delayMicroseconds(unsigned long us) { hw::advance(us / 1000); }
inline void yield() {}

inline void pinMode(int pin, int mode) {
  if (pin >= 0 && pin < 64) hw::pinDirection[pin] = mode;
}
inline void digitalWrite(int pin, int val) {
  if (pin >= 0 && pin < 64) hw::pinLevel[pin] = val;
  if (hw::digitalWriteHook) hw::digitalWriteHook(pin, val);
}
inline int digitalRead(int pin) {
  if (hw::digitalReadHook) {
    int v = hw::digitalReadHook(pin);
    if (v >= 0) return v;
  }
  return (pin >= 0 && pin < 64) ? hw::pinLevel[pin] : HIGH;
}

// ===== String =============================================================
// Поведінка списана з Arduino String рівно в тому обсязі, який використовує
// прошивка: конверсії чисел (разом із основою), пошук, підрядки, trim.
class String {
 public:
  std::string s;

  String() {}
  String(const char* v) : s(v ? v : "") {}
  String(const std::string& v) : s(v) {}

  template <typename T, typename = typename std::enable_if<std::is_integral<T>::value>::type>
  explicit String(T v) {
    char b[32];
    if (std::is_signed<T>::value) snprintf(b, sizeof b, "%lld", (long long) v);
    else snprintf(b, sizeof b, "%llu", (unsigned long long) v);
    s = b;
  }

  // String(x, HEX) дає малі літери — так само, як справжній Arduino.
  template <typename T, typename = typename std::enable_if<std::is_integral<T>::value>::type>
  String(T v, int base) {
    unsigned long long u = (unsigned long long) v;
    if (base == 10) { s = std::to_string((long long) v); return; }
    const char* digits = "0123456789abcdef";
    std::string out;
    if (u == 0) out = "0";
    while (u) { out.insert(out.begin(), digits[u % (unsigned) base]); u /= (unsigned) base; }
    s = out;
  }

  const char* c_str() const { return s.c_str(); }
  unsigned int length() const { return (unsigned int) s.size(); }
  void reserve(unsigned int n) { s.reserve(n); }

  String& operator+=(const String& o) { s += o.s; return *this; }
  String& operator+=(const char* o) { if (o) s += o; return *this; }
  String& operator+=(char c) { s += c; return *this; }

  bool operator==(const String& o) const { return s == o.s; }
  bool operator==(const char* o) const { return s == (o ? o : ""); }
  bool operator!=(const String& o) const { return !(*this == o); }
  bool operator!=(const char* o) const { return !(*this == o); }

  int indexOf(char c, int from = 0) const {
    size_t r = s.find(c, (size_t) from);
    return r == std::string::npos ? -1 : (int) r;
  }
  int indexOf(const char* needle, int from = 0) const {
    size_t r = s.find(needle, (size_t) from);
    return r == std::string::npos ? -1 : (int) r;
  }
  int indexOf(const String& needle, int from = 0) const {
    return indexOf(needle.s.c_str(), from);
  }
  // Справжній Arduino-String індексується як масив; поза межами віддає 0.
  char operator[](unsigned int i) const { return i < s.size() ? s[i] : '\0'; }
  char charAt(unsigned int i) const { return (*this)[i]; }
  bool startsWith(const char* prefix) const { return s.rfind(prefix, 0) == 0; }
  String substring(int from) const {
    if (from < 0 || (size_t) from >= s.size()) return String();
    return String(s.substr((size_t) from));
  }
  String substring(int from, int to) const {
    if (from < 0 || to < from || (size_t) from >= s.size()) return String();
    return String(s.substr((size_t) from, (size_t) (to - from)));
  }
  void trim() {
    const char* ws = " \t\r\n\v\f";
    size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) { s.clear(); return; }
    s = s.substr(a, s.find_last_not_of(ws) - a + 1);
  }
  void toUpperCase() { for (auto& c : s) c = (char) toupper((unsigned char) c); }
  long toInt() const { return strtol(s.c_str(), nullptr, 10); }
};

inline String operator+(const String& a, const String& b) { String r(a); r += b; return r; }
inline String operator+(const String& a, const char* b) { String r(a); r += b; return r; }
inline String operator+(const char* a, const String& b) { String r(a); r += b; return r; }

// ===== Serial =============================================================
class SerialMock {
 public:
  void begin(unsigned long) {}
  void println() { hw::serial.push_back(""); }
  void println(const String& v) { hw::serial.push_back(v.s); }
  void println(const char* v) { hw::serial.push_back(v ? v : ""); }
  void print(const String& v) { append(v.s); }
  void print(const char* v) { append(v ? v : ""); }
  void printf(const char* fmt, ...) {
    char b[512];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    append(b);
  }
 private:
  // print() без переводу рядка доклеюється до останнього рядка, як у терміналі.
  void append(const std::string& text) {
    if (hw::serial.empty()) hw::serial.push_back("");
    for (char c : text) {
      if (c == '\n') hw::serial.push_back("");
      else hw::serial.back() += c;
    }
  }
};
extern SerialMock Serial;

// ===== ESP ================================================================
class EspClass {
 public:
  uint32_t freeHeap = 180000;
  uint32_t maxAllocHeap = 110000;
  uint32_t getFreeHeap() const { return freeHeap; }
  uint32_t getMaxAllocHeap() const { return maxAllocHeap; }
  void restart() { hw::restartCount++; throw hw::RestartRequested{}; }
};
extern EspClass ESP;

inline void configTzTime(const char*, const char*, const char* = nullptr) {}
