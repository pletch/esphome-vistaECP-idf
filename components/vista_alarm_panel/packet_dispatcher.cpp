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

#include "packet_dispatcher.h"
#include "sensor_interfaces.h"
#include "panel_text.h"
#include "translation.h"
#include "helper_funcs.h"
#include "LRR_strings.h"
#include "esp_log.h"
#include "esp_timer.h"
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

  print_packet_(payload, type, src, size);

  // Yellow-wire packets (type 0) are the primary panel-to-keypad stream.
  if (type == 0) {
    if (src == 0xF7) {
      // Standard status frame — decode and update partition/zone state.
      StatusFlags flags = decode_status_flags_(payload, size);
      ESP_LOGI(TAG, "Prompt: %s", flags.prompt1);
      ESP_LOGI(TAG, "Prompt: %s", flags.prompt2);
      ESP_LOGI(TAG, "Beeps: %d", flags.beeps);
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
        ESP_LOGI(TAG, "Prompt: %s", flags.prompt1);
        ESP_LOGI(TAG, "Prompt: %s", flags.prompt2);
        ESP_LOGI(TAG, "Beeps: %d", flags.beeps);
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
    } else if (payload[0] != 0 && src == static_cast<int>(PacketType::KEYPAD_ACK)) {
      // F6 keypad-ACK: advance the outgoing sequence counter.
      if (cfg_.partitions != nullptr)
        cfg_.partitions->on_keypad_ack(static_cast<uint8_t>(payload[0]));
    } else if (src == 0xCF) {
      // 0xCF marks a checksum failure on the primary (yellow-wire) UART.
      note_chksum_failure_("primary bus");
    }
  }
  // Green-wire packets (type 1) come from expansion devices and RF receivers.
  else if (type == 1) {
    if (src == 0xFA && size == K_FA_LEGACY_MESSAGE_LENGTH) {
      // Wired expansion module zone packet.
      if (cfg_.zones != nullptr)
        cfg_.zones->on_expander_zone_packet(payload, size);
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

  // Publish updated failure count to the diagnostic sensor if it changed.
  if (cfg_.chksum_fail_sensor != nullptr && chksum_failures_ != chksum_last_reported_) {
    chksum_last_reported_ = chksum_failures_;
    char buf[12];
    snprintf(buf, sizeof(buf), "%lu", static_cast<unsigned long>(chksum_failures_));
    cfg_.chksum_fail_sensor->publish_state(buf);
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

// ---------------------------------------------------------------------------
// F7 / assembled legacy-SE status frame decode
//
// Byte layout (offsets into cbuf):
//   [1..4]  — keypad address bits (4 bytes × 8 bits = 32 keypad addresses)
//   [5]     — faulted / checked / bypassed zone number (BCD)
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
  // and parse to the same number.
  if (zone_byte > 0x90) {
    const int z = zone_from_prompt(flags.prompt1);
    if (z > 0)
      flags.zone = z;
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

  // Qualifier suffix.
  const char *qual_str;
  if (c < 400) {
    qual_str = (qual == 3) ? " is Cleared" : "";
  } else if (c == 570) {
    qual_str = (qual == 1) ? " is Active" : " is Cleared";
  } else {
    qual_str = (qual == 1) ? " is Restored" : "";
  }

  const char *lrr_str = lrr_msg_lookup(c);

  // lrr_str[0] is 'Z' for zone events, otherwise user events.
  const char *uf = (lrr_str[0] == 'Z') ? "on" : "by user";
  const std::string zn = std::to_string(data);

  char msg[100];
  if (partition) {
    snprintf(msg, sizeof(msg), "CID_%d%03d: %s %s %s%s, Partition %d", qual, c, &lrr_str[1], uf, zn.c_str(), qual_str,
             partition);
  } else {
    snprintf(msg, sizeof(msg), "CID_%d%03d: %s %s %s%s", qual, c, &lrr_str[1], uf, zn.c_str(), qual_str);
  }

  if (cfg_.lrr_sensor != nullptr)
    cfg_.lrr_sensor->process(msg);
}

// ---------------------------------------------------------------------------
// Packet logging
//
// Logs the raw bytes of every received packet.  Without DEBUG_LOG the
// payload is truncated to 8 bytes to keep the output readable.
// ---------------------------------------------------------------------------

void PacketDispatcher::print_packet_(const char *cbuf, int type, int src, int len) {
  PacketType source = static_cast<PacketType>(src);

  // Checksum failures always log at ERROR.  All other packets log at
  // DEBUG, so skip the expensive string/time formatting when the build
  // is compiled below DEBUG — this runs for every received packet.
#if ESPHOME_LOG_LEVEL < ESPHOME_LOG_LEVEL_DEBUG
  if (source != PacketType::CHKSUM_FAIL)
    return;
#endif

  // NOTE: do not gate this on esp_log_level_get().  ESPHome #undefs the
  // IDF ESP_LOGx macros and routes them through its own logger, gated on
  // the compile-time ESPHOME_LOG_LEVEL above.  The IDF runtime level is
  // unrelated and is left at CONFIG_LOG_DEFAULT_LEVEL_ERROR, so testing
  // it here would suppress every packet line in every build.
  const bool is_chksum_fail = (source == PacketType::CHKSUM_FAIL);

  // 8 bytes is the widest tag ("KPDL" plus margin for future additions).
  char device[8];
  switch (source) {
    case PacketType::UNSPECIFIED:
      snprintf(device, sizeof(device), "EXT");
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
    case PacketType::KEYPAD:
      snprintf(device, sizeof(device), "KPD");
      break;
    case PacketType::LEGACY_PROTOCOL:
      snprintf(device, sizeof(device), "KPDL");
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
  for (int c = 0; c < len && pos + 4 < sizeof(hex); c++)
    pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "%02X ", static_cast<uint8_t>(cbuf[c])));
  if (abbr && pos + 4 < sizeof(hex))
    pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "..."));
  hex[pos] = '\0';

  if (is_chksum_fail) {
    ESP_LOGE(TAG, "%s %s", s2, hex);
  } else {
    ESP_LOGD(TAG, "%s %s", s2, hex);
  }
}

}  // namespace esphome::alarm_panel
