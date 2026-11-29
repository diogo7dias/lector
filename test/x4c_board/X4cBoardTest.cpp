#include <BoardConfig.h>
#include <DeviceProfile.h>
#include <gtest/gtest.h>

#include <cstring>
#include <set>
#include <string>

#include "FirmwareBoardTag.h"

// The X4 Classic profile ported from Free-Ink main, as the x4c build compiles it.
namespace {

using BoardConfig::XTEINK_X4_CLASSIC;

TEST(X4cBoard, TheBuildSelectsTheX4Classic) {
  EXPECT_EQ(BoardConfig::DEFAULT_DEVICE.board, BoardConfig::Board::XteinkX4Classic);
  EXPECT_FALSE(FREEINK_CAP_TOUCH);
  EXPECT_FALSE(FREEINK_CAP_FRONTLIGHT);
}

// One GPIO, one job: the panel, the six keys, power, the SD gate, the SDMMC lines, the I2C
// bus and the panel rail never share a pin. A positional slot that shifted in the port would
// put two of them on one pin.
TEST(X4cBoard, EveryPinHasOneJob) {
  const auto& p = XTEINK_X4_CLASSIC;
  const int pins[] = {p.display.sclk, p.display.mosi, p.display.cs,     p.display.dc,     p.display.rst,
                      p.display.busy, p.input.back,   p.input.confirm,  p.input.left,     p.input.right,
                      p.input.up,     p.input.down,   p.input.power,    p.sd.powerEnable, p.sdmmc.clk,
                      p.sdmmc.cmd,    p.sdmmc.d0,     p.sensors.i2cSda, p.sensors.i2cScl, p.power.latch0};
  std::set<int> seen;
  for (const int pin : pins) {
    ASSERT_GE(pin, 0);
    EXPECT_TRUE(seen.insert(pin).second) << "GPIO" << pin << " has two jobs";
  }
}

// Free-Ink docs/xteink-x4c-support.md, pin for pin.
TEST(X4cBoard, PinsMatchTheFreeInkMap) {
  const auto& p = XTEINK_X4_CLASSIC;
  EXPECT_EQ(p.inputStyle, BoardConfig::InputStyle::DigitalButtons);
  EXPECT_EQ((std::set<int>{p.display.sclk, p.display.mosi, p.display.cs}), (std::set<int>{12, 11, 13}));
  EXPECT_EQ(p.display.dc, 14);
  EXPECT_EQ(p.display.rst, 10);
  EXPECT_EQ(p.display.busy, 18);
  EXPECT_EQ(p.input.up, 0);
  EXPECT_EQ(p.input.down, 7);
  EXPECT_EQ(p.input.power, 3);
  EXPECT_EQ(p.input.left, 5);
  EXPECT_EQ(p.input.right, 2);
  EXPECT_EQ(p.input.confirm, 8);
  EXPECT_EQ(p.input.back, 9);
  EXPECT_EQ(p.sd.powerEnable, 6);
  EXPECT_EQ(p.sdmmc.busWidth, 1);
  EXPECT_EQ(p.batteryGauge.gaugeAddr, 0x63);
  EXPECT_EQ(p.sensors.rtcAddr, 0x51);
  EXPECT_EQ(p.power.latch0, 1);
  EXPECT_EQ(p.touch.controller, BoardConfig::TouchController::None);
}

TEST(X4cBoard, TheFirmwareTagsItselfX4cAndRefusesX4ProImages) {
  EXPECT_EQ(std::string(board_tag::boardName(), board_tag::boardNameLen()), "x4c");
  // Same ESP32-S3 chip id as the X4 Pro: the tag is the only guard against a cross-flash.
  for (const char* other : {"CROSSPOINT-BOARD-V1:x4pro;", "CROSSPOINT-BOARD-V1:x4;"}) {
    board_tag::Scanner scanner;
    scanner.feed(reinterpret_cast<const uint8_t*>(other), strlen(other));
    EXPECT_TRUE(scanner.mismatch()) << other;
  }
}

TEST(X4cBoard, TheDeviceNameIsX4Classic) {
  DeviceProfile dev;
  dev.isX4Classic = true;
  EXPECT_STREQ(deviceName(dev), "X4 Classic");
}

}  // namespace
