#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace quick_lock {

enum class UnlockKind : uint8_t { Chord = 0, Binding = 1 };

// How the Locked badge tells the reader to unlock: either the built-in Power + Up chord
// or a specific button/gesture bound to Quick Lock in Settings > Controls > Buttons.
struct UnlockHint {
  UnlockKind kind = UnlockKind::Chord;
  uint8_t button = 0;
  uint8_t gesture = 0;

  static constexpr UnlockHint chord() { return {UnlockKind::Chord, 0, 0}; }
  static constexpr UnlockHint binding(const uint8_t btn, const uint8_t gest) {
    return {UnlockKind::Binding, btn, gest};
  }

  constexpr uint32_t pack() const {
    return static_cast<uint32_t>(kind) | (static_cast<uint32_t>(button) << 8) | (static_cast<uint32_t>(gesture) << 16);
  }
  static constexpr UnlockHint unpack(const uint32_t packed) {
    const auto k =
        (packed & 0xFFu) == static_cast<uint32_t>(UnlockKind::Binding) ? UnlockKind::Binding : UnlockKind::Chord;
    return {k, static_cast<uint8_t>((packed >> 8) & 0xFFu), static_cast<uint8_t>((packed >> 16) & 0xFFu)};
  }

  constexpr bool operator==(const UnlockHint&) const = default;
};

// Formats the Locked badge text into `out` ("Locked · <unlock>"). Falls back to
// `chordLabel` whenever `hint` is the built-in chord or `buttonLabel` is missing.
inline void formatBadge(char* out, const size_t outSize, const UnlockHint& hint, const char* lockedLabel,
                        const char* chordLabel, const char* singleFmt, const char* doubleFmt, const char* holdFmt,
                        const char* buttonLabel) {
  if (out == nullptr || outSize == 0) return;
  const char* prefix = lockedLabel != nullptr ? lockedLabel : "";
  if (hint.kind != UnlockKind::Binding || buttonLabel == nullptr || buttonLabel[0] == '\0') {
    const char* tail = chordLabel != nullptr ? chordLabel : "";
    if (tail[0] == '\0') {
      std::snprintf(out, outSize, "%s", prefix);
    } else {
      std::snprintf(out, outSize, "%s · %s", prefix, tail);
    }
    return;
  }
  const char* fmt = singleFmt;
  if (hint.gesture == 1) {
    fmt = doubleFmt;
  } else if (hint.gesture == 2) {
    fmt = holdFmt;
  }
  char action[48];
  std::snprintf(action, sizeof(action), fmt != nullptr ? fmt : "%s", buttonLabel);
  std::snprintf(out, outSize, "%s · %s", prefix, action);
}

}  // namespace quick_lock
