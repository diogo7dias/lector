#pragma once

struct HalPowerManager {
  void beginBusyWait() {}
  void endBusyWait() {}
};

inline HalPowerManager powerManager;
