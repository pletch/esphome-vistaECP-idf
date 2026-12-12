// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf.
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include <cstdint>

namespace esphome::alarm_panel {

// Zone expander addressing on V20P panels, in one place.
//
// Five expanders, each carrying a block of 8 zones:
//
//   address 7  -> zones  9-16      FA poll address bit 0x02
//   address 8  -> zones 17-24                          0x04
//   address 9  -> zones 25-32                          0x08
//   address 10 -> zones 33-40                          0x10
//   address 11 -> zones 41-48                          0x20
//
// The panel names the expander it polls by a one-hot bit in the FA frame,
// 1 << (address - 6).  Within a block, status bytes carry the first zone at
// bit 7 and the last at bit 0.
//
// The legacy SE expander (single expander, address 1, zones 10-17) is laid
// out differently and is handled where it is used.

inline constexpr uint8_t K_EXPANDER_FIRST_ADDRESS = 7;
inline constexpr uint8_t K_EXPANDER_LAST_ADDRESS = 11;
inline constexpr uint16_t K_EXPANDER_FIRST_ZONE = 9;
inline constexpr uint16_t K_EXPANDER_LAST_ZONE = 48;

// Expander address carrying a zone, or 0 if no expander carries it.
constexpr uint8_t expander_address_for_zone(uint16_t zone) {
  if (zone < K_EXPANDER_FIRST_ZONE || zone > K_EXPANDER_LAST_ZONE)
    return 0;
  return static_cast<uint8_t>(K_EXPANDER_FIRST_ADDRESS + (zone - K_EXPANDER_FIRST_ZONE) / 8);
}

// First zone of an expander's block, or 0 for an address that is not an
// expander.
constexpr uint16_t expander_first_zone(uint8_t address) {
  if (address < K_EXPANDER_FIRST_ADDRESS || address > K_EXPANDER_LAST_ADDRESS)
    return 0;
  return static_cast<uint16_t>(K_EXPANDER_FIRST_ZONE + 8 * (address - K_EXPANDER_FIRST_ADDRESS));
}

// Expander address named by the one-hot bit of an FA poll, or 0 if the byte
// names none.
constexpr uint8_t expander_address_from_poll_bit(uint8_t poll_bit) {
  for (uint8_t address = K_EXPANDER_FIRST_ADDRESS; address <= K_EXPANDER_LAST_ADDRESS; address++) {
    if (poll_bit == static_cast<uint8_t>(1u << (address - 6)))
      return address;
  }
  return 0;
}

// A zone's bit within its expander's status bytes: first zone of the block
// at bit 7, last at bit 0.
constexpr uint8_t expander_zone_bit(uint16_t zone) { return static_cast<uint8_t>(0x80u >> ((zone - 1u) & 0x07u)); }

// The table above, checked at compile time.
static_assert(expander_address_for_zone(8) == 0 && expander_address_for_zone(9) == 7 &&
                  expander_address_for_zone(16) == 7 && expander_address_for_zone(17) == 8 &&
                  expander_address_for_zone(48) == 11 && expander_address_for_zone(49) == 0,
              "expander zone ranges");
static_assert(expander_first_zone(7) == 9 && expander_first_zone(11) == 41 && expander_first_zone(6) == 0 &&
                  expander_first_zone(12) == 0,
              "expander first zones");
static_assert(expander_address_from_poll_bit(0x02) == 7 && expander_address_from_poll_bit(0x20) == 11 &&
                  expander_address_from_poll_bit(0x01) == 0 && expander_address_from_poll_bit(0x40) == 0 &&
                  expander_address_from_poll_bit(0x06) == 0,
              "expander poll bits");
static_assert(expander_zone_bit(9) == 0x80 && expander_zone_bit(15) == 0x02 && expander_zone_bit(16) == 0x01,
              "expander zone bits");

}  // namespace esphome::alarm_panel
