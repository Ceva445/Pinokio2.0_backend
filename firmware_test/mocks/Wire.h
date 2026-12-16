#pragma once
#include "Arduino.h"

namespace hw { struct I2cState { int beginCalls = 0; int endCalls = 0; }; extern I2cState i2c; }

class TwoWire {
 public:
  void begin(int, int) { hw::i2c.beginCalls++; }
  void end() { hw::i2c.endCalls++; }
};
extern TwoWire Wire;
