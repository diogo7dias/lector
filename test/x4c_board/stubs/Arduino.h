#pragma once
#include <cstdint>
// Host stand-ins for the few Arduino calls BoardConfig.h's inline helpers make.
constexpr uint8_t LOW = 0, HIGH = 1, INPUT = 0, OUTPUT = 1, INPUT_PULLUP = 2;
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
#include <initializer_list>
struct HostSerial {};
inline HostSerial Serial;
