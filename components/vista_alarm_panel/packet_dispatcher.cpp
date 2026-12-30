// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

/*
 * PacketDispatcher — reads packets from VistaBus and routes them to collaborators.
 *
 *   - Packet framing and type dispatch.
 *   - StatusFlags decoding (F7 and assembled legacy-SE frames).
 *   - LRR Contact-ID string formatting (F9).
 *   - Legacy-SE multi-packet assembly state machine.
 */

#include "esphome/core/defines.h"
#include "packet_dispatcher.h"
#include "sensor_interfaces.h"
#include "panel_text.h"
#include "translation.h"
#include "ecp_bus/helper_funcs.h"
#include "ecp_bus/expander_map.h"
#include "LRR_strings.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/time.h>

namespace esphome::alarm_panel {
static constexpr const char *TAG = "vista-pkt";

// Zone number from an F7 display line: "FAULT 104 GARAGE" -> 104,
// "CHECK 103" -> 103.  The line must start (after spaces) with a word of
// letters, then at least one space, then the number, which is read whole
// whatever its digit count and capped while accumulating, as in the AUI
// zone-list parser.  Returns -1 when the line has no such number.
static int zone_from_prompt(const char *p) {
  constexpr int k_num_cap = 1000;
  while (*p == ' ')
    p++;
  const char *word = p;
  while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))
    p++;
  if (p == word || *p != ' ')
    return -1;
  while (*p == ' ')
    p++;
  int n = -1;
  for (; *p >= '0' && *p <= '9'; p++) {
    n = (n < 0 ? 0 : n) * 10 + (*p - '0');
    if (n > k_num_cap)
      n = k_num_cap;
  }
  return n;
}

// True for a key frame from an AUI address (address, length, keys, checksum;
// bit 5 of the address byte clear) with four or more digits in a row, which
// may be a user code.
static bool aui_keys_hold_code(const char *frame, int len) {
  if (len < 2 || (frame[0] & 0x20) != 0)
    return false;
  const int end = std::min(len, static_cast<int>(static_cast<uint8_t>(frame[1])) + 1);  // checksum
  int run = 0;
  for (int i = 2; i < end; i++) {
    run = static_cast<uint8_t>(frame[i]) <= 9 ? run + 1 : 0;
    if (run >= 4)
      return true;
  }
  return false;
}

// Contact ID event as text: "CID_3383: Sensor tamper on 13 is Cleared,
// Partition 1".  Shared by the LRR sensor and the AUI event-log decode, so
// an entry read back from the panel's log matches what the communicator
// reported.  partition 0 omits the partition.
static void format_cid(char *msg, size_t n, uint8_t qual, int c, int data, uint8_t partition) {
  const char *qual_str;
  if (c < 400) {
    qual_str = (qual == 3) ? " is Cleared" : "";
  } else if (c == 570) {
    qual_str = (qual == 1) ? " is Active" : " is Cleared";
  } else if (c >= 500) {
    // Disables, bypasses, tests and log events: 1 = new event, 3 = restore.
    qual_str = (qual == 3) ? " is Cleared" : "";
  } else {
    qual_str = (qual == 1) ? " is Restored" : "";
  }

  const char *lrr_str = lrr_msg_lookup(c);

  // lrr_str[0] is 'Z' for zone events, otherwise user events.
  const char *uf = (lrr_str[0] == 'Z') ? "on" : "by user";

  if (partition) {
    snprintf(msg, n, "CID_%d%03d: %s %s %d%s, Partition %d", qual, c, &lrr_str[1], uf, data, qual_str, partition);
  } else {
    snprintf(msg, n, "CID_%d%03d: %s %s %d%s", qual, c, &lrr_str[1], uf, data, qual_str);
  }
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

PacketDispatcher::PacketDispatcher(VistaBus &bus, const Config &cfg) : bus_(bus), cfg_(cfg) {}

// ---------------------------------------------------------------------------
// Main dispatch loop body
//
// Called each iteration of VistaESPHome::processReceiveQueue().
// Reads one packet from the bus (blocks in read_packet until data or timeout)
// and routes it.
// ---------------------------------------------------------------------------

void PacketDispatcher::dispatch_one() {
  char payload[48];
  int size = 0, type = 0, src = 0;
  memset(payload, '\0', sizeof(payload));

  if (!bus_.read_packet(payload, size, type, src, true))
    return;

  // Not a packet: woken to let the caller's loop run (or stop).
  if (type < 0)
    return;

  print_packet_(payload, type, src, size);
#ifdef DEBUG_LOG
  if (src == 0xF2)
    log_aui_traffic_(payload, size, type);
#endif

  // Yellow-wire packets (type 0) are the primary panel-to-keypad stream.
  if (type == 0) {
    if (src == 0xF7) {
      // Standard status frame — decode and update partition/zone state.
      StatusFlags flags = decode_status_flags_(payload, size);
      ESP_LOGD(TAG, "Prompt: %s", flags.prompt1);
      ESP_LOGD(TAG, "Prompt: %s", flags.prompt2);
      ESP_LOGD(TAG, "Beeps: %d", flags.beeps);
      // With keys_from_aui the only partition is matched by the AUI address.
      if (cfg_.aui != nullptr && cfg_.aui->keys_enabled() && flags.partition != 0)
        cfg_.aui->on_keypad_frame_listed();
      if (cfg_.partitions != nullptr && cfg_.zones != nullptr)
        cfg_.partitions->process_status_flags(flags, *cfg_.zones, cfg_.ttl);
      // HITSTAR: panel requests acknowledgment via a "*" keypress.
      if (flags.system_flag && strstr(flags.prompt2, HITSTAR) && cfg_.cmd != nullptr)
        cfg_.cmd->keypress("*", flags.partition);
    } else if (src == 0xDD) {
      // Legacy Vista20 SE protocol: assemble multi-packet frame, then
      // treat the assembled buffer exactly like an F7 frame.
      if (assemble_legacy_se_(payload, size)) {
        StatusFlags flags = decode_status_flags_(legacy_cmd_buffer_, static_cast<int>(sizeof(legacy_cmd_buffer_)));
        ESP_LOGD(TAG, "Prompt: %s", flags.prompt1);
        ESP_LOGD(TAG, "Prompt: %s", flags.prompt2);
        ESP_LOGD(TAG, "Beeps: %d", flags.beeps);
        if (cfg_.partitions != nullptr && cfg_.zones != nullptr)
          cfg_.partitions->process_status_flags(flags, *cfg_.zones, cfg_.ttl);
        // HITSTAR: panel requests acknowledgment via a "*" keypress.
        if (flags.system_flag && strstr(flags.prompt1, HITSTAR) && cfg_.cmd != nullptr)
          cfg_.cmd->keypress("*", flags.partition);
      }
    } else if (src == 0xF2) {
      // AUI (Advanced User Interface) packet.
      if (cfg_.aui != nullptr && cfg_.zones != nullptr)
        cfg_.aui->on_f2_packet_with_bus(payload, size, *cfg_.zones, cfg_.rtc, bus_);
    } else if (src == 0xF8) {
      // Status table pushed to the device at address 25 (RIS).
      handle_f8_status_(payload, size);
    } else if (src == 0xF9) {
      // LRR (Long-Range Radio) / Contact-ID event.
      handle_lrr_packet_(payload, size);
    } else if (src == static_cast<int>(PacketType::KEYPAD_ECHO)) {
      // The panel echoed our keypad's sequence byte: advance the counter.
      // (The F6 poll packets, source KEYPAD_ACK, carry the 0xF6 header in
      // payload[0] and used to land here too, advancing keypad 22's
      // sequence on every poll.)
      if (cfg_.partitions != nullptr)
        cfg_.partitions->on_keypad_ack(static_cast<uint8_t>(payload[0]));
    } else if (src == 0xCF) {
      // 0xCF marks a checksum failure on the primary (yellow-wire) UART.
      note_chksum_failure_("primary bus");
    } else if (src == static_cast<int>(PacketType::UNRECOGNIZED)) {
      note_unrecognized_(payload, size);
    }
  }
  // Green-wire packets (type 1) come from expansion devices and RF receivers.
  else if (type == 1) {
    if (src == 0xFA && size == K_FA_EXT_ZONE_MESSAGE_LENGTH && static_cast<uint8_t>(payload[0]) < 0xF0) {
      // Wired expansion module zone packet.  The status reply (F0 or F4) is the
      // same length and is not decoded.
      if (cfg_.zones != nullptr && !cfg_.zones->on_expander_zone_packet(payload, size))
        note_chksum_failure_("expander zone packet");
    } else if (src == 0xFB && size == K_RF_ZONE_MESSAGE_LENGTH) {
      // RF receiver zone packet — empty return signals checksum failure.
      if (cfg_.zones != nullptr) {
        std::string serial = cfg_.zones->on_rf_zone_packet(payload, size);
        if (serial.empty()) {
          note_chksum_failure_("RF zone packet");
        } else if (cfg_.rf_sensor != nullptr) {
          cfg_.rf_sensor->process(serial);
        }
      }
    }
  }
}

// Count a checksum failure, or log and discard it if the device has not
// been up long enough for the count to mean anything.  See K_CHKSUM_SETTLE_US
// for why the early window is excluded.
void PacketDispatcher::note_chksum_failure_(const char *what) {
  if (esp_timer_get_time() < K_CHKSUM_SETTLE_US) {
    ESP_LOGI(TAG,
             "Checksum failure (%s) %llu ms after boot — inside the "
             "settle window, not counted.",
             what, static_cast<unsigned long long>(esp_timer_get_time() / 1000));
    return;
  }
  chksum_failures_++;
}

// The bytes themselves are logged by print_packet_().
void PacketDispatcher::note_unrecognized_(const char *payload, int size) {
  // FB or FA sent at 2400 baud but read at 4800: the poll went unanswered.
  const uint8_t first = size > 0 ? static_cast<uint8_t>(payload[0]) : 0;
  if (first == 0x9E || first == 0x98)
    ESP_LOGW(TAG, "Missed an %s poll: its first byte was read at the wrong baud rate.",
             first == 0x9E ? "RF receiver (FB)" : "expander (FA)");
  if (esp_timer_get_time() < K_CHKSUM_SETTLE_US) {
    ESP_LOGI(TAG, "Unrecognized message inside the settle window after boot, not counted.");
    return;
  }
  unrecognized_messages_++;
}

// ---------------------------------------------------------------------------
// F7 / assembled legacy-SE status frame decode
//
// Byte layout (offsets into cbuf):
//   [1..4]  — keypad address bits (4 bytes × 8 bits = 32 keypad addresses)
//   [5]     — faulted / checked / bypassed zone number (BCD); during the
//             exit delay, the seconds left (45, 44, ... 01)
//   [6]     — beep count (low 3 bits), night flag (bit 4)
//   [7]     — fire, system_flag, ready, armed_stay, low_battery, check, fire_zone
//   [8]     — in_alarm, ac_power, chime, bypass, program_mode, instant, armed_away, zone_alarm
//   [10]    — cursor position in prompt
//   [12..27]— prompt line 1 (16 bytes, extended-char encoded)
//   [28..43]— prompt line 2 (16 bytes, extended-char encoded)
// ---------------------------------------------------------------------------

StatusFlags PacketDispatcher::decode_status_flags_(const char *cbuf, int size) {
  StatusFlags flags;

  // The layout below indexes up to cbuf[43] unconditionally.  Reject
  // anything shorter rather than relying on the caller having zeroed a
  // larger buffer first.
  if (size < 44) {
    ESP_LOGW(TAG, "Status frame too short (%d bytes, need 44); ignoring.", size);
    return flags;
  }

  // Keypad activity bytes — used to resolve the active partition.
  flags.keypad[0] = cbuf[1];
  flags.keypad[1] = cbuf[2];
  flags.keypad[2] = cbuf[3];
  flags.keypad[3] = cbuf[4];

  // Identify the active partition by matching keypad address bits.
  flags.partition = 0;
  if (cfg_.partitions != nullptr) {
    for (const auto &p : cfg_.partitions->partitions()) {
      // Each keypad address maps to a specific bit in cbuf[1..4].
      // byte index = (addr >> 3) + 1, bit index = addr & 0x07
      if (cbuf[(p.assigned_keypad >> 3) + 1] & (0x01 << (p.assigned_keypad & 0x07))) {
        flags.partition = p.partition;
        break;
      }
    }
  }

  // Byte 5 is the displayed zone in BCD, which only reaches 99.  Read it
  // unsigned: as a plain char, 0x91-0x99 went negative through to_dec().
  const uint8_t zone_byte = static_cast<uint8_t>(cbuf[5]);
  flags.zone = to_dec(zone_byte);
  flags.beeps = cbuf[6] & K_BIT_MASK_BYTE1_BEEP;

  flags.fire = ((cbuf[7] & K_BIT_MASK_BYTE2_FIRE) > 0);
  flags.system_flag = ((cbuf[7] & K_BIT_MASK_BYTE2_SYSTEM_FLAG) > 0);
  flags.ready = ((cbuf[7] & K_BIT_MASK_BYTE2_READY) > 0);
  flags.night = ((cbuf[6] & K_BIT_MASK_BYTE1_NIGHT) > 0);
  flags.armed_stay = ((cbuf[7] & K_BIT_MASK_BYTE2_ARMED_STAY) > 0);
  flags.low_battery = ((cbuf[7] & K_BIT_MASK_BYTE2_LOW_BAT) > 0);
  flags.check = ((cbuf[7] & K_BIT_MASK_BYTE2_CHECK_FLAG) > 0);
  flags.fire_zone = ((cbuf[7] & K_BIT_MASK_BYTE2_ALARM_ZONE) > 0);

  flags.in_alarm = ((cbuf[8] & K_BIT_MASK_BYTE3_IN_ALARM) > 0);
  flags.ac_power = ((cbuf[8] & K_BIT_MASK_BYTE3_AC_POWER) > 0);
  flags.chime = ((cbuf[8] & K_BIT_MASK_BYTE3_CHIME_MODE) > 0);
  flags.bypass = ((cbuf[8] & K_BIT_MASK_BYTE3_BYPASS) > 0);
  flags.program_mode = static_cast<bool>(cbuf[8] & K_BIT_MASK_BYTE3_PROGRAM);
  flags.instant = ((cbuf[8] & K_BIT_MASK_BYTE3_INSTANT) > 0);
  flags.armed_away = ((cbuf[8] & K_BIT_MASK_BYTE3_ARMED_AWAY) > 0);

  if (!flags.system_flag)
    flags.alarm = ((cbuf[8] & K_BIT_MASK_BYTE3_ZONE_ALARM) > 0);

  flags.promptPos = cbuf[10];
  flags.backlight = ((cbuf[12] & 0x80) > 0);

  // The backlight bit is encoded in the MSB of the first prompt byte;
  // strip it before processing characters.
  char stripped_byte12 = cbuf[12] & 0x7F;

  translate_prompt(&cbuf[12], stripped_byte12, flags.prompt1);
  translate_prompt(&cbuf[28], cbuf[28], flags.prompt2);

  // Zones of 100 and up (and three-digit device numbers such as "CHECK
  // 103") do not fit byte 5's BCD.  Above 0x90 the byte cannot be
  // trusted, so the number is taken from the display text instead -- the
  // threshold upstream (Dilbert66) uses.  Zones 91-99 take this path too
  // and parse to the same number.  A text with no number gives 0, no
  // zone: "Alarm Canceled" comes with byte 5 CA, which read as BCD was
  // zone 130, and "Test In Progress" with DD.
  if (zone_byte > 0x90) {
    const int z = zone_from_prompt(flags.prompt1);
    flags.zone = z > 0 ? z : 0;
  }

  return flags;
}

// Translate 16 bytes of panel prompt text into a 16-char null-terminated
// UTF-8 string in 'out' (out must be at least 17 bytes).  Extended
// characters (>0x7F) are expanded in place to their two-byte UTF-8 form
// via the panel's custom mapping (shift_extended_char).
void PacketDispatcher::translate_prompt(const char *src, char first_byte, char *out) {
  char in[17] = {};
  memcpy(in, src, 16);
  in[0] = first_byte;

  // Two-cursor expansion: read from 'in', write to 'out'.  The previous
  // in-place shifting version wrote past the end of its own buffer for
  // any extended char, and silently dropped the last character on every
  // expansion.  Here the output is bounded explicitly and the string is
  // terminated at its real length.
  size_t o = 0;
  const size_t cap = K_PROMPT_OUT_CHARS;
  for (size_t i = 0; i < 16 && o < cap; i++) {
    const uint8_t c = static_cast<uint8_t>(in[i]);
    if (c == 0)
      break;
    if (c > 0x7F) {
      // Extended char: expand to its 2-byte UTF-8 form.  Stop rather
      // than emit a truncated (invalid) sequence if only one byte fits.
      const uint8_t u = static_cast<uint8_t>(shift_extended_char(in[i]));
      if (o + 2 > cap)
        break;
      out[o++] = static_cast<char>(0xC0 | ((u >> 6) & 0x1F));
      out[o++] = static_cast<char>(0x80 | (u & 0x3F));
    } else {
      out[o++] = static_cast<char>(c);
    }
  }
  out[o] = '\0';
}

// ---------------------------------------------------------------------------
// Legacy Vista20 SE multi-packet assembly
//
// The SE protocol sends the equivalent of one F7 frame as a sequence of
// small 5-byte packets with varying first bytes:
//   - First packet  : payload[0] != 0xFE/0xFF, size == 5
//   - 0xFE packet   : first continuation, index 1
//   - 0xFF packets  : further continuations, index 2..7
//   - 0xF8 packet   : 33-byte final chunk, index 8 (frame complete)
//
// Returns true only when legacy_packet_index_ reaches 8 and the assembled
// frame in legacy_cmd_buffer_ is complete and ready for decode_status_flags().
// ---------------------------------------------------------------------------

bool PacketDispatcher::assemble_legacy_se_(const char *payload, int size) {
  const uint8_t b0 = static_cast<uint8_t>(payload[0]);

  if (b0 != 0xFE && b0 != 0xFF && size == 5) {
    legacy_packet_index_ = 0;
    memset(legacy_cmd_buffer_, '\0', sizeof(legacy_cmd_buffer_));
    legacy_cmd_buffer_[4] = static_cast<char>(0x80);
    for (int i = 0; i < 5; i++)
      legacy_cmd_buffer_[i + 5] = payload[i];
  } else if (b0 == 0xFE && size == 5) {
    legacy_packet_index_ = 1;
    for (int i = 1; i < 5; i++)
      legacy_cmd_buffer_[i + 11] = payload[i];
  } else if (b0 == 0xFF && size == 5 && legacy_packet_index_ > 0 && legacy_packet_index_ < 8) {
    legacy_packet_index_++;
    for (int i = 1; i < 5; i++)
      legacy_cmd_buffer_[i + 11 + (legacy_packet_index_ - 1) * 4] = payload[i];
  } else if (b0 == 0xF8 && size == 33) {
    legacy_packet_index_ = 8;
    memcpy(&legacy_cmd_buffer_[12], &payload[1], 32);
  } else {
    legacy_packet_index_ = 0;
  }

  if (legacy_packet_index_ == 8) {
    legacy_cmd_buffer_[44] = '\0';
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// F9 LRR (Contact-ID) packet handler
//
// Decodes the Contact-ID event fields from the raw F9 bytes and publishes
// a human-readable string to cfg_.lrr_sensor.
//
// F9 payload layout (partial):
//   [2]  — must be non-zero (message present)
//   [3]  — message type; 0x58 = Contact-ID
//   [8]  — high nibble = qualifier (1=event/open, 3=restore/close)
//          low nibble + [9] = CID code (BCD)
//   [10] — partition number
//   [11] — data high nibble (zone/user, shifted)
//   [12] — data low nibble (zone/user)
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// F8 status table
//
// The panel sends a table to the device at ECP address 25, one record per
// frame, whenever something in it changes (and in full after an AC power
// event).  Two kinds of frame are used:
//
//   F8 <addr> 10 5A 00 03 0A 0A <b0> .. <b9> <chk>     zone fault map
//   F8 <addr> 12|1C 5A 03 <partition groups> ...        partition status
//
// In the zone fault map, data byte n, bit b is zone 8n + b + 1.  Seen in
// the logs: 80 in b0 for zone 8, and 01 / 08 / 10 in b1 for zones 9 / 12 /
// 13.  The partition status frame is described in handle_f8_status_().
// The top two bits of <addr> are a sequence field.
//
// Other records are left alone until their meaning is pinned down.  Record
// 08 byte 11 tracks AC power (01 lost, 00 restored).
// ---------------------------------------------------------------------------

void PacketDispatcher::handle_f8_status_(const char *payload, int size) {
  // Partition status: F8 <addr> <len> 5A 03, then a 4-byte group per
  // partition from byte 5.  Two forms: length 12 is the three groups alone,
  // sent on arming changes; length 1C appends a sub-record, usually 01, the
  // map of zones in alarm.  In each group, as far as testing shows:
  //   byte 0: 80 armed stay; 01 fire sounding, 20 fire in memory
  //           (fire went 21 -> 20 -> 00 through silence and reset)
  //   byte 1: 04 armed away; 01 alarm sounding, 02 in memory
  //           (a flood went 03 -> 02 -> 00, disarmed and armed alike)
  //   byte 2: 02 for partition 1, 01 for the others; byte 3: 00
  // Each arming change came ~1.1 s before the keypad showed it.  Only the
  // alarm state is used: a report of none ends the alarm hold at once (see
  // PartitionManager::on_partition_status()).  The arming bits are masked
  // off, and any bit not yet identified (night, instant) counts as an
  // alarm, so the hold then ends by the keypad rotation or the TTL.
  constexpr int k_status_short_size = 21;   // F8, addr, len 12, 18-byte body
  constexpr int k_status_long_size = 31;    // F8, addr, len 1C, 28-byte body
  constexpr uint8_t k_arming_bits0 = 0x80;  // armed stay
  constexpr uint8_t k_arming_bits1 = 0x04;  // armed away
  const uint8_t len = static_cast<uint8_t>(payload[2]);
  if (((size == k_status_short_size && len == 0x12) || (size == k_status_long_size && len == 0x1C)) &&
      static_cast<uint8_t>(payload[3]) == 0x5A && payload[4] == 0x03) {
    if (cfg_.partitions != nullptr && cfg_.zones != nullptr) {
      for (uint8_t p = 1; p <= 3; p++) {
        const int g = 5 + 4 * (p - 1);
        const uint8_t b0 = static_cast<uint8_t>(payload[g]) & ~k_arming_bits0;
        const uint8_t b1 = static_cast<uint8_t>(payload[g + 1]) & ~k_arming_bits1;
        cfg_.partitions->on_partition_status(p, b0 != 0 || b1 != 0, *cfg_.zones, cfg_.ttl);
      }
    }
    return;
  }

  constexpr int k_record03_size = 19;  // F8, addr, len, 16-byte body
  constexpr int k_bitmap_offset = 8;
  constexpr int k_bitmap_len = 10;
  if (size != k_record03_size || static_cast<uint8_t>(payload[2]) != 0x10 || static_cast<uint8_t>(payload[3]) != 0x5A ||
      payload[4] != 0x00 || payload[5] != 0x03)
    return;

  if (cfg_.aui != nullptr && cfg_.zones != nullptr)
    cfg_.aui->on_zone_status_push(reinterpret_cast<const uint8_t *>(&payload[k_bitmap_offset]), k_bitmap_len,
                                  *cfg_.zones);
}

void PacketDispatcher::handle_lrr_packet_(const char *payload, int size) {
  if (size < 13)
    return;

  if (payload[2] == 0 || static_cast<uint8_t>(payload[3]) != 0x58)
    return;

  // Decode Contact-ID fields.
  const int c_raw = (static_cast<int>(0x0F & payload[8]) << 8) | static_cast<uint8_t>(payload[9]);
  const int c = to_dec(c_raw);
  const uint8_t qual = static_cast<uint8_t>(0xF0 & payload[8]) >> 4;
  const int data = to_dec((static_cast<uint8_t>(payload[12]) >> 4) | (static_cast<uint8_t>(payload[11]) << 4));
  const uint8_t partition = static_cast<uint8_t>(payload[10]);

  if (c == 0)
    return;

  char msg[100];
  format_cid(msg, sizeof(msg), qual, c, data, partition);

  if (cfg_.lrr_sensor != nullptr)
    cfg_.lrr_sensor->process(msg);
}

// On an SE panel a device asks to be polled by sending a byte with only its own
// address bit clear (addresses 0-7): FD is address 1, the zone expander.  It
// arrives in the keypad time slot, but SE keys are 5-bit values, 1F or lower.
// Returns the address, or -1 if the byte is not a request.
static constexpr int se_poll_request_address(uint8_t value) {
  for (int address = 0; address < 8; address++) {
    if (value == static_cast<uint8_t>(~(1u << address)))
      return address;
  }
  return -1;
}
static_assert(se_poll_request_address(0xFD) == 1 && se_poll_request_address(0xFE) == 0 &&
                  se_poll_request_address(0x7F) == 7 && se_poll_request_address(0xFF) == -1 &&
                  se_poll_request_address(0x1F) == -1 && se_poll_request_address(0x98) == -1,
              "SE poll requests");

// ---------------------------------------------------------------------------
// Packet logging
//
// Logs the raw bytes of every received packet.  Without DEBUG_LOG the
// payload is truncated to 8 bytes to keep the output readable.
// ---------------------------------------------------------------------------

void PacketDispatcher::print_packet_(const char *cbuf, int type, int src, int len) {
  PacketType source = static_cast<PacketType>(src);

  // Checksum failures always log at ERROR and unrecognized messages at
  // WARN.  All other packets log at DEBUG, so skip the expensive string/time formatting when the build
  // is compiled below DEBUG — this runs for every received packet.
#if ESPHOME_LOG_LEVEL < ESPHOME_LOG_LEVEL_DEBUG
  if (source != PacketType::CHKSUM_FAIL && source != PacketType::UNRECOGNIZED)
    return;
#endif

  // NOTE: do not gate this on esp_log_level_get().  ESPHome #undefs the
  // IDF ESP_LOGx macros and routes them through its own logger, gated on
  // the compile-time ESPHOME_LOG_LEVEL above.  The IDF runtime level is
  // unrelated and is left at CONFIG_LOG_DEFAULT_LEVEL_ERROR, so testing
  // it here would suppress every packet line in every build.
  const bool is_chksum_fail = (source == PacketType::CHKSUM_FAIL);

  // A byte or two of noise can come ahead of a request, so look at the last one.
  const int request_address = (type == 1 && source == PacketType::LEGACY_PROTOCOL && len > 0)
                                  ? se_poll_request_address(static_cast<uint8_t>(cbuf[len - 1]))
                                  : -1;

  // 8 bytes is the widest tag ("KPDL" plus margin for future additions).
  char device[8];
  switch (source) {
    case PacketType::UNSPECIFIED:
    case PacketType::UNRECOGNIZED:
      snprintf(device, sizeof(device), "EXT");
      break;
    case PacketType::ZONE_PROGRAMMING:
      snprintf(device, sizeof(device), "PRG");
      break;
    case PacketType::STATUS_TABLE:
      // F8 traffic to address 25: the RIS (Total Connect) status table.
      snprintf(device, sizeof(device), "RIS");
      break;
    case PacketType::CHKSUM_FAIL:
      snprintf(device, sizeof(device), "CHK");
      break;
    case PacketType::EXPANDER:
      snprintf(device, sizeof(device), "EXP");
      break;
    case PacketType::RF_RECEIVER:
      snprintf(device, sizeof(device), "RFR");
      break;
    case PacketType::AUI:
      snprintf(device, sizeof(device), "AUI");
      break;
    case PacketType::KEYPAD_ACK:
      snprintf(device, sizeof(device), "KPA");
      break;
    case PacketType::KEYPAD_ECHO:
      snprintf(device, sizeof(device), "KPE");
      break;
    case PacketType::KEYPAD:
      snprintf(device, sizeof(device), "KPD");
      break;
    case PacketType::LEGACY_PROTOCOL:
      if (request_address < 0) {
        snprintf(device, sizeof(device), "KPDL");
      } else if (request_address == K_SE_EXPANDER_ADDRESS) {
        snprintf(device, sizeof(device), "EXP");
      } else {
        snprintf(device, sizeof(device), "EXT");
      }
      break;
    case PacketType::LONG_RANGE_RADIO:
      snprintf(device, sizeof(device), "LRR");
      break;
    default:
      snprintf(device, sizeof(device), "   ");
      break;
  }

  struct timeval tv_now;
  gettimeofday(&tv_now, NULL);
  char time_str[16];
  struct tm timeinfo;
  localtime_r(&tv_now.tv_sec, &timeinfo);
  const size_t tlen = strftime(time_str, sizeof(time_str), "%H:%M:%S", &timeinfo);
  snprintf(time_str + tlen, sizeof(time_str) - tlen, ".%03ld", tv_now.tv_usec / 1000);

  char s2[48];
  if (type == 0) {
    snprintf(s2, sizeof(s2), "(PANEL-->%s) [%s]", device, time_str);
  } else {
    snprintf(s2, sizeof(s2), "(%s-->PANEL) [%s]", device, time_str);
  }

  bool abbr = false;
#ifndef DEBUG_LOG
  if (len > 8) {
    len = 8;
    abbr = true;
  }
#endif
  // Fixed hex buffer instead of an appending std::string — removes the
  // per-packet heap allocations from this task's 4 KB stack budget.
  char hex[3 * 48 + 4];
  size_t pos = 0;
  if (len < 0)
    len = 0;
  // A touchscreen command carries the user code in plain text after 88 EC
  // (arm, disarm, bypass) or 80 EC (the code check, which then repeats the
  // code as 0x60 + each digit).  Everything after the marker prints as **,
  // the checksum included: it would give away the digits' sum.
  //
  // Keys sent from an AUI address (keys_from_aui, or a touchscreen's console)
  // can hold a code as well: with four digits in a row, they all print as **.
  const bool from_aui = source == PacketType::AUI && type != 0;
  const bool key_code = from_aui && aui_keys_hold_code(cbuf, len);
  bool masking = false;
  for (int c = 0; c < len && pos + 4 < sizeof(hex); c++) {
    const auto b = static_cast<uint8_t>(cbuf[c]);
    if (masking) {
      pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "** "));
      continue;
    }
    pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "%02X ", b));
    const auto prev = c > 0 ? static_cast<uint8_t>(cbuf[c - 1]) : 0;
    masking = (from_aui && b == 0xEC && (prev == 0x80 || prev == 0x88)) || (key_code && c == 1);
  }
  if (abbr && pos + 4 < sizeof(hex))
    pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "..."));
  hex[pos] = '\0';

  if (request_address >= 0) {
    ESP_LOGD(TAG, "%s %s poll request, address %d", s2, hex, request_address);
  } else if (is_chksum_fail) {
    ESP_LOGE(TAG, "%s %s", s2, hex);
  } else if (source == PacketType::UNRECOGNIZED) {
    ESP_LOGW(TAG, "%s %s", s2, hex);
  } else {
    ESP_LOGD(TAG, "%s %s", s2, hex);
  }
}

#ifdef DEBUG_LOG
// ---------------------------------------------------------------------------
// Passive AUI decode (debug log only)
//
// Puts readable lines beside the hex for touchscreen traffic.  It only
// listens: nothing here sends on the bus or changes state.  The meanings
// below were worked out from captures on a VISTA-20P rev 10 with two
// touchscreens (December 2026); codes not yet seen print in hex.
//
// Touchscreen -> panel, the reply to its F6 poll:
//   byte 0  sequence (top two bits) | 0x20 for a query | keypad address
//   byte 1  length of the rest, checksum included
//   Query:  00, sequence2, command, 1 byte, then text: 0xF5 is "=" and
//           0xFB is ";", ending in a two-letter verb.  "EI=0;EJ=14;EC=1;Cl"
//           reads event-log entry 1 (the newest); "...;Ca" counts entries.
//           EI is the partition (0 = all), EJ the category: 14 = all,
//           1 = alarms, 3 = troubles, 5 = bypasses, 7 = arming and
//           disarming, 15 = system.
//           "b EI=1;EJ=n;EC=1;Cl" asks for a zone list: EJ 2 = faulted
//           (the query our own AUI address sends), 3 = troubles, 4 = in
//           alarm, 5 = bypassed.
//           A command such as a bypass carries the user code in plain
//           text after 88 EC; its digits are masked here.  The code check
//           ("k" 0A, sent before a code-protected screen) is 80 EC <code>
//           F5 EC <the code again, each digit as 0x60 + d>; everything
//           after its 80 EC is masked.  The panel answers FE EC "000" 00
//           "1" when the code is accepted and FE EC "???" when not.
//   Keys:   console-mode key codes, the same ones our keypad sends.
//
// Panel -> touchscreen (F2):
//   FE FE EC a b 01 d       answer to the 10 s status poll: a = arming,
//                           b = ready, d = the condition on show
//   c 02 EC=1;El= EC a b 01 d
//                           the same, broadcast to every touchscreen on
//                           each change (AUIManager reads d as "kind")
//   FE FE FE FE EC "P1 ..." an event-log entry, e.g.
//                           "P1 12/11 09:27PM R383 Z013"
//   FE FE FE FE [EC 10 00 17]
//                           a zone list, here 10 and 17; empty without EC
//   FE FE FE EC 10 00 1 00 3 00 PATIO DOOR
//                           a zone record from "b EI=p;EC=n;Cl", entry n
//                           of partition p's zone table: zone, zone type,
//                           input kind (1 hardwired, 3 wireless, 5 keyfob
//                           button, 9 keypad panic, 0 device), name.  The
//                           touchscreens read the whole table after the
//                           panel leaves program mode.
// ---------------------------------------------------------------------------

namespace {

// The touchscreens' routine traffic -- status polls and their answers,
// the status broadcast, the clock and keep-alive queries -- runs to about
// 12 lines a minute with two touchscreens.  It logs under its own tag so
// it can be silenced alone ("logs: vista-aui-poll: INFO") while the rarer
// lines (commands, lists, zone records, event log, keys) stay on.
constexpr const char *TAG_POLL = "vista-aui-poll";

uint8_t aui_target(uint8_t bits) {
  switch (bits) {
    case 0x40:
      return 6;
    case 0x20:
      return 5;
    case 0x04:
      return 2;
    case 0x02:
      return 1;
    default:
      return 0;
  }
}

const char *aui_arming_name(uint8_t v) {
  switch (v) {
    case 0x01:
      return "disarmed";
    case 0x02:
      return "armed away";
    default:
      return nullptr;
  }
}

const char *aui_condition_name(uint8_t v) {
  switch (v) {
    case 0x01:
      return "normal";
    case 0x02:
      return "exit delay";
    case 0x03:
      return "entry delay";
    case 0x04:
      return "burglary alarm";
    case 0x05:
      return "check/trouble";
    case 0x06:
      return "zone faulted";
    case 0x07:
      return "fire";
    case 0x0B:
      return "low battery";
    default:
      return nullptr;
  }
}

// Key bytes from a touchscreen in console mode.  The 6270's emergency
// keys send 0C (fire) and 0D (panic); its Silence button sends a plain 1
// with no code (December 2026 capture).
char aui_key_char(uint8_t k) {
  if (k <= 9)
    return static_cast<char>('0' + k);
  switch (k) {
    case 0x0A:
      return '*';
    case 0x0B:
      return '#';
    case 0x0C:
      return 'F';
    case 0x0D:
      return 'M';
    case 0x0E:
      return 'P';
    case 0x0F:
      return 'G';
    default:
      return (k >= 0x1C && k <= 0x1F) ? static_cast<char>('A' + (k - 0x1C)) : '?';
  }
}

}  // namespace

void PacketDispatcher::log_aui_traffic_(const char *payload, int size, int type) {
  const auto *p = reinterpret_cast<const uint8_t *>(payload);

  if (type != 0) {
    // Touchscreen -> panel.  Size counts the address, length and checksum.
    if (size < 4 || p[1] + 2 != size)
      return;
    const uint8_t addr = p[0] & 0x1F;
    const int end = size - 1;  // checksum

    if ((p[0] & 0x20) == 0) {
      char keys[2 * 16 + 1];
      size_t k = 0;
      const bool code = aui_keys_hold_code(payload, size);
      for (int i = 2; i < end && k + 2 < sizeof(keys); i++) {
        keys[k++] = code && p[i] <= 9 ? '*' : aui_key_char(p[i]);
        keys[k++] = ' ';
      }
      keys[k > 0 ? k - 1 : 0] = '\0';
      ESP_LOGD(TAG, "AUI %d keys: %s", addr, keys);
      return;
    }

    if (size < 7)
      return;
    char text[48];
    size_t t = 0;
    bool code = false;  // inside the user code that follows 88 EC
    for (int i = 6; i < end && t + 5 < sizeof(text); i++) {
      if (p[i] == 0x80 && i + 1 < end && p[i + 1] == 0xEC) {
        // The code check: the second copy of the code is not digits, so
        // nothing after the marker is shown.
        const int n = snprintf(text + t, sizeof(text) - t, "<80><EC>(code check, masked)");
        t = std::min(t + static_cast<size_t>(n > 0 ? n : 0), sizeof(text) - 1);
        break;
      }
      if (p[i] == 0xEC && i > 6 && p[i - 1] == 0x88)
        code = true;
      else if (code && !(p[i] >= '0' && p[i] <= '9'))
        code = false;
      if (code && p[i] >= '0' && p[i] <= '9')
        text[t++] = '*';
      else if (p[i] == 0xF5)
        text[t++] = '=';
      else if (p[i] == 0xFB)
        text[t++] = ';';
      else if (p[i] >= 0x20 && p[i] < 0x7F)
        text[t++] = static_cast<char>(p[i]);
      else
        t += static_cast<size_t>(snprintf(text + t, sizeof(text) - t, "<%02X>", p[i]));
    }
    text[t] = '\0';
    // Remember which list was asked for: the answer does not say.
    const char *ej = strstr(text, "EJ=");
    if (ej != nullptr)
      aui_last_list_[addr & 0x07] = static_cast<uint8_t>(atoi(ej + 3));
    const uint8_t cmd = p[4];
    // Remember the query too: a bare number in the answer means different
    // things depending on what was asked.
    snprintf(aui_last_query_[addr & 0x07], sizeof(aui_last_query_[0]),
             (cmd >= 0x20 && cmd < 0x7F) ? "%c %s" : "<%02X> %s", cmd, text);
    const bool routine = strcmp(text, "CC") == 0 || strcmp(text, "EC=1;Cl") == 0 || strcmp(text, "EC=3;Cl") == 0;
    const char *tag = routine ? TAG_POLL : TAG;
    if (cmd >= 0x20 && cmd < 0x7F)
      ESP_LOGD(tag, "AUI %d query: %c %s", addr, cmd, text);
    else
      ESP_LOGD(tag, "AUI %d query: <%02X> %s", addr, cmd, text);
    return;
  }

  // Panel -> touchscreen.  The shortest answer is a single FE and one
  // digit (11 bytes, e.g. the partition count).
  if (size < 11 || p[0] != 0xF2)
    return;
  const uint8_t target = aui_target(p[2]);

  // The answer to the code check (see above): FE EC "000" 00 "1" 00 when
  // the code is accepted, FE EC "???" when it is refused (December 2026
  // capture, master code).  The fields of the accepted answer are shown
  // as sent until their meaning is known.
  if (p[8] == 0xFE && p[9] == 0xEC && strncmp(aui_last_query_[target & 0x07], "k <80><EC>", 10) == 0) {
    if (p[10] == '?') {
      ESP_LOGD(TAG, "AUI %d code check: refused", target);
    } else {
      char fields[24];
      size_t f = 0;
      for (int i = 10; i < size - 1 && f + 2 < sizeof(fields); i++)
        fields[f++] = (p[i] >= 0x20 && p[i] < 0x7F) ? static_cast<char>(p[i]) : ' ';
      while (f > 0 && fields[f - 1] == ' ')
        f--;
      fields[f] = '\0';
      ESP_LOGD(TAG, "AUI %d code check: accepted (%s)", target, fields);
    }
    return;
  }

  // A bare number after one or more FE: a count ("b EI=1;Ca" -> 37) or
  // the configuration counter ("k EC=3;Cl" -> 14, raised by program mode;
  // the touchscreens re-read the zone table when it changes).  Only the
  // query says which.
  {
    int i = 8;
    while (i < size - 1 && p[i] == 0xFE)
      i++;
    int j = i;
    while (j < size - 1 && p[j] >= '0' && p[j] <= '9')
      j++;
    if (i > 8 && j > i && j == size - 1 && j - i < 8) {
      char num[8];
      memcpy(num, &p[i], j - i);
      num[j - i] = '\0';
      const char *q = aui_last_query_[target & 0x07];
      if (strcmp(q, "k EC=3;Cl") == 0) {
        ESP_LOGD(TAG_POLL, "AUI %d config counter: %s", target, num);
      } else {
        const size_t ql = strlen(q);
        const bool count = ql >= 2 && strcmp(q + ql - 2, "Ca") == 0;
        ESP_LOGD(TAG, "AUI %d %s (%s): %s", target, count ? "count" : "value", q[0] != '\0' ? q : "?", num);
      }
      return;
    }
  }

  if (size < 13)
    return;

  // Zone list: FE FE FE FE, then EC and the zones (00-separated), or
  // nothing when the list is empty.
  if (p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xFE && p[11] == 0xFE &&
      (size == 13 || (p[12] == 0xEC && p[13] >= '0' && p[13] <= '9'))) {
    char zones[48];
    size_t z = 0;
    for (int i = 13; i < size - 1 && z + 2 < sizeof(zones); i++)
      zones[z++] = p[i] == 0x00 ? ' ' : static_cast<char>(p[i]);
    zones[z] = '\0';
    const uint8_t list = aui_last_list_[target & 0x07];
    const char *name = nullptr;
    switch (list) {
      case 2:
        name = "faulted";
        break;
      case 3:
        name = "trouble";
        break;
      case 4:
        name = "in-alarm";
        break;
      case 5:
        name = "bypassed";
        break;
      default:
        break;
    }
    if (name != nullptr)
      ESP_LOGD(TAG, "AUI %d %s zones: %s", target, name, z > 0 ? zones : "none");
    else
      ESP_LOGD(TAG, "AUI %d zone list EJ=%d: %s", target, list, z > 0 ? zones : "none");
    return;
  }

  // Zone record: FE FE FE EC, then zone, type, input kind and name,
  // 00-separated (the name is absent for keyfob buttons and panics).
  if (p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xFE && p[11] == 0xEC && p[12] >= '0' && p[12] <= '9') {
    const char *field[4] = {"", "", "", ""};
    char rec[48];
    int nf = 0;
    int r = 0;
    field[nf++] = rec;
    for (int i = 12; i < size - 1 && r + 1 < static_cast<int>(sizeof(rec)); i++) {
      if (p[i] == 0x00) {
        rec[r++] = '\0';
        if (nf < 4)
          field[nf++] = &rec[r];
      } else {
        rec[r++] = static_cast<char>(p[i]);
      }
    }
    rec[r] = '\0';
    ESP_LOGD(TAG, "AUI %d zone record: zone %s, type %s, input %s, \"%s\"", target, field[0], field[1], field[2],
             field[3]);
    return;
  }

  if (size < 15)
    return;

  // The fixed 01 and small codes tell a status answer from configuration
  // replies of the same length read after program mode ("30 00 34 39").
  const bool poll_answer =
      p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xEC && p[1] == 0x0E && p[13] == 0x01 && p[11] < 0x20 && p[14] < 0x20;
  const bool broadcast = p[8] == 0x63 && p[1] == 0x16 && size >= 24 && p[18] == 0xEC && p[21] == 0x01;
  if (poll_answer || broadcast) {
    const uint8_t now[3] = {poll_answer ? p[11] : p[19], poll_answer ? p[12] : p[20], poll_answer ? p[14] : p[22]};

    char arming[16];
    char ready[16];
    char cond[24];
    const char *a = aui_arming_name(now[0]);
    const char *c = aui_condition_name(now[2]);
    if (a != nullptr)
      snprintf(arming, sizeof(arming), "%s", a);
    else
      snprintf(arming, sizeof(arming), "arming %02X", now[0]);
    if (now[1] == 0x01 || now[1] == 0x02)
      snprintf(ready, sizeof(ready), "%s", now[1] == 0x01 ? "ready" : "not ready");
    else
      snprintf(ready, sizeof(ready), "ready %02X", now[1]);
    if (c != nullptr)
      snprintf(cond, sizeof(cond), "%s", c);
    else
      snprintf(cond, sizeof(cond), "condition %02X", now[2]);
    if (broadcast)
      ESP_LOGD(TAG_POLL, "AUI broadcast status: %s, %s, %s", arming, ready, cond);
    else
      ESP_LOGD(TAG_POLL, "AUI %d status: %s, %s, %s", target, arming, ready, cond);
    return;
  }

  if (p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xFE && p[11] == 0xFE && p[12] == 0xEC && p[13] == 'P') {
    char entry[32];
    const int n = size - 14;  // text runs from byte 13 up to the checksum
    if (n <= 0 || n >= static_cast<int>(sizeof(entry)))
      return;
    memcpy(entry, &p[13], n);
    entry[n] = '\0';

    unsigned part = 0;
    int code = 0;
    int who = 0;
    char date[8];
    char time_s[10];
    char qual = 0;
    char kind = 0;
    if (sscanf(entry, "P%u %7s %9s %c%3d %c%3d", &part, date, time_s, &qual, &code, &kind, &who) == 7 &&
        (qual == 'E' || qual == 'R')) {
      char cid[100];
      format_cid(cid, sizeof(cid), qual == 'E' ? 1 : 3, code, who, static_cast<uint8_t>(part));
      ESP_LOGD(TAG, "AUI %d event log: %s %s %s", target, date, time_s, cid);
    } else {
      ESP_LOGD(TAG, "AUI %d event log: %s", target, entry);
    }
  }
}
#endif

}  // namespace esphome::alarm_panel
