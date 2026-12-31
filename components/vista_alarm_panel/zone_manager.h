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
#include "ecp_bus/vista_bus.h"  // VistaBus (needed for send_emulated_fault,
                                //           handle_rf_heartbeats)
#include "app_structs.h"        // LightStates (needed by refresh())
#include "app_constants.h"      // K_RF_ZONE_MESSAGE_LENGTH
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <vector>
#include <string>
#include <cstdint>

// Forward-declare sensor interfaces to avoid pulling in the full ESPHome
// component tree into every translation unit that includes this header.

namespace esphome::alarm_panel {
class VistaEcpBinarySensor;
class VistaEcpTextSensor;

// -----------------------------------------------------------------------
// ZoneManager
//
// Owns the registration, state, and sensor publishing for all alarm zones
// (hardwired, wireless RF, and emulated).  It is the single source of
// truth for zone open/bypass/alarm/check/lowbat state.
//
// Responsibilities:
//   - Zone registration (binary sensor, text sensor, RF serial/loop).
//   - Per-zone state transitions: set_zone_*() methods called by
//     PartitionManager when it decodes F7 status flags.
//   - FA expander packet decode: on_expander_zone_packet().
//   - FB RF receiver packet decode: on_rf_zone_packet().
//   - Periodic state reconciliation against partition light flags: refresh().
//   - RF supervision heartbeat emission: handle_rf_heartbeats().
//   - Emulated zone fault forwarding to VistaBus.
//
// Does NOT own:
//   - The rf_messages text sensor (held by PacketDispatcher::Config and
//     passed the return value of on_rf_zone_packet()).
//   - Battery decay (belongs to PartitionManager — not zone-specific).
//   - The VistaBus instance (received by reference only where needed).
//
// Lifecycle:
//   1. Call register_zone() and/or register_zone_text() during setup for
//      every configured zone.
//   2. Optionally call register_zone_status_sensor() to publish the
//      combined zone-status string.
//   3. Call init_rf_heartbeat_timers() once at the start of the receive
//      task (after all zones are registered) to stagger initial heartbeats.
//   4. Call handle_rf_heartbeats() each iteration of the receive task loop.
//   5. Call refresh() from PartitionManager::process_status_flags() once
//      per F7 cycle, after individual set_zone_*() calls have been made.
//
// Thread safety:
//   on_rf_direct() is called from VistaESPHome::rf_direct_task().
//   All other methods are called from the processReceiveQueue task.
//   zone_mutex_ serializes access between the two tasks.
// -----------------------------------------------------------------------
class ZoneManager {
 public:
  ZoneManager();
  ~ZoneManager();

  // -------------------------------------------------------------------
  // Zone data
  //
  // Exposed publicly so that PartitionManager can update zone.partition
  // and zone.time directly after calling set_zone_check() and
  // report_display_fault() — matching the pattern in the original code where
  // the zone struct was accessed inline within processStatus().
  // All other mutations must go through the set_zone_*() methods to
  // ensure sensors are published on every state change.
  // -------------------------------------------------------------------
  // -------------------------------------------------------------------
  // Which source may change a zone's open state
  //
  // Every report of a zone's open state comes from one of these:
  //
  //   DIRECT      the CC1101 receiver decoding the sensor itself
  //               (on_rf_direct()), or Home Assistant setting an emulated
  //               zone (on_zone_direct()).  First and freshest.
  //   ECHO        the module's report to the panel, heard on the green wire
  //               by the monitor: FA expander or FB RF receiver packets.
  //   FAULT_LIST  a complete fault map from the panel: an AUI fault list or
  //               the pushed F8 record 03.  Some 2.7 s stale when it lands.
  //   DISPLAY     the keypad display naming the zone ("FAULT nn", F7).
  //
  // A zone's owner is the source that decides when it closes:
  //
  //   DIRECT   once any direct report has arrived for it;
  //   PUSH     otherwise, once the panel is seen pushing fault maps;
  //   DISPLAY  otherwise.  Nothing reports the close, so the Ready light
  //            and the TTL clear it.
  //
  // Which reports a zone accepts -- accepts_() is the one place this is
  // decided:
  //
  //   DIRECT      always.
  //   ECHO        except within K_DIRECT_SUPPRESS_US of a direct report:
  //               the echo of the same event, or stale state just before it.
  //   FAULT_LIST  unless the owner is DIRECT.  A fault list is staler than
  //               the direct window is long; see
  //               AUIManager::apply_zone_fault_masks_().
  //   DISPLAY     unless the panel pushes fault maps, and except within the
  //               direct window.  The display can name a zone for a
  //               rotation after the push has closed it, and pushed zones
  //               have no TTL to clear it again.
  //
  // refresh() follows the owner: Ready clears an open zone only when the
  // owner is DISPLAY, the TTL closes one unless the owner is PUSH, and a
  // zone within the direct window is left alone entirely.
  // -------------------------------------------------------------------
  enum class ZoneSource : uint8_t { DIRECT, ECHO, FAULT_LIST, DISPLAY };
  enum class ZoneOwner : uint8_t { DIRECT, PUSH, DISPLAY };

  struct Zone {
    VistaEcpBinarySensor *binary_sensor{nullptr};
    VistaEcpTextSensor *text_sensor{nullptr};

    uint8_t zone{0};              // logical zone number (1-based)
    uint8_t partition{0};         // owning partition id
    uint32_t rfserial{0};         // RF device serial; 0 = hardwired
    uint8_t rfloop{0};            // RF loop number (1–4)
    int64_t rfnext_hb{0};         // next heartbeat time (µs); 0 = RF disabled;
                                  // non-zero sentinel on new registration
    int64_t time{0};              // timestamp of last state change (µs)
    int64_t last_direct_time{0};  // µs timestamp of last on_rf_direct() update;
                                  // used by on_rf_zone_packet() to suppress
                                  // redundant ECP-path publishes

    bool active{false};    // zone is registered and participating
    bool open{false};      // zone is faulted / open
    bool bypass{false};    // zone is bypassed
    bool alarm{false};     // zone is in alarm
    bool check{false};     // zone has a trouble/check condition
    bool rflowbat{false};  // RF sensor is reporting low battery
    // Panel is showing "LOBAT nn" for this zone, and when it last did;
    // refresh() drops it once the display has stopped naming the zone.
    bool panel_lowbat{false};
    int64_t panel_lowbat_time{0};
    // When the sensor's own radio message last reported a good battery.
    int64_t radio_goodbat_time{0};
    bool emulated{false};  // zone is software-emulated (no physical sensor)
  };

  // -------------------------------------------------------------------
  // Registration — call during VistaESPHome::setup()
  // -------------------------------------------------------------------

  // Register or update a zone's binary sensor and RF parameters.
  // If the zone already exists (e.g. previously registered by
  // register_zone_text()), the binary sensor and RF fields are updated
  // in place rather than creating a duplicate entry.
  void register_zone(VistaEcpBinarySensor *sensor, uint8_t partition, uint8_t zone_number, uint32_t rf_serial,
                     uint8_t rf_loop, bool emulated);

  // Register or update a zone's text sensor.
  // If the zone already exists, only the text sensor pointer is updated.
  void register_zone_text(VistaEcpTextSensor *sensor, uint8_t partition, uint8_t zone_number);

  // Register the combined zone-status text sensor that receives a
  // comma-separated summary string on every refresh() call.
  // Format: "OP:3,BY:7,CK:12" etc.  An empty string means all clear.
  void register_zone_status_sensor(VistaEcpTextSensor *sensor);

  // -------------------------------------------------------------------
  // Lookup — non-const because callers may update fields via the pointer
  // -------------------------------------------------------------------

  // Returns a pointer into the internal zone list, or nullptr if not found.
  Zone *get_zone(uint16_t zone_number);

  // Returns the first zone whose rfserial matches, or nullptr.  One transmitter
  // can have several zones, each on its own loop: use is_rf_zone_of_() over all
  // zones to apply a message.
  Zone *get_zone_by_rf_serial(uint32_t serial);

  // -------------------------------------------------------------------
  // Individual state setters
  //
  // Called by PartitionManager::process_status_flags() when F7 status
  // bytes indicate a zone-level event.  Each setter is a no-op when the
  // zone is not registered, not active, or already in the requested
  // state.  Sensors are published immediately on any real transition.
  //
  // Mutual exclusions enforced:
  //   opening a zone (report_display_fault(), apply_fault_mask())
  //                        clears check and bypass.
  //   set_zone_check(true) clears alarm.
  // -------------------------------------------------------------------

  // Refresh a zone's last-activity timestamp (used to defer TTL expiry
  // while the panel is still reporting the zone).  Takes zone_mutex_ —
  // callers must not hold a raw Zone* across this call.
  void touch_zone_time(uint8_t zone_number);

  // Assign a zone's owning partition if it does not already have one.
  // No-op for unregistered, inactive, or already-assigned zones.
  void assign_partition(uint8_t zone_number, uint8_t partition);

  // The keypad display names the zone as faulted ("FAULT nn").  Opens it
  // and refreshes its time, if the display may drive it (see ZoneSource).
  void report_display_fault(uint8_t zone_number);

  // Drive every registered zone from a 128-zone fault mask (mask[0] bit 0 =
  // zone 1) under a single lock: faulted zones are opened and have their
  // time refreshed, the rest are closed.  Zones that do not take fault
  // lists (see ZoneSource) are skipped.
  void apply_fault_mask(const uint32_t mask[4]);

  // Refresh the time of every registered zone set in the mask, deferring
  // its TTL expiry, under a single lock.
  void touch_zones_in_mask(const uint32_t mask[4]);
  void set_zone_bypass(uint8_t zone_number, bool bypass);
  void set_zone_alarm(uint8_t zone_number, bool alarm);
  void set_zone_check(uint8_t zone_number, bool check);
  // The panel is displaying "LOBAT nn" for this zone.  Held while the
  // display keeps naming it; dropped K_PANEL_LOWBAT_HOLD_US after it stops.
  void note_panel_lowbat(uint8_t zone_number);

  // -------------------------------------------------------------------
  // Packet decode — called by PacketDispatcher
  // -------------------------------------------------------------------

  // Decode a 5-byte FA expander packet (green-wire monitor, type==1,
  // src==0xFA, size==5).  Updates the open state of the resolved zone
  // and publishes its sensors.  Returns false if the checksum failed.
  bool on_expander_zone_packet(const char *payload, int size);

  // Decode a K_RF_ZONE_MESSAGE_LENGTH-byte FB RF receiver packet (green-wire
  // monitor, type==1, src==0xFB).  Validates the two's-complement
  // checksum, updates the matched zone's open and rflowbat state, and
  // publishes its sensors.
  //
  // Returns the formatted device serial string (e.g. "12340001") so that
  // PacketDispatcher can forward it to the rf_messages text sensor, or an
  // empty string if the checksum failed or the packet was a heartbeat with
  // no zone-state component.
  //
  // If on_rf_direct() updated this zone within the last K_DIRECT_SUPPRESS_US,
  // the state is still updated for consistency but the sensor publish is
  // skipped to prevent duplicate / flapping HA state changes.
  std::string on_rf_zone_packet(const char *payload, int size);

  // Direct fast-path update called by VistaESPHome::rf_direct_task()
  // immediately after CC1101Receiver decodes a valid, non-heartbeat packet.
  // Uses the raw ecp_status byte (same bit layout as the FB status byte)
  // to update zone open/lowbat and publish to Home Assistant without
  // waiting for the panel's F1 poll → FA/FB round-trip.
  // Heartbeat packets (ecp_status & 0x05) are silently ignored.
  // Must only be called from rf_direct_task; protected by zone_mutex_.
  void on_rf_direct(uint32_t serial, uint8_t ecp_status, int8_t rssi = 0);

  // Direct fast-path update called by VistaESPHome::svc_set_zone_fault()
  // when an emulated zone's fault state is changed via the Home Assistant
  // service.  Publishes the new open state immediately without waiting for
  // the panel's ECP echo (FA expander packet or FB RF receiver packet).
  // The ECP-path publish is suppressed for K_DIRECT_SUPPRESS_US afterwards to
  // prevent duplicate / flapping HA state changes.
  // Protected by zone_mutex_; safe to call from the ESPHome main loop task.
  void on_zone_direct(uint8_t zone_number, bool fault);

  // -------------------------------------------------------------------
  // Emulated zone control — called from VistaESPHome service callbacks
  // -------------------------------------------------------------------

  // For RF zones: encodes the fault state into a VistaBus RF message
  // and sends it.  For hardwired zones: sets the expander zone-status
  // bit directly via VistaBus::setZoneStatusBit().
  void send_emulated_fault(uint8_t zone_number, bool fault, VistaBus &bus);

  // -------------------------------------------------------------------
  // Refresh — called by PartitionManager::process_status_flags()
  // -------------------------------------------------------------------

  // Reconcile the zones of one partition against that partition's light
  // flags, apply TTL-based expiry to stale open/check states of every zone,
  // publish per-zone sensors, and update the combined zone-status sensor if
  // its string has changed.
  //
  // partition        — the partition the lights belong to.  Only its zones
  //                    are reconciled against them: another partition's
  //                    Ready, bypass or alarm light says nothing about them.
  // partition_lights — the LightStates decoded from the current F7 packet.
  // ttl              — stale-state expiry in microseconds (from VistaESPHome).
  void refresh(uint8_t partition, const LightStates &partition_lights, int64_t ttl);

  // -------------------------------------------------------------------
  // RF heartbeat emulation
  // -------------------------------------------------------------------

  // Stagger initial heartbeat timestamps across 1–10 minutes for all
  // registered RF zones whose heartbeats are managed internally.
  // Must be called once at the start of the processReceiveQueue task,
  // after all zones are registered.
  void init_rf_heartbeat_timers();

  // Check all RF zones and send a supervision (heartbeat) message to
  // any whose internal timer has expired.  Reschedules the next heartbeat
  // at 70–90 minutes with random jitter.  No-op for zones whose heartbeats
  // are managed externally (external_heartbeat_mode_ == true).
  // Call each iteration of the receive task loop.
  void handle_rf_heartbeats(VistaBus &bus);

  // Send an immediate supervision heartbeat for the specified zone and
  // reset its internal timer (extending it by 70–90 minutes from now).
  // Called by the set_rf_zone_heartbeat HA service.  Safe to call
  // regardless of external_heartbeat_mode_.
  //
  // fault — current open/fault state of the zone; encodes the zone's
  //         loop-fault bit alongside the supervision bit (0x04) so the
  //         panel receives a fully-formed status byte rather than just
  //         the supervision bit with all loops cleared.
  void send_rf_heartbeat(uint8_t zone_number, bool fault, VistaBus &bus);

  // Select heartbeat management mode for virtual RF zones.
  // When true, internal timer-based emission is suppressed and heartbeats
  // must be driven externally via the set_rf_zone_heartbeat service.
  void set_external_heartbeat_mode(bool external) { external_heartbeat_mode_ = external; }

  // -------------------------------------------------------------------
  // Snapshot accessor
  // -------------------------------------------------------------------

  // Build and return the combined zone-status string from current state
  // without triggering any sensor publish.  Useful for an initial publish
  // at startup before the first refresh() call.
  std::string build_zone_status_string() const;

  void publish_initial_states();

  // F7-only fallback.  When F7 is the only fault source -- no AUI address,
  // and no pushed zone status (F8 record 03) seen -- a zone in alarm also
  // reads as triggered on its binary sensor.  Without it a 24-hour zone
  // such as a flood sensor never shows on: it goes straight to
  // "ALARM nn", and F7 reports a zone open only from "FAULT nn".  The
  // binary sensor then stays on until the panel's alarm light goes out
  // (refresh() clears the alarm flag), not when the sensor restores --
  // the price of having no physical fault source, and the safe direction
  // for flood and fire.  Takes zone_mutex_.
  void set_alarm_counts_as_open(bool on);

  // Set once the panel is seen pushing complete fault maps (F8 record 03).
  // refresh() then stops clearing open zones on the Ready light: with a
  // complete map there is nothing stale to clear, and Ready says nothing
  // about 24-hour zones -- the panel stayed Ready through a fire alarm.
  void set_faults_pushed(bool on);

  // Publish the combined zone-status string now if it has changed, rather
  // than waiting for the next refresh() on an F7.  For callers that change
  // several zones at once from outside the F7 path (AUI / pushed fault
  // lists).  Takes zone_mutex_.
  void publish_zone_status();

  // True if any registered zone is a physical RF sensor (rfserial != 0
  // and not emulated).  Used to decide whether the CC1101 packet-absence
  // watchdog should be active — pointless if no physical sensors exist.
  std::vector<uint32_t> physical_rf_serials() const {
    std::vector<uint32_t> serials;
    for (const auto &z : zones_) {
      if (z.active && z.rfserial != 0 && !z.emulated)
        serials.push_back(z.rfserial);
    }
    return serials;
  }

  bool has_physical_rf_zones() const {
    for (const auto &z : zones_) {
      if (z.active && z.rfserial != 0 && !z.emulated)
        return true;
    }
    return false;
  }

 private:
  // -------------------------------------------------------------------
  // Internal helpers
  // -------------------------------------------------------------------

  // Publish both the binary sensor (open) and the text sensor
  // (formatted state string) for a single zone.  Does nothing if both
  // sensor pointers are null.  Publishes unconditionally — see the
  // note on the definition before adding any change-detection here.
  void publish_zone_(Zone *zt);

  // Build the combined zone-status string.  Caller must hold zone_mutex_.
  std::string build_zone_status_string_locked_() const;

  // Publish the combined zone-status string if it differs from the last
  // one sent.  Caller must hold zone_mutex_.
  void publish_zone_status_if_changed_();
  void set_zone_open_locked_(Zone &z, bool open, int64_t now);

  // See ZoneSource.  Caller holds zone_mutex_.
  ZoneOwner owner_(const Zone &z) const;
  // True if z is an active zone of this transmitter.  Serial 0 means "hardwired",
  // so a corrupted packet with serial 0 matches nothing.
  static bool is_rf_zone_of_(const Zone &z, uint32_t serial) { return serial != 0 && z.rfserial == serial && z.active; }

  static bool in_direct_window_(const Zone &z, int64_t now);
  bool accepts_(const Zone &z, ZoneSource source, int64_t now) const;
  void reconcile_with_lights_(Zone &z, const LightStates &partition_lights);

  // Apply the low-battery bit of an RF heartbeat to the sensor's zone,
  // leaving open state alone.  Takes zone_mutex_ itself.
  void apply_heartbeat_lowbat_(uint32_t serial, bool lowbat);

  // A radio message's battery bit for this zone's sensor: a good battery
  // clears the panel's LOBAT flag at once.  Returns true if it did.
  // Caller holds zone_mutex_.
  bool note_radio_battery_(Zone *z, bool lowbat);

  // Guard+lookup helper for set_zone_* methods.  Caller must hold
  // zone_mutex_.  Returns z only when the flag at 'field' needs to
  // change; returns nullptr on missing/inactive/unchanged zone.
  Zone *zone_if_flag_differs_(uint8_t zone_number, bool Zone::*field, bool value);

#ifdef CC1101_RECEIVER
  // Small serial→RSSI cache populated by on_rf_direct() for every
  // decoded packet (including unregistered serials).  Queried by
  // on_rf_zone_packet() ~50–500 ms later to append RSSI to the
  // rf_messages string regardless of zone registration status.
  struct RssiCacheEntry {
    uint32_t serial{0};
    int8_t rssi{0};
  };
  RssiCacheEntry rssi_cache_[K_RSSI_CACHE_SIZE]{};
  uint8_t rssi_cache_idx_{0};

  void store_rssi(uint32_t serial, int8_t rssi);
  int8_t fetch_rssi(uint32_t serial) const;
#endif

  // -------------------------------------------------------------------
  // Member data
  // -------------------------------------------------------------------

  // When true, handle_rf_heartbeats() skips all zones so that the caller
  // (Home Assistant automation) drives heartbeat timing via
  // send_rf_heartbeat().  Defaults to false (internal timer mode).
  bool external_heartbeat_mode_{false};

  // See set_alarm_counts_as_open().
  bool alarm_counts_as_open_{false};

  // See set_faults_pushed().
  bool faults_pushed_{false};

  // Mutex serializing access to zones_ between rf_direct_task and
  // processReceiveQueue.  Created in the constructor; must be taken
  // before any read or write of zones_ from either task.
  SemaphoreHandle_t zone_mutex_{nullptr};

  std::vector<Zone> zones_;

  // Combined zone-status text sensor — one sensor reports all zones.
  // Distinct from the per-zone text_sensor fields inside Zone.
  VistaEcpTextSensor *zone_status_sensor_{nullptr};

  // Previous value of the combined status string; used to suppress
  // redundant publishes when nothing has changed.
  std::string previous_zone_status_;
};

}  // namespace esphome::alarm_panel
