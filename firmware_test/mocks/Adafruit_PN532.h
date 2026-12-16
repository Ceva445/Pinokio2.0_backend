#pragma once
// Мок читача. Уміє три стани: справний, мовчазний (несправний) і «тримає шину»
// — останній знімається дев'ятьма тактами на SCL, як у справжньому житті.
#include "Arduino.h"
#include "Wire.h"

#define PN532_MIFARE_ISO14443A 0x00

namespace hw {

struct Card {
  uint8_t uid[10];
  uint8_t len;
};

struct NfcState {
  uint32_t firmwareVersion = 0x32010607;   // 0 = читач мовчить
  bool busStuck = false;                   // PN532 тримає SDA притиснутою
  int sclPulsesSinceStuck = 0;
  std::vector<Card> cards;                 // черга прикладань
  unsigned long readTimeoutCost = 100;     // скільки зʼїдає порожнє опитування
  int beginCalls = 0;
  int samConfigCalls = 0;
  int firmwareQueries = 0;
};
extern NfcState nfc_state;

void queueCard(const uint8_t* uid, uint8_t len);

}  // namespace hw

class Adafruit_PN532 {
 public:
  Adafruit_PN532(uint8_t, uint8_t) {}
  void begin() { hw::nfc_state.beginCalls++; }
  void SAMConfig() { hw::nfc_state.samConfigCalls++; }

  uint32_t getFirmwareVersion() {
    hw::nfc_state.firmwareQueries++;
    hw::advance(5);
    // Поки шина залипла, читач не відповідає — так само, як несправний.
    if (hw::nfc_state.busStuck) return 0;
    return hw::nfc_state.firmwareVersion;
  }

  bool readPassiveTargetID(uint8_t, uint8_t* uid, uint8_t* uidLength, uint16_t timeout) {
    if (hw::nfc_state.cards.empty() || hw::nfc_state.firmwareVersion == 0
        || hw::nfc_state.busStuck) {
      hw::advance(timeout ? timeout : hw::nfc_state.readTimeoutCost);
      return false;
    }
    hw::Card c = hw::nfc_state.cards.front();
    hw::nfc_state.cards.erase(hw::nfc_state.cards.begin());
    hw::advance(20);
    // Копіюємо рівно стільки байтів, скільки повідомив би чип — саме так робить
    // справжня бібліотека, і саме тому буфер мусить бути на 10.
    memcpy(uid, c.uid, c.len);
    *uidLength = c.len;
    return true;
  }
};
