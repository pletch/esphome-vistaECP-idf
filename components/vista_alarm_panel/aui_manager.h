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
#include "ecp_bus/vista_bus.h"  // VistaBus
#include "zone_manager.h"       // ZoneManager
#include "app_structs.h"        // AUIDevice, AUIRequest, PanelClock
#include "esp_timer.h"
#include "esphome/components/time/real_time_clock.h"  // time::RealTimeClock, ESPTime
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <atomic>
#include <cstdint>

namespace esphome::alarm_panel {
// Talks to the panel as a touchscreen (AUI) does: signs on, keeps the clock set, asks for zone faults and, with
// keys_from_aui, sends the partition's keys.
//
// AUI messages have their own address and sequence counters and go out through VistaBus::writedirect().  Those
// counters are used only on the receive task, so every method runs there except request_time_sync() and queue_keys(),
// which only leave work for the next tick(), and the setters used during setup.
class AUIManager {
 public:
  // --- Configuration — call during VistaESPHome::setup() ---

  // Set our AUI address.  0 turns off everything that needs one.
  void set_device_address(uint8_t addr);

  // With auto sync on, ask for the panel time every 6 hours and correct a drift above 60 s.
  void set_auto_sync(bool enabled);

  // Send this partition's keys from the AUI address.  The sign-on must give the same partition, and is repeated until
  // the panel addresses its keypad frames to us.
  void enable_keys(uint8_t partition);

  // --- Main loop — call each iteration of the receive task ---

  // Call on every loop of the receive task.  'rtc' may be nullptr if no time is configured.
  void tick(VistaBus &bus, bool in_program_mode, time::RealTimeClock *rtc);

  // --- Packet handling — called by PacketDispatcher ---

  // Handle an F2 packet.  'rtc' may be nullptr; 'bus' is for writes made in answer.
  void on_f2_packet_with_bus(const char *payload, int size, ZoneManager &zones, time::RealTimeClock *rtc,
                             VistaBus &bus);

  // --- Manual triggers — expose as ESPHome services via VistaESPHome ---

  // Ask for a clock correction at the next tick().  Callable from any task.
  void request_time_sync() { time_sync_requested_.store(true); }

  // Queue ASCII keys for the next tick().  Callable from any task.  Returns false if they don't fit.  They are
  // dropped if no sign-on succeeds in time.
  bool queue_keys(const char *keys, int size, VistaBus &bus);

  // A keypad (F7) frame was addressed to us, so the panel has us signed on.
  void on_keypad_frame_listed() { sign_on_.listed = esp_timer_get_time(); }

  // Apply the zone fault map the panel pushed (F8 record 03): byte n, bit b is zone 8n + b + 1.  Works without an AUI
  // address.  From the first one on, AUI fault queries stop.
  void on_zone_status_push(const uint8_t *bitmap, int nbytes, ZoneManager &zones);

  // --- Accessors ---

  // True while a zone-fault query has been issued and no response has
  // arrived yet.  Checked by tick() for timeout handling.
  bool request_pending() const { return request_.pending; }

  // Read back configuration for dump_config().
  uint8_t device_address() const { return device_.address; }
  bool auto_sync() const { return clock_.auto_sync; }
  bool keys_enabled() const { return keys_partition_ != 0; }

 private:
  // --- Sign-on ---

  // Start, retry or give up on the sign-on, as due.
  void tick_sign_on_(VistaBus &bus, bool in_program_mode, int64_t now);

  // Queue the query for the current step.
  void send_sign_on_(VistaBus &bus);

  // An 0x5x reply addressed to us while a sign-on query is in flight.
  // reply_seq is payload[7]; sum and data are as decoded by on_f2_packet_().
  void on_sign_on_reply_(uint8_t reply_seq, uint8_t sum, const char *f2data, uint8_t data_len, VistaBus &bus);

  // End an attempt that did not work.
  void fail_sign_on_();

  // Send the keys that are waiting, once signed on; drop any too old.
  void send_queued_keys_(VistaBus &bus, int64_t now);

  // True from when a sign-on is wanted until it succeeds or is given up.
  // All other AUI writes hold off meanwhile.
  bool signing_on_() const { return sign_on_.due || sign_on_.step != AUISignOn::Step::IDLE; }

  // --- AUI bus writes ---

  // Request the current panel time (send query; response arrives as F2).
  void request_panel_time_(VistaBus &bus, bool in_program_mode);

  // Push the current RTC time to the panel.
  void set_panel_time_(VistaBus &bus, bool in_program_mode, time::RealTimeClock *rtc);

  // Issue a zone-fault list query to the panel.
  void get_zone_faults_(VistaBus &bus);

  // --- Packet sub-handlers ---

  void on_f2_packet_(const char *payload, int size, ZoneManager &zones, time::RealTimeClock *rtc, VistaBus &bus);

  // Compare the panel time with the RTC and correct it if needed.
  void handle_panel_time_response_(const char *f2data, uint8_t data_len, time::RealTimeClock *rtc, VistaBus &bus);

  // Parse a space-separated zone-number / range string into bitmasks
  // and update ZoneManager accordingly.
  void process_zone_faults_(const char *list, ZoneManager &zones);

  // Apply four 32-bit zone bitmasks (zones 1-32, 33-64, 65-96, 97-128)
  // to ZoneManager through apply_fault_mask().
  void apply_zone_fault_masks_(const uint32_t mask[4], ZoneManager &zones);

  // Advance the AUI sequence2 counter through its 0x68–0x6F cycle.
  // Called before every bus write to maintain correct packet sequencing.
  void advance_sequence2_();

  // --- Debug logging (compiled out unless DEBUG_LOG is defined) ---

#ifdef DEBUG_LOG
  void log_f2_type(uint8_t sum, uint8_t target, const char *f2data, uint8_t data_len) const;
#endif

  // --- Member data ---

  AUIDevice device_;    // address, sequence1, sequence2
  PanelClock clock_;    // next_sync timestamp, auto_sync flag
  AUIRequest request_;  // pending flag, issue timestamp
  AUISignOn sign_on_;   // sign-on progress

  uint8_t keys_partition_{0};          // partition whose keys we send; 0 = none
  QueueHandle_t keys_queue_{nullptr};  // AUIKeys, from any task to tick()

  // When a clock or zone-fault write was last queued.
  int64_t last_write_{0};

  // Set by the first on_zone_status_push(); from then on the pushed
  // bitmap is the only zone-fault source and get_zone_faults_() is a no-op.
  bool status_push_seen_{false};

  // The last pushed fault map, zones 1-32 .. 97-128.  Re-touched on each
  // fault broadcast so those zones do not hit the TTL between pushes.
  uint32_t push_mask_[4]{0, 0, 0, 0};

  // Set by request_time_sync(); consumed by tick().
  std::atomic<bool> time_sync_requested_{false};
};

}  // namespace esphome::alarm_panel
