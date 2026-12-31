// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

// Reads packets from VistaBus, decodes them and passes them to the managers.

#include "esphome/core/defines.h"
#include "packet_dispatcher.h"
#include "sensor_interfaces.h"
#include "panel_text.h"
#include "translation.h"
#include "ecp_bus/helper_funcs.h"
#include "ecp_bus/expander_map.h"
#include "cid_text.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <sys/time.h>

namespace esphome::alarm_panel {
static constexpr const char *TAG = "vista-pkt";

// Zone number from a display line: "FAULT 104 GARAGE" -> 104.  Expects letters, a space, then the number.  Returns -1
// if there is none.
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

// --- Construction ---

PacketDispatcher::PacketDispatcher(VistaBus &bus, const Config &cfg) : bus_(bus), cfg_(cfg) {}

// --- Dispatch ---
// One pass of the receive task: wait for a packet and route it.

void PacketDispatcher::dispatch_one() {
  char payload[sizeof(ReceivedPacket::payload)];  // read_packet() copies up to this much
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
    aui_log_.log(payload, size, type);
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
    } else if (src == 0xFA) {
      log_relay_command_(payload, size);
    } else if (src == 0xF8) {
      // Status table pushed to the device at address 25 (RIS).
      handle_f8_status_(payload, size);
    } else if (src == 0xF9) {
      // LRR (Long-Range Radio) / Contact-ID event.
      handle_lrr_packet_(payload, size);
    } else if (src == static_cast<int>(PacketType::KEYPAD_ECHO)) {
      // The panel echoed our keypad's sequence, so move on to the next.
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
    if (src == 0xFA && size == K_FA_EXT_ZONE_MESSAGE_LENGTH &&
        expander_first_zone(static_cast<uint8_t>(payload[0])) != 0) {
      // Zone report from an expander.  A status reply (F0 or F4) is the same length and is not decoded, nor is the
      // report of a relay module.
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

// Decode a relay command from the panel.  The address is 0 if the frame is anything else.
//   20P: see expander_map.h
//   SE:  FA 04 <seq> <type> <data> <checksum>, always for the module at address 1.  "FA 04 30 00 81 51" switches
//        output 1 on and "FA 04 30 00 01 D1" switches it off.
static FaPoll decode_relay_command(const char *payload, int size) {
  constexpr FaPoll k_none{0, 0, false, 0};
  constexpr uint8_t k_se_second_byte = 0x04;  // 01 on a 20P
  if (size < K_FA_LEGACY_MESSAGE_LENGTH || static_cast<uint8_t>(payload[0]) != 0xFA)
    return k_none;
  FaPoll poll = k_none;
  if (static_cast<uint8_t>(payload[1]) == k_se_second_byte) {
    if (size == K_FA_LEGACY_MESSAGE_LENGTH + 1 && (static_cast<uint8_t>(payload[2]) & K_FA_SEQ_HAS_DATA) != 0)
      poll = {K_SE_EXPANDER_ADDRESS, static_cast<uint8_t>(payload[3]), true, static_cast<uint8_t>(payload[4])};
  } else if (size >= K_FA_MESSAGE_LENGTH && size == K_FA_MESSAGE_LENGTH + fa_extra_bytes(payload)) {
    poll = decode_fa_poll(payload);
  }
  return poll.has_data && is_relay_command(poll.type) ? poll : k_none;
}

// Log what a relay command does.  Other FA polls are ignored.
void PacketDispatcher::log_relay_command_(const char *payload, int size) {
  const FaPoll poll = decode_relay_command(payload, size);
  if (poll.address == 0)
    return;
  const char *action = (poll.data & 0x80) == 0 ? "off" : poll.type == K_RELAY_PULSE ? "pulsing" : "on";
  for (int output = 1; output <= 4; output++) {
    if (((poll.data >> (output - 1)) & 0x01) != 0)
      ESP_LOGI(TAG, "Relay command to module %d: output %d %s", poll.address, output, action);
  }
}

// Count a checksum failure, or only log it soon after boot; see K_CHKSUM_SETTLE_US.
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

// --- Keypad status frame (F7, or assembled from SE packets) ---
//   [1..4]   addressed keypads, one bit each
//   [5]      zone number (BCD); during the exit delay, the seconds left
//   [6]      beep count (low 3 bits), night (bit 4)
//   [7]      fire, system_flag, ready, armed_stay, low_battery, check, fire_zone
//   [8]      in_alarm, ac_power, chime, bypass, program_mode, instant, armed_away, zone_alarm
//   [10]     cursor position
//   [12..27] display line 1
//   [28..43] display line 2

StatusFlags PacketDispatcher::decode_status_flags_(const char *cbuf, int size) {
  StatusFlags flags;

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

  // Zones of 100 and up do not fit in BCD, so above 90 take the number from the text.  No number there means no zone:
  // "Alarm Canceled" comes with CA.
  if (zone_byte > 0x90) {
    const int z = zone_from_prompt(flags.prompt1);
    flags.zone = z > 0 ? z : 0;
  }

  return flags;
}

// Convert a 16-byte display line to UTF-8.  Characters above 7F expand to two bytes.
void PacketDispatcher::translate_prompt(const char *src, char first_byte, char *out) {
  char in[17] = {};
  memcpy(in, src, 16);
  in[0] = first_byte;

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

// --- SE status assembly ---
// An SE panel sends the equivalent of one F7 frame in pieces:
//   first packet: 5 bytes, not starting FE or FF
//   FE: index 1
//   FF: index 2 to 7
//   F8: 33 bytes, index 8, which completes the frame
// Returns true when legacy_cmd_buffer_ holds a whole frame.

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

// --- LRR packet (F9), Contact ID ---
//   [2]  not zero
//   [3]  message type; 58 = Contact ID
//   [8]  high nibble: qualifier (1 = event, 3 = restore); low nibble and [9]: event code
//   [10] partition
//   [11] zone or user, high digits
//   [12] zone or user, low digits

// --- Status table (F8) ---
// Sent to address 25 (RIS), one record per frame, when something changes.  Two are used:
//   F8 <addr> 10 5A 00 03 0A 0A <b0> .. <b9> <chk>  zone fault map: byte n, bit b is zone 8n + b + 1
//   F8 <addr> 12|1C 5A 03 <partition groups> ...    partition status, see below
// The top two bits of <addr> are a sequence.  Not used: record 08, whose byte 11 tracks AC power (01 = lost).

void PacketDispatcher::handle_f8_status_(const char *payload, int size) {
  // Partition status: F8 <addr> <len> 5A 03, then 4 bytes per partition.  Length 12 holds just the three groups, 1C
  // adds a sub-record.  As far as testing shows:
  //   byte 0: 80 armed stay; 01 fire sounding, 20 fire in memory
  //   byte 1: 04 armed away; 01 alarm sounding, 02 in memory
  // Only the alarm state is used: a report of none ends the alarm hold.  Arming bits are masked off, and unknown bits
  // count as an alarm, so the hold then ends another way.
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

// On SE a device asks to be polled by sending a byte with only its own address bit clear: FD is address 1, the
// expander.  Keys are 1F or lower.  Returns the address, or -1.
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

// --- Packet logging ---
// Without debug_logging only the first 8 bytes are shown.

void PacketDispatcher::print_packet_(const char *cbuf, int type, int src, int len) {
  PacketType source = static_cast<PacketType>(src);

  // Skip the formatting if the line would be compiled out anyway; this runs for every packet.
#if ESPHOME_LOG_LEVEL < ESPHOME_LOG_LEVEL_DEBUG
  if (source != PacketType::CHKSUM_FAIL && source != PacketType::UNRECOGNIZED)
    return;
#endif

  // Don't test esp_log_level_get() here: ESPHome uses its own logger, and the IDF level would hide every line.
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
      // A 4229 is both, so a relay command is told apart by its type, not by the module's address.
      snprintf(device, sizeof(device), type == 0 && decode_relay_command(cbuf, len).address != 0 ? "RLY" : "EXP");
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
  char hex[3 * sizeof(ReceivedPacket::payload) + 4];
  size_t pos = 0;
  if (len < 0)
    len = 0;
  // Hide user codes.  A touchscreen command has the code after 88 EC (arm, disarm, bypass) or 80 EC (code check);
  // everything from there on prints as **, checksum included, since it gives away the digits' sum.  Keys from an AUI
  // address are hidden when four digits come in a row.
  const bool from_aui = source == PacketType::AUI && type != 0;
  const bool key_code = from_aui && aui_keys_hold_code(cbuf, len);
  // Keys from a physical keypad.  A code can arrive split over several messages,
  // so every key is masked, and the checksum with them; debug_logging shows them.
#ifndef DEBUG_LOG
  const bool se_keys = type == 1 && source == PacketType::LEGACY_PROTOCOL && request_address < 0;
  const bool ecp_keys = type == 1 && source == PacketType::KEYPAD_ACK;
#else
  const bool se_keys = false;
  const bool ecp_keys = false;
#endif
  bool masking = se_keys;
  for (int c = 0; c < len && pos + 4 < sizeof(hex); c++) {
    const auto b = static_cast<uint8_t>(cbuf[c]);
    if (masking) {
      pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "** "));
      continue;
    }
    pos += static_cast<size_t>(snprintf(hex + pos, sizeof(hex) - pos, "%02X ", b));
    const auto prev = c > 0 ? static_cast<uint8_t>(cbuf[c - 1]) : 0;
    masking = (from_aui && b == 0xEC && (prev == 0x80 || prev == 0x88)) || ((key_code || ecp_keys) && c == 1);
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

}  // namespace esphome::alarm_panel
