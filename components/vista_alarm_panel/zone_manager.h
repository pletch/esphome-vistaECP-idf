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

// Owns every zone (hardwired, wireless and emulated): its registration, its state and its sensors.
//
// register_zone() and register_zone_text() run during setup.  After that, reports arrive from three tasks: the
// receive task (F7, FA, FB and AUI packets), rf_direct_task (on_rf_direct()) and the main loop (service calls).
// zone_mutex_ protects zones_.
//
// The rf_messages sensor belongs to PacketDispatcher, which publishes what on_rf_zone_packet() returns.
class ZoneManager {
 public:
  ZoneManager();
  ~ZoneManager();

  // Where a report of a zone's open state comes from:
  //
  //   DIRECT: the CC1101 hearing the sensor itself, or Home Assistant setting an emulated zone.  First and freshest.
  //   ECHO: a module's report to the panel (FA or FB), heard on the green wire.
  //   FAULT_LIST: a complete fault map from the panel, by AUI query or pushed in F8 record 03.  The AUI list is about
  //   2.7 s old when it lands.
  //   DISPLAY: the keypad display naming the zone ("FAULT nn", F7).
  //
  // A zone's owner decides when it closes: DIRECT once any direct report has come, else PUSH once the panel pushes
  // fault maps, else DISPLAY, where nothing reports the close and the Ready light or the TTL has to clear it.
  //
  // accepts_() is the one place that decides which reports count:
  //
  //   DIRECT: always.
  //   ECHO: except within K_DIRECT_SUPPRESS_US of a direct report, when it is the same event or stale.
  //   FAULT_LIST: a pushed map except in the direct window, an AUI list except within K_DIRECT_SUPPRESS_LIST_US of a
  //   direct report.  For a DIRECT zone this corrects a close that the radio missed, but only if the panel has its own
  //   receiver: with ours emulated, the panel missed it too.
  //   DISPLAY: not once the panel pushes fault maps, nor in the direct window.  The display can still name a zone the
  //   push has closed.
  //
  // refresh() follows the owner: Ready and the TTL close a zone only for DISPLAY, and a zone in its direct
  // window is left alone.
  enum class ZoneSource : uint8_t { DIRECT, ECHO, FAULT_LIST, DISPLAY };
  enum class ZoneOwner : uint8_t { DIRECT, PUSH, DISPLAY };

  struct Zone {
    VistaEcpBinarySensor *binary_sensor{nullptr};
    VistaEcpTextSensor *text_sensor{nullptr};

    uint8_t zone{0};              // logical zone number (1-based)
    uint8_t partition{0};         // owning partition id
    uint32_t rfserial{0};         // RF device serial; 0 = hardwired
    uint8_t rfloop{0};            // RF loop number (1–4)
    int64_t rfnext_hb{0};         // next check-in we send (µs); 0 = none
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

  // --- Registration — call during VistaESPHome::setup() ---

  // Register a zone's binary sensor and RF parameters, or add them to one that register_zone_text() created.
  void register_zone(VistaEcpBinarySensor *sensor, uint8_t partition, uint8_t zone_number, uint32_t rf_serial,
                     uint8_t rf_loop, bool emulated);

  // Register or update a zone's text sensor.
  // If the zone already exists, only the text sensor pointer is updated.
  void register_zone_text(VistaEcpTextSensor *sensor, uint8_t partition, uint8_t zone_number);

  // Combined zone status text, such as "OP:3,BY:7,CK:12"; empty when all is clear.
  void register_zone_status_sensor(VistaEcpTextSensor *sensor);

  // --- Lookup — non-const because callers may update fields via the pointer ---

  // Returns a pointer into the internal zone list, or nullptr if not found.
  Zone *get_zone(uint16_t zone_number);

  // First zone with this serial, or nullptr.  One transmitter can have several zones, each on its own loop: use
  // is_rf_zone_of_() over all zones to apply a message.
  Zone *get_zone_by_rf_serial(uint32_t serial);

  // --- State setters ---
  // Called for each F7 that names a zone.  They do nothing if the zone is unknown or already in that state, and
  // publish on a change.  Opening a zone clears check and bypass; set_zone_check(true) clears alarm.

  // Note that the panel still reports the zone, which puts off its TTL.
  void touch_zone_time(uint8_t zone_number);

  // Assign a zone's owning partition if it does not already have one.
  // No-op for unregistered, inactive, or already-assigned zones.
  void assign_partition(uint8_t zone_number, uint8_t partition);

  // The keypad display names the zone as faulted ("FAULT nn").  Opens it
  // and refreshes its time, if the display may drive it (see ZoneSource).
  void report_display_fault(uint8_t zone_number);

  // Set every zone from a 128-zone fault mask (mask[0] bit 0 = zone 1), skipping those that do not take fault lists;
  // see ZoneSource.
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

  // --- Packet decode — called by PacketDispatcher ---

  // Apply a zone report from an expander.  Returns false if the checksum failed.
  bool on_expander_zone_packet(const char *payload, int size);

  // Apply a message from an RF receiver to the panel.  Returns the text for the rf_messages sensor, or an empty
  // string if the checksum failed.  Within the direct window the zone state is left alone.
  std::string on_rf_zone_packet(const char *payload, int size);

  // Apply a message decoded by the CC1101 and publish at once, ahead of the panel's round trip.  A check-in updates
  // only the battery and signal level.
  void on_rf_direct(uint32_t serial, uint8_t ecp_status, int8_t rssi = 0);

  // True if the zone is registered with emulated: true.
  bool is_emulated(int32_t zone_number);

  // Set an emulated zone and publish at once.  The echo from the panel is then ignored for K_DIRECT_SUPPRESS_US.
  void on_zone_direct(uint8_t zone_number, bool fault);

  // --- Emulated zone control — called from VistaESPHome service callbacks ---

  // Tell the panel: an RF message for an RF zone, a status bit on the emulated expander for a hardwired one.
  void send_emulated_fault(uint8_t zone_number, bool fault, VistaBus &bus);

  // --- Refresh — called by PartitionManager::process_status_flags() ---

  // Reconcile the zones of one partition with its lights, expire stale open and check states of every zone after
  // 'ttl' microseconds, and publish what changed.  Another partition's lights say nothing about these zones.
  void refresh(uint8_t partition, const LightStates &partition_lights, int64_t ttl);

  // --- RF heartbeat emulation ---

  // Spread the first check-ins of the emulated RF zones over 1-10 minutes.  Call once, after registration.
  void init_rf_heartbeat_timers();

  // Send any check-in that is due and schedule the next in 70-90 minutes.  Does nothing in external mode.
  void handle_rf_heartbeats(VistaBus &bus);

  // Send a check-in for an emulated RF zone now, with its loop bit set if 'fault', and restart its timer.  Works in
  // either mode.
  void send_rf_heartbeat(uint8_t zone_number, bool fault, VistaBus &bus);

  // True: check-ins are sent only through the set_rf_zone_heartbeat service.
  void set_external_heartbeat_mode(bool external) { external_heartbeat_mode_ = external; }

  // --- Snapshot accessor ---

  // Combined zone status text from the current state, without publishing it.
  std::string build_zone_status_string() const;

  void publish_initial_states();

  // With F7 as the only fault source, let a zone in alarm read as open too.  A 24-hour zone such as a flood sensor
  // goes straight to "ALARM nn" and would never show otherwise.  It then stays on until the alarm light goes out, not
  // when the sensor restores.
  void set_alarm_counts_as_open(bool on);

  // The panel pushes complete fault maps (F8 record 03).  refresh() then stops clearing zones on the Ready light,
  // which says nothing about 24-hour zones: the panel stayed Ready through a fire alarm.
  void set_faults_pushed(bool on);

  // Publish the combined status now if it changed, for callers that set several zones outside an F7.
  void publish_zone_status();

  // Serials of the physical RF sensors.  Without any, the CC1101 packet watchdog is pointless.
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
  // --- Internal helpers ---

  // Publish both sensors of a zone.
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

  // Apply a radio message's battery bit: a good battery clears the panel's LOBAT flag at once, and then this returns
  // true.  Caller holds zone_mutex_.
  bool note_radio_battery_(Zone *z, bool lowbat);

  // The zone, if the flag at 'field' has to change to 'value'; otherwise nullptr.  Caller holds zone_mutex_.
  Zone *zone_if_flag_differs_(uint8_t zone_number, bool Zone::*field, bool value);

#ifdef CC1101_RECEIVER
  // Signal levels by serial, unregistered ones included.  on_rf_direct() stores them and on_rf_zone_packet() adds
  // them to the rf_messages text 50-500 ms later.
  struct RssiCacheEntry {
    uint32_t serial{0};
    int8_t rssi{0};
  };
  RssiCacheEntry rssi_cache_[K_RSSI_CACHE_SIZE]{};
  uint8_t rssi_cache_idx_{0};

  void store_rssi(uint32_t serial, int8_t rssi);
  int8_t fetch_rssi(uint32_t serial) const;
#endif

  // --- Member data ---

  // Check-ins are sent by the service only.
  bool external_heartbeat_mode_{false};

  // See set_alarm_counts_as_open().
  bool alarm_counts_as_open_{false};

  // See set_faults_pushed().
  bool faults_pushed_{false};

  // Protects zones_ and rssi_cache_.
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
