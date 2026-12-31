// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf.
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once
#include "esphome/core/defines.h"
#include "esphome/core/log.h"

#ifdef CC1101_RECEIVER

#include <cstdint>
#include <cstdio>
#include "driver/rmt_rx.h"

// Decoder for Honeywell 5800-series sensors (345 MHz).
//
// Input: pulse widths from GDO0, as RMT symbols.  Output: the serial and the status byte for VistaBus::send_rf_msg().
//
// On air (see rtl_433 src/devices/honeywell.c): Manchester-coded OOK at about 136 us a chip; a preamble of at least
// 12 alternating chips, a sync nibble E, then 6 bytes:
//   0     channel (high nibble), serial bits 19-16
//   1, 2  serial bits 15-0
//   3     event
//   4, 5  CRC-16
//
// Event bits and the ECP status bits they become:
//   7  loop 1       80
//   6  loop 4       40
//   5  loop 2       20  (many sensors set bit 7 as well)
//   4  loop 3       10
//   3  low battery  01
//   2  check-in     04

struct HoneywellPacket {
  uint32_t serial;     // 20-bit device serial number (max 0xFFFFF = 1,048,575)
  uint8_t ecp_status;  // translated ECP FB status byte
  bool heartbeat;      // true if this is a supervision / heartbeat packet
  bool valid;          // false if no valid packet was found in the chip buffer
};

// Find and decode a packet.  Returns valid = false if there is none.  'rssi' is only logged.
HoneywellPacket honeywell345_parse(const rmt_symbol_word_t *symbols, size_t num_symbols);

#endif  // CC1101_RECEIVER
