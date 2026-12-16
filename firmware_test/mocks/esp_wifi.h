#pragma once
// Мок налаштувань драйвера. Тест перевіряє, що прошивка справді виставила
// failure_retry_cnt і скан усіх каналів — без цього «max allowed 1» лишився б.
#include <cstdint>

#define ESP_OK 0
typedef int esp_err_t;
typedef enum { WIFI_IF_STA = 0, WIFI_IF_AP = 1 } wifi_interface_t;
typedef enum { WIFI_FAST_SCAN = 0, WIFI_ALL_CHANNEL_SCAN = 1 } wifi_scan_method_t;

typedef struct {
  uint8_t failure_retry_cnt;
  wifi_scan_method_t scan_method;
} wifi_sta_config_t;

typedef struct {
  wifi_sta_config_t sta;
} wifi_config_t;

namespace hw {
struct WifiDriverConfig {
  wifi_config_t stored{};
  bool getFails = false;
  int setCalls = 0;
  // Скільки разів драйвер відмовив, бо станція вже підключалася. Будь-яке
  // число, крім нуля, означає, що конфігурацію ставлять надто пізно.
  int rejectedWhileConnecting = 0;
};
extern WifiDriverConfig wifiDriver;
}  // namespace hw

esp_err_t esp_wifi_get_config(wifi_interface_t iface, wifi_config_t* conf);
esp_err_t esp_wifi_set_config(wifi_interface_t iface, wifi_config_t* conf);
esp_err_t esp_wifi_connect();
