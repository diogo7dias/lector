#pragma once

namespace power_clock {

// Below 80 MHz the CPU runs from XTAL instead of the 480 MHz BBPLL. Turning
// BBPLL off saves its analog draw, but Wi-Fi and native USB Serial/JTAG both
// need the PLL clock (48 MHz for USB PHY). Keep BBPLL running whenever Wi-Fi,
// external USB power, or an active USB Serial/JTAG host is present.
constexpr bool shouldDisableBbpll(const int targetMhz, const bool wifiActive, const bool usbConnected,
                                  const bool usbSerialJtagActive) {
  return targetMhz < 80 && !wifiActive && !usbConnected && !usbSerialJtagActive;
}

}  // namespace power_clock
