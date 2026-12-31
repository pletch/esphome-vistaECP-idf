// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include "esphome/core/defines.h"
#include <atomic>

#include "ecp_bus/vista_bus.h"
#include "zone_manager.h"
#include "partition_manager.h"
#include "aui_manager.h"
#include "aui_traffic_log.h"
#include "command_writer.h"
#include "app_structs.h"
#include "ecp_bus/helper_enums.h"
#include "app_constants.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include <cstdint>

namespace esphome::alarm_panel {
class VistaEcpTextSensor;

// Takes packets from VistaBus one at a time, decodes them and passes them to the managers and sensors named in
// Config.  Owns the decoding of keypad status (F7 and SE), LRR reports (F9) and the status table (F8).
class PacketDispatcher {
 public:
  struct Config {
    ZoneManager *zones{nullptr};
    PartitionManager *partitions{nullptr};
    AUIManager *aui{nullptr};
    CommandWriter *cmd{nullptr};
    VistaEcpTextSensor *lrr_sensor{nullptr};
    VistaEcpTextSensor *rf_sensor{nullptr};
    time::RealTimeClock *rtc{nullptr};
    int64_t ttl{0};
  };

  PacketDispatcher(VistaBus &bus, const Config &cfg);

  // Wait for one packet and handle it.
  void dispatch_one();

  // Any task: checksum failures counted so far.
  uint32_t chksum_failures() const { return chksum_failures_.load(); }

  // Any task: runs of unrecognized panel bytes counted so far.
  uint32_t unrecognized_messages() const { return unrecognized_messages_.load(); }

 private:
  // Decode a keypad status frame.  The partition is found by matching the frame's keypad address bits.
  StatusFlags decode_status_flags_(const char *cbuf, int size);

  // Longest text translate_prompt() writes, without the terminator; the prompts are char[32].
  static constexpr size_t K_PROMPT_OUT_CHARS = 31;

  // Convert a 16-byte display line to UTF-8.  'first_byte' replaces src[0], to strip the backlight bit.  'out' needs
  // K_PROMPT_OUT_CHARS + 1 bytes.
  static void translate_prompt(const char *src, char first_byte, char *out);

  // Collect the pieces of an SE status frame.  Returns true once legacy_cmd_buffer_ holds a whole one.
  bool assemble_legacy_se_(const char *payload, int size);

  // Publish a Contact ID report to the LRR sensor.
  void handle_lrr_packet_(const char *payload, int size);

  // F8 status table handler: decodes record 03 (zone fault map) and hands
  // it to AUIManager::on_zone_status_push().  See the definition.
  void handle_f8_status_(const char *payload, int size);

  // Log the raw bytes of a packet, with user codes hidden.
  void print_packet_(const char *cbuf, int type, int src, int len);

#ifdef DEBUG_LOG
  AuiTrafficLog aui_log_;
#endif

  // --- Members ---

  VistaBus &bus_;
  Config cfg_;

  // Log a relay module command; other FA polls are ignored.
  void log_relay_command_(const char *payload, int size);

  // Count a checksum failure, unless it is too soon after boot (K_CHKSUM_SETTLE_US).  'what' names the source in the
  // log.
  void note_chksum_failure_(const char *what);

  // Count a run of panel bytes that matched no frame type, with the same
  // settle window as checksum failures.
  void note_unrecognized_(const char *payload, int size);

  // Written by pRQtask, read by the main loop, which publishes them.
  std::atomic<uint32_t> chksum_failures_{0};
  std::atomic<uint32_t> unrecognized_messages_{0};

  // Legacy SE multi-packet assembly state.
  uint8_t legacy_packet_index_{0};
  char legacy_cmd_buffer_[48]{};
};

}  // namespace esphome::alarm_panel
