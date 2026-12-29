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
// -----------------------------------------------------------------------
// AUIManager
//
// Owns all AUI (Advanced User Interface) protocol interactions with the
// Honeywell Vista panel: sign-on, panel clock synchronization and
// zone-fault queries via the F2 packet sub-protocol.
//
// The AUI bus uses a separate addressing and sequencing scheme from the
// standard ECP keypad protocol.  All writes go through VistaBus::writedirect
// (raw hex, no key translation) rather than VistaBus::write.
//
// Responsibilities:
//   - Sign-on, as a 6270 touchscreen does it: ask for this address's home
//     partition, then select it.  The panel then counts the address among
//     the partition's keypads.  Other AUI writes wait until it is over.
//   - With keys_from_aui, send the partition's keys from this address, so it
//     needs no virtual keypad.  Keys and queries share one sequence counter,
//     which only this class advances.
//   - Periodic panel clock request (every 6 hours when auto_sync is on).
//   - Panel time response decode: compare with RTC; push correction if
//     drift exceeds 60 seconds.
//   - Zone-fault query on broadcast notification or on request.
//   - Zone-fault response parse: update ZoneManager with open/clear state
//     for up to 128 zones.
//   - Request timeout: auto-clear pending flag after 6 seconds.
//
// Does NOT own:
//   - VistaBus (received by reference per call).
//   - ZoneManager (received by reference per call).
//   - RealTimeClock (received by pointer per call; may be nullptr).
//
// Lifecycle:
//   1. Call set_device_address() and set_auto_sync() during setup.
//   2. Call tick() each iteration of the receive task loop.
//   3. Call on_f2_packet_with_bus() from PacketDispatcher when an F2
//      packet arrives.  Zone-fault broadcasts (F2 sub-type 0x6x) are
//      recognized and answered from inside that call.
//   4. Optionally call request_time_sync() as an ESPHome service.
//
// Thread safety:
//   All methods must be called from the processReceiveQueue FreeRTOS task,
//   except request_time_sync() and queue_keys(), which any task may call, and
//   the configuration methods, which run before that task exists.
// -----------------------------------------------------------------------
class AUIManager {
 public:
  // -------------------------------------------------------------------
  // Configuration — call during VistaESPHome::setup()
  // -------------------------------------------------------------------

  // Set the AUI device address and initialize sequence1 to
  // (0x20 | addr). Call before any other method.  A zero address
  // disables all AUIoperations (every method guards on device_.address != 0).
  // A nonzero one is signed on once the panel is heard.
  void set_device_address(uint8_t addr);

  // Enable or disable automatic panel clock synchronization.
  // When true, the panel time is requested every 6 hours and
  // corrected if the drift exceeds 60 seconds.
  void set_auto_sync(bool enabled);

  // Send the keys of this partition from the AUI address.  The sign-on must
  // then give the same partition, and is repeated until the panel addresses
  // its keypad frames to us.
  void enable_keys(uint8_t partition);

  // -------------------------------------------------------------------
  // Main loop — call each iteration of the receive task
  // -------------------------------------------------------------------

  // Drive the sign-on, expire timed-out zone-fault requests and trigger
  // periodic clock synchronization when due.
  //
  // in_program_mode — suppresses AUI writes while the panel is in
  //                   programming mode.
  // rtc             — used to validate the RTC before requesting a
  //                   clock sync; pass nullptr if time is not configured.
  void tick(VistaBus &bus, bool in_program_mode, time::RealTimeClock *rtc);

  // -------------------------------------------------------------------
  // Packet handling — called by PacketDispatcher
  // -------------------------------------------------------------------

  // Primary F2 packet handler.  Carries the bus reference so that a
  // panel-time response can trigger set_panel_time() if needed.
  //
  // payload — full raw F2 payload from VistaBus::read_packet()
  // size    — number of valid bytes in payload
  // zones   — ZoneManager to update when a zone-fault list is decoded
  // rtc     — RealTimeClock for panel-time comparison; may be nullptr
  // bus     — used if set_panel_time() must be called in response
  void on_f2_packet_with_bus(const char *payload, int size, ZoneManager &zones, time::RealTimeClock *rtc,
                             VistaBus &bus);

  // -------------------------------------------------------------------
  // Manual triggers — expose as ESPHome services via VistaESPHome
  // -------------------------------------------------------------------

  // Request a panel clock correction.  Equivalent to the original
  // AUIset_panel_time() service.  Callable from any task: it only sets a
  // flag, and the next tick() on the receive task sends the write, so the
  // AUI sequence counters are only ever touched by that one task.
  void request_time_sync() { time_sync_requested_.store(true); }

  // Hand over ASCII keys, as for VistaBus::write(), to be sent by the next
  // tick().  Callable from any task.  False if they don't fit or too many
  // are waiting.  They are dropped if no sign-on succeeds in time.
  bool queue_keys(const char *keys, int size, VistaBus &bus);

  // A keypad (F7) frame was addressed to us, so the panel has us signed on.
  void on_keypad_frame_listed() { sign_on_.listed = esp_timer_get_time(); }

  // Apply a zone-fault bitmap the panel pushed unprompted -- record 03 of
  // its F8 status table (see PacketDispatcher::handle_f8_status_).  Byte n,
  // bit b is zone 8n + b + 1.  Works with or without an AUI address.
  //
  // The first one switches zone faults over to this source for good: AUI
  // fault queries stop.  See the definition for why the two must not mix.
  void on_zone_status_push(const uint8_t *bitmap, int nbytes, ZoneManager &zones);

  // -------------------------------------------------------------------
  // Accessors
  // -------------------------------------------------------------------

  // True while a zone-fault query has been issued and no response has
  // arrived yet.  Checked by tick() for timeout handling.
  bool request_pending() const { return request_.pending; }

  // Read back configuration for dump_config().
  uint8_t device_address() const { return device_.address; }
  bool auto_sync() const { return clock_.auto_sync; }
  bool keys_enabled() const { return keys_partition_ != 0; }

 private:
  // -------------------------------------------------------------------
  // Sign-on
  // -------------------------------------------------------------------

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

  // -------------------------------------------------------------------
  // AUI bus writes
  // -------------------------------------------------------------------

  // Request the current panel time (send query; response arrives as F2).
  void request_panel_time_(VistaBus &bus, bool in_program_mode);

  // Push the current RTC time to the panel.
  void set_panel_time_(VistaBus &bus, bool in_program_mode, time::RealTimeClock *rtc);

  // Issue a zone-fault list query to the panel.
  void get_zone_faults_(VistaBus &bus);

  // -------------------------------------------------------------------
  // Packet sub-handlers
  // -------------------------------------------------------------------

  // Body of the F2 handler.  The bus is threaded through explicitly
  // rather than stashed in a member: the sub-handlers below need it to
  // issue their follow-up writes, and a parameter keeps that dependency
  // visible in the signature.
  void on_f2_packet_(const char *payload, int size, ZoneManager &zones, time::RealTimeClock *rtc, VistaBus &bus);

  // Decode a panel-time response from an F2 data string and compare
  // with the RTC.  Calls set_panel_time() if drift > 60 s and
  // auto_sync is enabled.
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

  // -------------------------------------------------------------------
  // Debug logging (compiled out unless DEBUG_LOG is defined)
  // -------------------------------------------------------------------

#ifdef DEBUG_LOG
  void log_f2_type(uint8_t sum, uint8_t target, const char *f2data, uint8_t data_len) const;
#endif

  // -------------------------------------------------------------------
  // Member data
  // -------------------------------------------------------------------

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
