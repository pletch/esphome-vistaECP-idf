// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "command_writer.h"
#include "ecp_bus/helper_funcs.h"
#include "esp_log.h"
#include <cstring>
#include <cstdio>

namespace esphome::alarm_panel {
static constexpr const char *TAG = "vista-cmd";

// --- Internal helpers ---

// Pick the access code: the supplied one, or access_code_ if none was given.  A malformed code is refused rather than
// replaced, or a mistyped code could disarm the panel.  resolved_out gets 4 characters and no terminator.

// Returns true if the first 4 characters of 'p' are all ASCII digits.
static bool is_four_digits(const char *p) {
  for (int i = 0; i < 4; i++) {
    if (p[i] < '0' || p[i] > '9')
      return false;
  }
  return true;
}

// True if data[i] is one of four or more digits in a row.
static bool in_digit_run(const char *data, int size, int i) {
  const auto digit = [&](int k) { return k >= 0 && k < size && data[k] >= '0' && data[k] <= '9'; };
  if (!digit(i))
    return false;
  int first = i, last = i;
  while (digit(first - 1))
    first--;
  while (digit(last + 1))
    last++;
  return last - first >= 3;
}

bool CommandWriter::resolve_code_(const std::string &supplied, char resolved_out[4]) const {
  // No shared buffer here: this runs on both the main loop and the receive task.
  if (!supplied.empty()) {
    if (supplied.length() != 4 || !is_four_digits(supplied.c_str())) {
      ESP_LOGW(TAG, "Command refused: the supplied code is not 4 digits.");
      return false;
    }
    memcpy(resolved_out, supplied.c_str(), 4);
    return true;
  }

  if (access_code_ != nullptr && strlen(access_code_) == 4 && is_four_digits(access_code_)) {
    memcpy(resolved_out, access_code_, 4);
    return true;
  }

  ESP_LOGE(TAG, "No valid 4-digit numeric access code available.");
  return false;
}

bool CommandWriter::resolve_partition_(int partition_id, uint8_t &addr_out, uint8_t &seq_out) const {
  if (partition_id < 1 || partition_id > 8) {
    ESP_LOGE(TAG, "Partition %d is out of range (1–8).", partition_id);
    return false;
  }

  if (!partitions_.get_partition_info(partition_id, addr_out, seq_out)) {
    ESP_LOGE(TAG, "Partition %d is not configured.", partition_id);
    return false;
  }

  // Address 31 (0x1F) is the broadcast address used by some configurations.
  const bool valid_addr = (addr_out >= 1 && addr_out <= 23) || addr_out == 31;
  if (!valid_addr) {
    ESP_LOGE(TAG, "Partition %d has invalid keypad address %d.", partition_id, addr_out);
    return false;
  }

  return true;
}

// Write a key string to the bus and log the result.
// data must remain valid for the duration of this call (it is not modified).
bool CommandWriter::send_keys_(const char *data, int size, int partition_id, uint8_t addr, uint8_t seq) const {
  // Text of the keys for the log.  Four or more digits in a row may be a code and are hidden, because this line is
  // shown in Home Assistant and wherever logs go.

  char keylog[72];  // worst case: 24 bytes × 3 chars ("XX ") + null
  int pos = 0;
  for (int i = 0; i < size && pos < (int) sizeof(keylog) - 4; i++) {
    if (in_digit_run(data, size, i)) {
      pos += snprintf(keylog + pos, sizeof(keylog) - pos, "* ");
      continue;
    }
    unsigned char c = static_cast<unsigned char>(data[i]);
    if (c >= 0x20 && c < 0x7F) {
      pos += snprintf(keylog + pos, sizeof(keylog) - pos, "%c ", c);
    } else {
      pos += snprintf(keylog + pos, sizeof(keylog) - pos, "0x%02X ", c);
    }
  }
  if (pos > 0) {
    keylog[pos - 1] = '\0';  // trim trailing space
  } else {
    keylog[0] = '\0';
  }

  // The AUI manager keeps its own sequence, shared with its queries.
  const bool ok = aui_keys_ != nullptr ? aui_keys_->queue_keys(data, size, bus_) : bus_.write(data, size, addr, seq);
  if (ok) {
    ESP_LOGI(TAG, "Bus write partition %d (addr 0x%02X): [%s] (%d byte(s))", partition_id, addr, keylog, size);
  } else {
    ESP_LOGE(TAG, "Bus write failed partition %d — send queue full. Keys: [%s]", partition_id, keylog);
  }
  return ok;
}

bool CommandWriter::send_code_plus_keys_(const char code[4], const char *suffix, int suffix_len, int partition_id,
                                         uint8_t addr, uint8_t seq) const {
  // Maximum payload the bus accepts is 24 bytes; a code+suffix is at most 7.
  char buf[24];
  if (suffix_len < 0 || 4 + suffix_len > static_cast<int>(sizeof(buf))) {
    ESP_LOGE(TAG, "send_code_plus_keys: suffix length %d does not fit.", suffix_len);
    return false;
  }
  memcpy(buf, code, 4);
  memcpy(buf + 4, suffix, suffix_len);
  return send_keys_(buf, 4 + suffix_len, partition_id, addr, seq);
}

// --- Public API — arm / disarm / keypress ---

bool CommandWriter::arm_away(int partition_id, const std::string &code) {
  if (partitions_.is_armed(partition_id)) {
    ESP_LOGW(TAG, "Partition %d is already armed; ignoring arm_away.", partition_id);
    return false;
  }

  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  if (quick_arm_)
    return send_keys_("#2", 2, partition_id, addr, seq);

  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  return send_code_plus_keys_(resolved, "2", 1, partition_id, addr, seq);
}

bool CommandWriter::arm_stay(int partition_id, const std::string &code) {
  if (partitions_.is_armed(partition_id)) {
    ESP_LOGW(TAG, "Partition %d is already armed; ignoring arm_stay.", partition_id);
    return false;
  }

  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  if (quick_arm_)
    return send_keys_("#3", 2, partition_id, addr, seq);

  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  return send_code_plus_keys_(resolved, "3", 1, partition_id, addr, seq);
}

bool CommandWriter::arm_night(int partition_id, const std::string &code) {
  if (partitions_.is_armed(partition_id)) {
    ESP_LOGW(TAG, "Partition %d is already armed; ignoring arm_night.", partition_id);
    return false;
  }

  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  if (quick_arm_)
    return send_keys_("#33", 3, partition_id, addr, seq);

  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  return send_code_plus_keys_(resolved, "33", 2, partition_id, addr, seq);
}

bool CommandWriter::arm_instant(int partition_id, const std::string &code) {
  if (partitions_.is_armed(partition_id)) {
    ESP_LOGW(TAG, "Partition %d is already armed; ignoring arm_instant.", partition_id);
    return false;
  }

  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  if (quick_arm_)
    return send_keys_("#7", 2, partition_id, addr, seq);

  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  return send_code_plus_keys_(resolved, "7", 1, partition_id, addr, seq);
}

bool CommandWriter::disarm(int partition_id, const std::string &code) {
  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  if (require_disarm_code_ && code.empty()) {
    ESP_LOGW(TAG, "Disarm refused: no code was supplied and require_disarm_code is on.");
    return false;
  }

  // Disarm always requires a real code — quick arm is not applicable.
  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  // Panel command: code + "1"
  return send_code_plus_keys_(resolved, "1", 1, partition_id, addr, seq);
}

bool CommandWriter::bypass_zone(int partition_id, const std::string &code) {
  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  // Panel command: code + "6#"
  return send_code_plus_keys_(resolved, "6#", 2, partition_id, addr, seq);
}

bool CommandWriter::quick_bypass(int partition_id, const std::string &code) {
  // Panel command: code + "600" — bypasses all open zones at once.
  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  char resolved[4];
  if (!resolve_code_(code, resolved))
    return false;

  return send_code_plus_keys_(resolved, "600", 3, partition_id, addr, seq);
}

bool CommandWriter::trigger_fire(int partition_id, const std::string &code) {
  // Fire is A and # held together on a keypad, sent as "AF".
  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  (void) code;  // Fire does not require a code on Vista panels
  return send_keys_("AF", 2, partition_id, addr, seq);
}

bool CommandWriter::trigger_panic(int partition_id, const std::string &code) {
  // Honeywell Vista panic: hold * and # simultaneously → "AM" on the bus.
  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  (void) code;  // Panic does not require a code on Vista panels
  return send_keys_("AM", 2, partition_id, addr, seq);
}

// --- Keypress ---
// Single letters are shortcuts for the methods below, so that their checks apply; see the header.

bool CommandWriter::keypress(const std::string &keys, int partition_id, const std::string &code) {
  // Never log the keys here: they can hold the access code.  send_keys_() logs them with the code hidden.
  ESP_LOGI(TAG, "keypress: %d key(s) for partition %d", static_cast<int>(keys.length()), partition_id);

  // Intercept single-character command strings that map to named operations.
  if (keys == "A")
    return arm_away(partition_id, code);
  if (keys == "S")
    return arm_stay(partition_id, code);
  if (keys == "N")
    return arm_night(partition_id, code);
  if (keys == "I")
    return arm_instant(partition_id, code);
  if (keys == "D")
    return disarm(partition_id, code);
  if (keys == "B")
    return bypass_zone(partition_id, code);
  if (keys == "Y")
    return quick_bypass(partition_id, code);
  // "F" and "P" are off on purpose: they call the emergency services at once.  Uncomment to enable:
  // if (keys == "F") return trigger_fire (partition_id, code);
  // if (keys == "P") return trigger_panic(partition_id, code);

  // Arbitrary key sequence — send verbatim.
  uint8_t addr, seq;
  if (!resolve_partition_(partition_id, addr, seq))
    return false;

  // Clamp to the maximum payload VistaBus::write accepts.
  const int len = static_cast<int>(keys.length());
  if (len == 0 || len > 24) {
    ESP_LOGE(TAG, "keypress: string length %d is invalid (must be 1–24).", len);
    return false;
  }

  return send_keys_(keys.c_str(), len, partition_id, addr, seq);
}

}  // namespace esphome::alarm_panel
