// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include "ecp_bus/vista_bus.h"
#include "partition_manager.h"
#include "aui_manager.h"
#include <string>
#include <cstdint>

namespace esphome::alarm_panel {
// Turns arm, disarm, bypass and key requests into key sequences for the panel.
//
// Called from the main loop (service calls) and from the receive task (the "hit *" acknowledgment).  It keeps no
// state between calls, and the queues it writes to are safe to use from both.
class CommandWriter {
 public:
  // --- Construction ---

  // Both must outlive this object.
  CommandWriter(VistaBus &bus, const PartitionManager &partitions) : bus_(bus), partitions_(partitions) {}

  // Non-copyable, non-movable — holds references.
  CommandWriter(const CommandWriter &) = delete;
  CommandWriter &operator=(const CommandWriter &) = delete;

  // --- Configuration — call during setup before any command method ---

  // Code used when the caller gives none.  The string must outlive this object.
  void set_access_code(const char *code) { access_code_ = code; }

  // Arm with "#N" instead of a code.  Disarming always needs one.
  void set_quick_arm(bool enabled) { quick_arm_ = enabled; }

  // When true (the default), disarm() without a code is refused.  When
  // false, it uses the stored access code.
  void set_require_disarm_code(bool required) { require_disarm_code_ = required; }

  // Send keys through the AUI manager, from its address, instead of from a
  // virtual keypad (keys_from_aui).  aui must outlive this object.
  void set_aui_keys(AUIManager *aui) { aui_keys_ = aui; }

  // --- Arming ---
  // An empty code means the stored one; a malformed one is refused.  With quick arm none is needed.  Nothing is sent
  // if the partition is already armed.  These return true if the keys were queued.

  bool arm_away(int partition_id, const std::string &code = "");
  bool arm_stay(int partition_id, const std::string &code = "");
  bool arm_night(int partition_id, const std::string &code = "");
  bool arm_instant(int partition_id, const std::string &code = "");

  // An empty code is refused unless set_require_disarm_code(false).

  bool disarm(int partition_id, const std::string &code);

  // bypass_zone() sends code + "6#", to pick zones on the keypad; quick_bypass() sends code + "600", which bypasses
  // every open zone.

  bool bypass_zone(int partition_id, const std::string &code);
  bool quick_bypass(int partition_id, const std::string &code);

  // Emergency keys: "AF" for fire, "AM" for panic.  They need no code; the parameter is ignored.

  bool trigger_fire(int partition_id, const std::string &code = "");
  bool trigger_panic(int partition_id, const std::string &code = "");

  // Send keys (up to 24) as they are, except for these single letters:
  //   A arm_away, S arm_stay, N arm_night, I arm_instant, D disarm, B bypass_zone, Y quick_bypass
  //
  // F (fire) and P (panic) are disabled in the source, because they call the emergency services at once.

  bool keypress(const std::string &keys, int partition_id, const std::string &code = "");

 private:
  // --- Internal helpers ---

  // Pick the code to use; see the .cpp.
  bool resolve_code_(const std::string &supplied, char resolved_out[4]) const;

  // Keypad address and sequence of a partition.  False if it is unknown or its address is not 1-23 or 31.
  bool resolve_partition_(int partition_id, uint8_t &addr_out, uint8_t &seq_out) const;

  // Write raw bytes to the bus and log the outcome.
  // data is not null-terminated; size is the exact byte count.
  bool send_keys_(const char *data, int size, int partition_id, uint8_t addr, uint8_t seq) const;

  // Send a code followed by 'suffix'.  code[4] has no terminator.
  bool send_code_plus_keys_(const char code[4], const char *suffix, int suffix_len, int partition_id, uint8_t addr,
                            uint8_t seq) const;

  // --- Member data ---

  VistaBus &bus_;                       // sole writer to the panel bus
  const PartitionManager &partitions_;  // read-only: address, sequence, armed state

  AUIManager *aui_keys_{nullptr};  // sends the keys if set; not owned

  const char *access_code_{nullptr};  // fallback code; not owned
  bool quick_arm_{false};
  bool require_disarm_code_{true};
};

}  // namespace esphome::alarm_panel
