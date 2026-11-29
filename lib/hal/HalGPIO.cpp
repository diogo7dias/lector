#include <BatteryMonitor.h>
#include <HalGPIO.h>
#include <Logging.h>
#include <PowerManager.h>
#include <Preferences.h>
#include <SPI.h>
#include <Wire.h>
#include <XteinkDetect.h>
#include <esp_sleep.h>

#include <algorithm>

// Global HalGPIO instance
HalGPIO gpio;

namespace X3GPIO {

bool readI2CReg16LE(uint8_t addr, uint8_t reg, uint16_t* outValue) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  if (Wire.requestFrom(addr, static_cast<uint8_t>(2), static_cast<uint8_t>(true)) < 2) {
    while (Wire.available()) {
      Wire.read();
    }
    return false;
  }
  const uint8_t lo = Wire.read();
  const uint8_t hi = Wire.read();
  *outValue = (static_cast<uint16_t>(hi) << 8) | lo;
  return true;
}

bool readBQ27220CurrentMA(int16_t* outCurrent) {
  uint16_t raw = 0;
  if (!readI2CReg16LE(I2C_ADDR_BQ27220, BQ27220_CUR_REG, &raw)) {
    return false;
  }
  *outCurrent = static_cast<int16_t>(raw);
  return true;
}

}  // namespace X3GPIO

namespace {
constexpr char HW_NAMESPACE[] = "cphw";
constexpr char NVS_KEY_DEV_OVERRIDE[] = "dev_ovr";  // 0=auto, 1=x4, 2=x3
constexpr char NVS_KEY_DEV_CACHED[] = "dev_det";    // 0=unknown, 1=x4, 2=x3

enum class NvsDeviceValue : uint8_t { Unknown = 0, X4 = 1, X3 = 2 };

NvsDeviceValue readNvsDeviceValue(const char* key, NvsDeviceValue defaultValue) {
  Preferences prefs;
  if (!prefs.begin(HW_NAMESPACE, true)) {
    return defaultValue;
  }
  const uint8_t raw = prefs.getUChar(key, static_cast<uint8_t>(defaultValue));
  prefs.end();
  if (raw > static_cast<uint8_t>(NvsDeviceValue::X3)) {
    return defaultValue;
  }
  return static_cast<NvsDeviceValue>(raw);
}

void writeNvsDeviceValue(const char* key, NvsDeviceValue value) {
  Preferences prefs;
  if (!prefs.begin(HW_NAMESPACE, false)) {
    return;
  }
  prefs.putUChar(key, static_cast<uint8_t>(value));
  prefs.end();
}

HalGPIO::DeviceType nvsToDeviceType(NvsDeviceValue value) {
  return value == NvsDeviceValue::X3 ? HalGPIO::DeviceType::X3 : HalGPIO::DeviceType::X4;
}

HalGPIO::DeviceType detectDeviceTypeWithFingerprint() {
  // Explicit override for recovery/support:
  // 0 = auto, 1 = force X4, 2 = force X3
  const NvsDeviceValue overrideValue = readNvsDeviceValue(NVS_KEY_DEV_OVERRIDE, NvsDeviceValue::Unknown);
  if (overrideValue == NvsDeviceValue::X3 || overrideValue == NvsDeviceValue::X4) {
    LOG_INF("HW", "Device override active: %s", overrideValue == NvsDeviceValue::X3 ? "X3" : "X4");
    return nvsToDeviceType(overrideValue);
  }

  const NvsDeviceValue cachedValue = readNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::Unknown);
  if (cachedValue == NvsDeviceValue::X3 || cachedValue == NvsDeviceValue::X4) {
    LOG_INF("HW", "Using cached device type: %s", cachedValue == NvsDeviceValue::X3 ? "X3" : "X4");
    return nvsToDeviceType(cachedValue);
  }

  // No cache yet: use FreeInk's canonical two-pass X3 fingerprint and persist
  // only confirmed results. Inconclusive probes deliberately remain uncached.
  uint8_t score1 = 0;
  uint8_t score2 = 0;
  const freeink::XteinkVerdict verdict = freeink::detectXteinkVerdict(&score1, &score2);
  LOG_INF("HW", "Xteink probe scores: pass1=%u pass2=%u verdict=%u", score1, score2, static_cast<unsigned>(verdict));

  if (verdict == freeink::XteinkVerdict::X3Confirmed) {
    writeNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::X3);
    return HalGPIO::DeviceType::X3;
  }

  if (verdict == freeink::XteinkVerdict::X4Confirmed) {
    writeNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::X4);
    return HalGPIO::DeviceType::X4;
  }

  // Conservative fallback for first boot with inconclusive probes.
  return HalGPIO::DeviceType::X4;
}

// The display-bus probe costs ~117 ms of reset pulses and BUSY waits
// and its answer cannot change while the chip only deep-sleeps. RTC slow memory
// survives deep sleep but is reloaded by a power cut, a reset or a reflash, so the
// cached verdict never outlives the panel it was read from. (NVS was rejected for
// exactly that: a flash image cloned from another unit carries it along.)
RTC_DATA_ATTR bool rtcControllerValid = false;
RTC_DATA_ATTR uint8_t rtcController = 0;
RTC_DATA_ATTR uint8_t rtcControllerVariant = 0;
bool displayBusProbed = false;

void resolveDisplayController() {
  if (rtcControllerValid && esp_reset_reason() == ESP_RST_DEEPSLEEP) {
    BoardConfig::ACTIVE.displayController = static_cast<BoardConfig::DisplayController>(rtcController);
    BoardConfig::ACTIVE.displayControllerVariant = rtcControllerVariant;
    displayBusProbed = false;
    return;
  }
  freeink::applyXteinkDisplayController();
  displayBusProbed = true;
  rtcController = static_cast<uint8_t>(BoardConfig::ACTIVE.displayController);
  rtcControllerVariant = BoardConfig::ACTIVE.displayControllerVariant;
  rtcControllerValid = true;
}

}  // namespace

void HalGPIO::begin() {
#if FREEINK_MCU_C3
  _deviceType = detectDeviceTypeWithFingerprint();
  BoardConfig::selectDevice(deviceIsX3() ? BoardConfig::Board::XteinkX3 : BoardConfig::Board::XteinkX4);

  // Resolve the per-batch controller before SPI owns the display pins. FreeInk
  // checks the OEM hw_calib/screenType value first, then falls back to its
  // two-pass display-bus probe. X3's facade keys panel selection off the sibling
  // board profile, so preserve a detected UC8279 through setDisplayX3().
  resolveDisplayController();
  if (deviceIsX3() && BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279) {
    BoardConfig::selectDevice(BoardConfig::Board::XteinkX3Uc8279);
  }

  SPI.begin(EPD_SCLK, SPI_MISO, EPD_MOSI, EPD_CS);

  if (deviceIsX4()) {
    pinMode(BAT_GPIO0, INPUT);
    pinMode(UART0_RXD, INPUT);
  }
#else
  _deviceType = DeviceType::X4;
#if FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_X4CLASSIC
  // The X4 Pro ships in two panel batches: the SSD1677 the profile defaults to,
  // and the UltraChip sibling (UC8179 / UC8279). Fingerprint the live display
  // bus before FreeInkDisplay claims the pins. Without this the build always
  // drives SSD1677 commands, so an UltraChip unit paints nothing and every BUSY
  // wait returns in 0 ms because BUSY is never asserted.
  resolveDisplayController();
  LOG_INF("HW", "%s display controller=%u busy pin=%d level=%d", BoardConfig::isX4Classic() ? "X4 Classic" : "X4 Pro",
          static_cast<unsigned>(BoardConfig::ACTIVE.displayController), BoardConfig::ACTIVE.display.busy,
          BoardConfig::ACTIVE.display.busy >= 0 ? digitalRead(BoardConfig::ACTIVE.display.busy) : -1);
#endif
#endif
  inputMgr.begin();
}

void HalGPIO::update() {
  inputMgr.update();
  // Throttle the X3's I2C-based USB detection; see USB_POLL_X3_MS. First call
  // (usbLastPollMs == 0) always polls so boot state is correct.
  const unsigned long now = millis();
  if (deviceIsX3() && usbLastPollMs != 0 && now - usbLastPollMs < USB_POLL_X3_MS) {
    usbStateChanged = false;
    return;
  }
  usbLastPollMs = now;
  const bool connected = isUsbConnected();
  usbStateChanged = (connected != lastUsbConnected);
  lastUsbConnected = connected;
}

bool HalGPIO::wasUsbStateChanged() const { return usbStateChanged; }

bool HalGPIO::rawInputActive() {
  if (inputMgr.isPowerButtonPhysicallyPressed()) return true;
  // The X4 Pro's keys are plain active-low GPIOs, which the ADC read below never sees.
  if (BoardConfig::ACTIVE.inputStyle == BoardConfig::InputStyle::DigitalButtons) {
    const auto& in = BoardConfig::ACTIVE.input;
    for (const int8_t pin : {in.back, in.confirm, in.left, in.right, in.up, in.down}) {
      if (pin >= 0 && digitalRead(pin) == LOW) return true;
    }
  }
  InputManager::ButtonAdcSample g1{}, g2{};
  inputMgr.readButtonAdc(g1, g2);
  // The Xteink ladder idles at the ADC full-scale rail (~4095); every button band sits below 3900.
  constexpr int kIdleRailMin = 4000;
  return (g1.raw >= 0 && g1.raw < kIdleRailMin) || (g2.raw >= 0 && g2.raw < kIdleRailMin);
}

void HalGPIO::readButtonAdc(int& raw1, int& raw2) {
  InputManager::ButtonAdcSample group1, group2;
  inputMgr.readButtonAdc(group1, group2);
  raw1 = group1.raw;
  raw2 = group2.raw;
}

bool HalGPIO::isPressed(uint8_t buttonIndex) const { return inputMgr.isPressed(buttonIndex); }

bool HalGPIO::wasPressed(uint8_t buttonIndex) const { return inputMgr.wasPressed(buttonIndex); }

bool HalGPIO::wasAnyPressed() const { return inputMgr.wasAnyPressed(); }

bool HalGPIO::wasReleased(uint8_t buttonIndex) const { return inputMgr.wasReleased(buttonIndex); }

bool HalGPIO::wasAnyReleased() const { return inputMgr.wasAnyReleased(); }

unsigned long HalGPIO::getHeldTime() const { return inputMgr.getHeldTime(); }

unsigned long HalGPIO::getPowerButtonHeldTime() const { return inputMgr.getPowerButtonHeldTime(); }

bool HalGPIO::hasTouch() const { return inputMgr.hasTouch(); }

bool HalGPIO::wasTouchLongPress(float& nx, float& ny) const { return inputMgr.wasTouchLongPress(nx, ny); }

bool HalGPIO::wasTouchReleased() const { return inputMgr.wasTouchReleased(); }

void HalGPIO::suppressTouchContact() { inputMgr.suppressTouchContact(); }

void HalGPIO::setTouchAsleep(const bool asleep) { inputMgr.setTouchAsleep(asleep); }

bool HalGPIO::isTouchAsleep() const { return inputMgr.isTouchAsleep(); }

bool HalGPIO::hasHomeKey() const { return BoardConfig::hasHomeKey(); }

bool HalGPIO::wasHomeKeyTapped() const { return inputMgr.wasHomeKeyTapped(); }

bool HalGPIO::wasHomeKeyLongPressed() const { return inputMgr.wasHomeKeyLongPressed(); }

bool HalGPIO::wasTouchTap(float& nx, float& ny) const { return inputMgr.wasTouchTap(nx, ny); }

bool HalGPIO::isTouchTapCandidate(float& nx, float& ny, unsigned long& heldMs) const {
  return inputMgr.isTouchTapCandidate(nx, ny, heldMs);
}

bool HalGPIO::isTouchHeldAt(float& nx, float& ny) const { return inputMgr.isTouchHeldAt(nx, ny); }

bool HalGPIO::getTwoTouchContacts(float& nx1, float& ny1, float& nx2, float& ny2) const {
  if (!inputMgr.supportsMultiTouch()) return false;
  const auto snapshot = inputMgr.getTouchSnapshot();
  if (snapshot.count != 2 || snapshot.reportedCount != 2) return false;
  const auto& touch = BoardConfig::ACTIVE.touch;
  const float width = touch.rawMaxX > touch.rawMinX ? touch.rawMaxX - touch.rawMinX : 1;
  const float height = touch.rawMaxY > touch.rawMinY ? touch.rawMaxY - touch.rawMinY : 1;
  const auto clamp01 = [](const float v) { return std::clamp(v, 0.0f, 1.0f); };
  nx1 = clamp01(snapshot.points[0].point.x / width);
  ny1 = clamp01(snapshot.points[0].point.y / height);
  nx2 = clamp01(snapshot.points[1].point.x / width);
  ny2 = clamp01(snapshot.points[1].point.y / height);
  return true;
}

unsigned long HalGPIO::lastTouchHeldMs() const { return inputMgr.lastTouchHeldMs(); }

bool HalGPIO::wasSwipe(float& nxStart, float& nyStart, float& nxEnd, float& nyEnd) const {
  return inputMgr.wasSwipe(nxStart, nyStart, nxEnd, nyEnd);
}

bool HalGPIO::wasTouchActivity() const { return inputMgr.wasTouchActivity(); }

void HalGPIO::setSharedConfirmPowerShortPressEmitsPower(const bool enabled) {
  InputManager::setSharedConfirmPowerShortPressEmitsPower(enabled);
}

bool HalGPIO::isXteinkDevice() const {
  return BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3Uc8279 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX4;
}

bool HalGPIO::verifyPowerButtonWakeup() {
  // Boards whose power button is behind a PMIC (or that have none at all) cannot
  // sample a hold; treat the wake as valid.
  if (BoardConfig::isPaperMono() || BoardConfig::ACTIVE.input.power < 0) {
    return true;
  }

  // A real wake press is still down when setup() reaches here; a ghost edge from
  // contact bounce is not. Sample the pin directly, let the debounce settle, then
  // require the button to still be held. The old version instead waited out a
  // configured hold, which cost that hold on every legitimate wake and could not
  // tell a bounce from a press, so a tap followed by a tap still powered on.
  constexpr unsigned long POWER_WAKE_STABILITY_MS = 10;
  const bool heldAtFirstSample = inputMgr.isPowerButtonPhysicallyPressed();
  const unsigned long sampleStart = millis();
  inputMgr.update();
  while (millis() - sampleStart < POWER_WAKE_STABILITY_MS || inputMgr.isDebouncePending()) {
    delay(1);
    inputMgr.update();
  }
  return heldAtFirstSample && inputMgr.isPowerButtonPhysicallyPressed();
}

bool HalGPIO::isUsbConnected() const {
  if (deviceIsX3()) {
    // X3: infer USB/charging via BQ27220 Current() register (0x0C, signed mA).
    // Positive current means charging.
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
      int16_t currentMa = 0;
      if (X3GPIO::readBQ27220CurrentMA(&currentMa)) {
        return currentMa > 0;
      }
      delay(2);
    }
    // A failed gauge read is not an unplug: flipping the state would fake a USB edge
    // (re-render, wrong battery icon, light sleep dropping the console). Keep the last one.
    return lastUsbConnected;
  }
  if (BoardConfig::ACTIVE.usbDetect >= 0) {
    return digitalRead(BoardConfig::ACTIVE.usbDetect) == HIGH;
  }
  // No digital USB-detect line (e.g. the Sticky, whose PWR_IN_VOLT is an analog
  // divider): infer external power from charging state instead. BatteryMonitor picks
  // the board's best source -- charger IC status, gauge Current() sign, or a /STAT pin
  // -- and reports false on boards with no battery telemetry at all. Caveat: charge
  // termination at 100% reads as "not connected". Upstream #3223.
  static const BatteryMonitor battery;
  return battery.isCharging();
}

bool HalGPIO::coldBootImpliesPowerButton() const {
  // See wake_classify::BootFacts::coldBootImpliesPowerButton for why these boards.
  return isXteinkDevice() || BoardConfig::isPaperMono() || BoardConfig::isSticky();
}

HalGPIO::WakeupReason HalGPIO::getWakeupReason() const {
  using wake_classify::Reset;
  const esp_reset_reason_t rst = esp_reset_reason();
  wake_classify::BootFacts facts;
  facts.reset = rst == ESP_RST_DEEPSLEEP ? Reset::DeepSleep
                : rst == ESP_RST_POWERON ? Reset::PowerOn
                : rst == ESP_RST_UNKNOWN ? Reset::Unknown
                                         : Reset::Other;
  facts.wakeCauseReported = esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_UNDEFINED;
  facts.usbConnected = isUsbConnected();
  facts.coldBootImpliesPowerButton = coldBootImpliesPowerButton();
  return wake_classify::classify(facts);
}

bool HalGPIO::wasDisplayProbed() const { return displayBusProbed; }
