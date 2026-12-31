// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "esphome/core/defines.h"
#include "esphome/core/log.h"
#include "zone_manager.h"
#include "sensor_interfaces.h"
#include "app_constants.h"
#include "ecp_bus/expander_map.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <cstdio>
#include <cstring>
#include <cinttypes>

namespace esphome::alarm_panel {
static constexpr const char *TAG = "vista-zone";

// K_DIRECT_SUPPRESS_US is defined centrally in app_constants.h.

#ifdef CC1101_RECEIVER
void ZoneManager::store_rssi(uint32_t serial, int8_t rssi) {
  for (auto &e : rssi_cache_)
    if (e.serial == serial) {
      e.rssi = rssi;
      return;
    }
  rssi_cache_[rssi_cache_idx_] = {serial, rssi};
  rssi_cache_idx_ = (rssi_cache_idx_ + 1) % K_RSSI_CACHE_SIZE;
}

int8_t ZoneManager::fetch_rssi(uint32_t serial) const {
  for (const auto &e : rssi_cache_)
    if (e.serial == serial)
      return e.rssi;
  return 0;
}
#endif

// RAII mutex guard — takes the semaphore on construction, gives on destruction.
// Handles all early-return paths in methods that access zones_.
//
// Publishing a zone under this lock is safe: process() only records the value
// for the main loop (loop_publisher.h), so no automation can run here and
// re-enter the component while the lock is held.
struct ZoneMutexGuard {
  SemaphoreHandle_t sem;
  explicit ZoneMutexGuard(SemaphoreHandle_t s) : sem(s) { xSemaphoreTake(sem, portMAX_DELAY); }
  ~ZoneMutexGuard() { xSemaphoreGive(sem); }
};

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

ZoneManager::ZoneManager() {
  zone_mutex_ = xSemaphoreCreateMutex();
  ESP_ERROR_CHECK(zone_mutex_ == nullptr ? ESP_ERR_NO_MEM : ESP_OK);
}

ZoneManager::~ZoneManager() {
  if (zone_mutex_ != nullptr) {
    vSemaphoreDelete(zone_mutex_);
    zone_mutex_ = nullptr;
  }
}

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

// Translate an rfloop number (1–4) into the bit mask used in RF status bytes.
static uint8_t rfloop_to_mask(uint8_t rfloop) {
  switch (rfloop) {
    case 1:
      return 0x80;
    case 2:
      return 0x20;
    case 3:
      return 0x10;
    case 4:
      return 0x40;
    default:
      return 0x80;
  }
}

// Publish both sensors for a zone based on its current state flags.
// Text sensor format: [B|A|""][T|O|C][L|""]
//   B = bypassed, A = alarm, T = trouble/check, O = open, C = closed, L = low battery
// Binary sensor: true when zone is open OR in check/trouble state.
// refresh() calls this for every active zone on every F7.  Only changes
// reach Home Assistant: ESPHome's binary sensor drops a state equal to its
// current one, and the text sensor is sent through process_if_changed().
// Re-sending unchanged values did not resync anything -- the binary sensor
// discarded them, and the API sends every entity's state on reconnect.
void ZoneManager::publish_zone_(Zone *zt) {
  if (zt->text_sensor != nullptr) {
    // Fault/open/closed status character
    const char *zs = zt->check ? "T" : zt->open ? "O" : "C";
    // Prefix: bypass takes priority over alarm
    const char *prefix = zt->bypass ? "B" : zt->alarm ? "A" : "";
    // Suffix: low RF battery
    const char *lb = (zt->rflowbat || zt->panel_lowbat) ? "L" : "";

    std::string msg = std::string(prefix) + zs + lb;
    zt->text_sensor->process_if_changed(msg);
  }

  if (zt->binary_sensor != nullptr)
    // Open (or, in the F7-only fallback, in alarm) -- not check.  A check
    // is a trouble such as a case tamper: a 5800PIR with its cover off for
    // a battery change read as motion for 80 s.  The trouble still shows as
    // "T" on the text sensor, "CK" in the zone status, and on Trouble.
    zt->binary_sensor->process(zt->open || (zt->alarm && alarm_counts_as_open_));
}

void ZoneManager::set_alarm_counts_as_open(bool on) {
  ZoneMutexGuard guard(zone_mutex_);
  if (alarm_counts_as_open_ == on)
    return;
  alarm_counts_as_open_ = on;
  ESP_LOGI(TAG, "Zone alarm %s the zone binary sensor (F7-only fallback %s).", on ? "sets" : "no longer sets",
           on ? "on" : "off");
  // Republish anything the change affects; the rest is unchanged.
  for (auto &z : zones_) {
    if (z.active && z.alarm)
      publish_zone_(&z);
  }
}

void ZoneManager::publish_zone_status() {
  ZoneMutexGuard guard(zone_mutex_);
  publish_zone_status_if_changed_();
}

// Caller must hold zone_mutex_.
void ZoneManager::publish_zone_status_if_changed_() {
  std::string status_msg = build_zone_status_string_locked_();
  if (status_msg == previous_zone_status_)
    return;
  if (zone_status_sensor_ != nullptr)
    zone_status_sensor_->process(status_msg);
  previous_zone_status_ = status_msg;
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

void ZoneManager::register_zone(VistaEcpBinarySensor *sensor, uint8_t partition, uint8_t zone_number,
                                uint32_t rf_serial, uint8_t rf_loop, bool emulated) {
  // If the zone already exists (registered by register_zone_text earlier,
  // or a duplicate call), update the binary sensor and RF fields in place.
  for (auto &z : zones_) {
    if (z.zone == zone_number) {
      z.binary_sensor = sensor;
      z.rfserial = rf_serial;
      z.rfloop = rf_loop;
      z.emulated = emulated;
      ESP_LOGI(TAG, "Updated binary sensor for zone %d  rfserial:%" PRIu32 "  rfloop:%d", z.zone, z.rfserial, z.rfloop);
      return;
    }
  }

  // New zone entry.
  Zone z;
  z.binary_sensor = sensor;
  z.partition = partition;
  z.zone = zone_number;
  z.rfserial = rf_serial;
  z.rfloop = rf_loop;
  z.emulated = emulated;
  // Physical CC1101 zones rely on the sensor's own heartbeats forwarded
  // by CC1101Receiver; the internal timer is only needed for emulated zones
  // (which have no physical sensor).  Disabling it for physical zones also
  // ensures rf_messages always shows RSSI for registered zones (the FB
  // heartbeat always originates from a CC1101 decode, so the RSSI cache
  // is populated before on_rf_zone_packet runs).
#ifdef CC1101_RECEIVER
  z.rfnext_hb = (rf_serial != 0 && !emulated) ? 0 : 1;
#else
  z.rfnext_hb = 1;  // non-zero sentinel: heartbeat timer not yet initialized
#endif
  z.active = true;
  zones_.push_back(z);

  if (rf_serial == 0) {
    if (emulated) {
      ESP_LOGI(TAG, "Registered emulated hardwired zone %d", zone_number);
    } else {
      ESP_LOGI(TAG, "Registered hardwired zone %d", zone_number);
    }
  } else {
    if (emulated) {
      ESP_LOGI(TAG, "Registered emulated wireless zone %d  rfserial:%" PRIu32 "  rfloop:%d", zone_number, rf_serial,
               rf_loop);
    } else {
      ESP_LOGI(TAG, "Registered wireless zone %d  rfserial:%" PRIu32 "  rfloop:%d", zone_number, rf_serial, rf_loop);
    }
  }
}

void ZoneManager::register_zone_text(VistaEcpTextSensor *sensor, uint8_t partition, uint8_t zone_number) {
  // Update in place if zone already exists.
  for (auto &z : zones_) {
    if (z.zone == zone_number) {
      z.text_sensor = sensor;
      ESP_LOGI(TAG, "Updated text sensor for zone %d", z.zone);
      return;
    }
  }

  // New zone entry — binary sensor will be attached later if needed.
  Zone z;
  z.text_sensor = sensor;
  z.partition = partition;
  z.zone = zone_number;
  z.active = true;
  zones_.push_back(z);
  ESP_LOGI(TAG, "Registered zone %d (text sensor only)", zone_number);
}

// ---------------------------------------------------------------------------
// Zone text sensor (separate from per-zone sensors)
// ---------------------------------------------------------------------------

void ZoneManager::register_zone_status_sensor(VistaEcpTextSensor *sensor) { zone_status_sensor_ = sensor; }

ZoneManager::Zone *ZoneManager::get_zone(uint16_t zone_number) {
  for (auto &z : zones_) {
    if (z.zone == zone_number)
      return &z;
  }
  return nullptr;
}

ZoneManager::Zone *ZoneManager::get_zone_by_rf_serial(uint32_t serial) {
  // serial 0 is the sentinel for "hardwired zone" (Zone::rfserial default).
  // A real RF device never has serial 0, so reject it here — otherwise a
  // corrupted serial-0 RF packet would match and overwrite the first
  // hardwired zone's state.
  if (serial == 0)
    return nullptr;
  for (auto &z : zones_) {
    if (z.rfserial == serial)
      return &z;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// Individual state setters
// These are called by PartitionManager::process_status_flags() when it
// decodes zone-level events from F7 status bytes.  Each setter guards
// against redundant transitions and publishes immediately on change.
// ---------------------------------------------------------------------------

// Common guard+lookup for set_zone_* methods.  Returns a pointer to the
// zone only if the flag at 'field' needs to change; returns nullptr if
// the zone is missing, inactive, or already in the requested state.
// Caller must hold zone_mutex_.
ZoneManager::Zone *ZoneManager::zone_if_flag_differs_(uint8_t zone_number, bool Zone::*field, bool value) {
  Zone *z = get_zone(zone_number);
  if (z == nullptr || !z->active)
    return nullptr;
  if (z->*field == value)
    return nullptr;
  return z;
}

void ZoneManager::touch_zone_time(uint8_t zone_number) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = get_zone(zone_number);
  if (z != nullptr)
    z->time = esp_timer_get_time();
}

void ZoneManager::assign_partition(uint8_t zone_number, uint8_t partition) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = get_zone(zone_number);
  if (z != nullptr && z->active && z->partition == 0)
    z->partition = partition;
}

// ---------------------------------------------------------------------------
// Source precedence -- see ZoneSource in zone_manager.h
// ---------------------------------------------------------------------------

ZoneManager::ZoneOwner ZoneManager::owner_(const Zone &z) const {
  if (z.last_direct_time != 0)
    return ZoneOwner::DIRECT;
  if (faults_pushed_)
    return ZoneOwner::PUSH;
  return ZoneOwner::DISPLAY;
}

bool ZoneManager::in_direct_window_(const Zone &z, int64_t now) {
  return z.last_direct_time != 0 && (now - z.last_direct_time) < K_DIRECT_SUPPRESS_US;
}

bool ZoneManager::accepts_(const Zone &z, ZoneSource source, int64_t now) const {
  switch (source) {
    case ZoneSource::DIRECT:
      return true;
    case ZoneSource::ECHO:
      return !in_direct_window_(z, now);
    case ZoneSource::FAULT_LIST:
      return owner_(z) != ZoneOwner::DIRECT;
    case ZoneSource::DISPLAY:
      return !faults_pushed_ && !in_direct_window_(z, now);
  }
  return false;
}

void ZoneManager::report_display_fault(uint8_t zone_number) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = get_zone(zone_number);
  if (z == nullptr || !z->active || faults_pushed_)
    return;
  const int64_t now = esp_timer_get_time();
  // Refresh the time every cycle the zone is still named, not just on the
  // transition, so it does not expire while the panel is reporting it.
  // This holds within the direct window too.
  z->time = now;
  if (z->open)
    return;
  if (!accepts_(*z, ZoneSource::DISPLAY, now)) {
    // A stale F7 (display not yet updated by the module's report) must not
    // overwrite what the direct path just published.
    ESP_LOGD(TAG, "Display fault suppressed for zone %d (direct path active)", z->zone);
    return;
  }
  set_zone_open_locked_(*z, true, now);
}

// Caller holds zone_mutex_ and has checked that the zone accepts the change.
void ZoneManager::set_zone_open_locked_(Zone &z, bool open, int64_t now) {
  z.open = open;
  z.check = false;   // open and check are mutually exclusive
  z.bypass = false;  // opening clears bypass
  z.time = now;
  publish_zone_(&z);
}

// Bit n-1 of the 128-bit mask (mask[0] = zones 1-32, ...) is zone n.
static bool zone_in_mask(const uint32_t mask[4], uint16_t zone) {
  if (zone < 1 || zone > 128)
    return false;
  return ((mask[(zone - 1) / 32] >> ((zone - 1) % 32)) & 0x01u) != 0;
}

void ZoneManager::apply_fault_mask(const uint32_t mask[4]) {
  ZoneMutexGuard guard(zone_mutex_);
  const int64_t now = esp_timer_get_time();
  for (auto &z : zones_) {
    if (!z.active || !accepts_(z, ZoneSource::FAULT_LIST, now))
      continue;
    const bool faulted = zone_in_mask(mask, z.zone);
    if (faulted)
      z.time = now;  // re-reported: defer TTL expiry
    if (z.open != faulted)
      set_zone_open_locked_(z, faulted, now);
  }
}

void ZoneManager::touch_zones_in_mask(const uint32_t mask[4]) {
  ZoneMutexGuard guard(zone_mutex_);
  const int64_t now = esp_timer_get_time();
  for (auto &z : zones_) {
    if (zone_in_mask(mask, z.zone))
      z.time = now;
  }
}

void ZoneManager::set_zone_bypass(uint8_t zone_number, bool bypass) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = zone_if_flag_differs_(zone_number, &Zone::bypass, bypass);
  if (z == nullptr)
    return;
  z->bypass = bypass;
  z->time = esp_timer_get_time();
  publish_zone_(z);
}

void ZoneManager::set_zone_alarm(uint8_t zone_number, bool alarm) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = zone_if_flag_differs_(zone_number, &Zone::alarm, alarm);
  if (z == nullptr)
    return;
  z->alarm = alarm;
  z->time = esp_timer_get_time();
  publish_zone_(z);
}

void ZoneManager::set_zone_check(uint8_t zone_number, bool check) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = zone_if_flag_differs_(zone_number, &Zone::check, check);
  if (z == nullptr)
    return;
  z->check = check;
  if (check) {
    // A trouble supersedes the alarm.  It leaves open alone: the binary
    // sensor reports only open, so a zone that is open and in trouble
    // must still read open.  The text sensor shows "T" ahead of "O".
    z->alarm = false;
  }
  z->time = esp_timer_get_time();
  publish_zone_(z);
}

// Every 5800-series message carries the battery bit, heartbeats included,
// but heartbeats are kept out of zone state, and until now that took the
// battery bit with it.  A low-battery flag could then only change on a
// non-heartbeat message -- for a motion sensor, a trip -- so one low reading
// (a weak cell sagging under a transmit) stuck in Home Assistant until the
// next trip, while the panel had long since seen good-battery check-ins.
// A heartbeat is the sensor's current word on its battery, so apply it.
void ZoneManager::apply_heartbeat_lowbat_(uint32_t serial, bool lowbat) {
  ZoneMutexGuard guard(zone_mutex_);
  bool changed = false;
  for (auto &z : zones_) {
    if (!is_rf_zone_of_(z, serial))
      continue;
    const bool cleared_panel = note_radio_battery_(&z, lowbat);
    if (z.rflowbat == lowbat && !cleared_panel)
      continue;
    z.rflowbat = lowbat;
    ESP_LOGI(TAG, "RF serial %" PRIu32 " (zone %d) low battery %s by heartbeat", serial, z.zone,
             lowbat ? "set" : "cleared");
    publish_zone_(&z);
    changed = true;
  }
  if (changed)
    publish_zone_status_if_changed_();
}

// The sensor's own radio message is the most direct word on its battery:
// a good one clears the panel's LOBAT flag at once, rather than waiting
// out K_PANEL_LOWBAT_HOLD_US.  After a battery change the sensor reported
// good at 21:09:11; the panel's report of it cleared (CID 3384) followed
// at 21:09:28, and the hold ran on to 21:11:10.  Returns true if it
// cleared the flag.  Caller holds zone_mutex_.
bool ZoneManager::note_radio_battery_(Zone *z, bool lowbat) {
  if (lowbat)
    return false;
  z->radio_goodbat_time = esp_timer_get_time();
  if (!z->panel_lowbat)
    return false;
  z->panel_lowbat = false;
  ESP_LOGI(TAG, "Zone %d: sensor reports a good battery; clearing panel low battery", z->zone);
  return true;
}

void ZoneManager::note_panel_lowbat(uint8_t zone_number) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = get_zone(zone_number);
  if (z == nullptr || !z->active)
    return;
  const int64_t now = esp_timer_get_time();
  // A LOBAT frame just after the sensor reported a good battery lags it:
  // the panel got the same message through the relay.
  if (z->radio_goodbat_time != 0 && now - z->radio_goodbat_time < K_PANEL_LOWBAT_RADIO_GUARD_US)
    return;
  z->panel_lowbat_time = now;
  if (z->panel_lowbat)
    return;
  z->panel_lowbat = true;
  ESP_LOGI(TAG, "Zone %d: panel reports low battery", z->zone);
  publish_zone_(z);
}

void ZoneManager::set_faults_pushed(bool on) {
  ZoneMutexGuard guard(zone_mutex_);
  faults_pushed_ = on;
}

// ---------------------------------------------------------------------------
// FA expander packet decode
//
// Called by PacketDispatcher when a green-wire (type==1) FA packet of exactly
// 5 bytes arrives from the monitor task.  Validates the checksum, decodes the
// zone number from the expander address byte and zone-within-expander bits,
// then updates state.
//
// Packet layout (from protocol reverse engineering in the original):
//   payload[0] — expander address (0x07–0x0B, or 0x01 on an SE panel)
//   payload[1] — sequence byte; its high nibble is the kind of reply
//   payload[2..3] — zone and loop state; see decode_expander_report()
//   payload[4] — two's-complement checksum
// ---------------------------------------------------------------------------

bool ZoneManager::on_expander_zone_packet(const char *payload, int size) {
  if (size != K_FA_EXT_ZONE_MESSAGE_LENGTH || !valid_chksum_two(payload, 0, size))
    return false;

  ZoneMutexGuard guard(zone_mutex_);

  // Read every byte through uint8_t before shifting, so the result does not
  // depend on whether char is signed (unsigned on the ESP-IDF compilers,
  // signed on a typical host build).
  const uint8_t addr = static_cast<uint8_t>(payload[0]);
  const uint8_t b2 = static_cast<uint8_t>(payload[2]);
  const uint8_t b3 = static_cast<uint8_t>(payload[3]);

  if (expander_first_zone(addr) == 0) {
    ESP_LOGW(TAG, "FA packet: unrecognized expander address 0x%02X", addr);
    return true;
  }
  const ExpanderReport report = decode_expander_report(addr, static_cast<uint8_t>(payload[1]), b2, b3);
  if (report.zone == 0) {
    ESP_LOGD(TAG, "FA packet from expander %d reports no zone", addr);
    return true;
  }
  const int z = report.zone;
  const bool open = report.open;
  Zone *zt = get_zone(static_cast<uint16_t>(z));
  if (zt != nullptr && zt->active) {
    const int64_t now = esp_timer_get_time();
    zt->time = now;

    if (!accepts_(*zt, ZoneSource::ECHO, now)) {
      // on_zone_direct() already published this event.
      ESP_LOGD(TAG, "ECP-path update suppressed for zone %d (direct path active)", z);
    } else {
      zt->open = open;
      publish_zone_(zt);
    }
#ifdef DEBUG_LOG
    ESP_LOGD(TAG, "FA expander zone %d: %s", z, open ? "open" : "closed");
#endif
  }
  return true;
}

// ---------------------------------------------------------------------------
// FB RF receiver packet decode
//
// Called by PacketDispatcher when a green-wire (type==1) FB packet of
// K_RF_ZONE_MESSAGE_LENGTH bytes arrives from the monitor task.  Validates the
// two's-complement checksum, extracts the 20-bit device serial (0–0xFFFFF), and updates
// the matching zone's open/lowbat state.
//
// Packet layout:
//   payload[0]     — RF receiver address byte
//   payload[1]     — sequence byte
//   payload[2]     — bit 7 = valid-sensor flag; bits 3:0 = serial bits 19:16
//   payload[3]     — serial bits 15:8
//   payload[4]     — serial bits 7:0
//   payload[5]     — status byte (loop bits, low-bat, supervision flags)
//   payload[6]     — two's-complement checksum over bytes 0–5
//
// Status byte bit meanings (from protocol comments):
//   bit 7 (0x80) — loop 1
//   bit 5 (0x20) — loop 2
//   bit 4 (0x10) — loop 3
//   bit 6 (0x40) — loop 4
//   bit 2 (0x04) — supervision/heartbeat flag
//   bit 0 (0x01) — low battery
//
// 0x01 was long read as a second heartbeat flag, and 0x02 as low battery.
// Injecting status bytes into a VISTA-20P (rev 10) settled it: 0x01 brings
// up "LOBAT nn", 0x02 does nothing.  Reading 0x01 as a heartbeat had also
// thrown away every low-battery message from a real receiver.
//
// Heartbeats (payload[5] & 0x04) are ignored for zone state but the
// serial is still published to the rf_messages sensor.
//
// Returns the formatted serial string so PacketDispatcher can pass it to
// the rf_messages text sensor, or an empty string if the checksum failed.
// ---------------------------------------------------------------------------

std::string ZoneManager::on_rf_zone_packet(const char *payload, int size) {
  if (size != K_RF_ZONE_MESSAGE_LENGTH)
    return "";

  // Validate two's-complement checksum over bytes 0–5.
  uint8_t chksum = 0;
  for (int i = 0; i < K_RF_ZONE_MESSAGE_LENGTH - 1; i++)
    chksum += static_cast<uint8_t>(payload[i]);
  chksum = static_cast<uint8_t>(~chksum + 1);

  if (chksum != static_cast<uint8_t>(payload[6])) {
    ESP_LOGW(TAG, "FB RF packet checksum failed (got 0x%02X, expected 0x%02X)", static_cast<uint8_t>(payload[6]),
             chksum);
    return "";
  }

  // Reconstruct 20-bit device serial from bytes 2–4.
  // Byte 2: bit 7 = valid-sensor flag (always 1, masked off); bits 3:0 = serial bits 19:16.
  const uint32_t serial = (static_cast<uint32_t>(payload[2] & 0x0F) << 16) +
                          (static_cast<uint32_t>(static_cast<uint8_t>(payload[3])) << 8) +
                          static_cast<uint32_t>(static_cast<uint8_t>(payload[4]));

  // Format the display string for the rf_messages sensor.
  // Without CC1101: "<serial>:0x<status>"        e.g. "231357:0x80"
  // With CC1101:    "<serial>:0x<status>:<N>dBm" e.g. "231357:0x80:-72dBm"
  // The status byte encodes loop bits [7,6,5,4], heartbeat [2], lowbat [0].
  const uint8_t status_byte = static_cast<uint8_t>(payload[5]);
  char serial_str[20];
  snprintf(serial_str, sizeof(serial_str), "%" PRIu32 "%04" PRIu32 ":0x%02X", serial / 10000, serial % 10000,
           status_byte);

#ifdef DEBUG_LOG
  ESP_LOGI(TAG, "RFX: %s", serial_str);
#endif

  // Supervision / heartbeat packets: skip zone state update, still report
  // serial.  Only the battery bit is applied -- see apply_heartbeat_lowbat_().
  if (status_byte & 0x04) {
    apply_heartbeat_lowbat_(serial, (status_byte & 0x01) != 0);
#ifdef CC1101_RECEIVER
    {
      ZoneMutexGuard guard(zone_mutex_);
      Zone *zt = get_zone_by_rf_serial(serial);
      if (zt != nullptr && zt->active && zt->emulated) {
        char emu_str[28];
        snprintf(emu_str, sizeof(emu_str), "%s:(emu)", serial_str);
        return std::string(emu_str);
      }
      const int8_t rssi = fetch_rssi(serial);
      if (rssi != 0) {
        char rssi_str[28];
        snprintf(rssi_str, sizeof(rssi_str), "%s:%ddBm", serial_str, rssi);
        return std::string(rssi_str);
      }
    }
#endif
    return std::string(serial_str);
  }

  ZoneMutexGuard guard(zone_mutex_);

  const bool lowbat = (status_byte & 0x01) != 0;
  const int64_t now = esp_timer_get_time();
  for (auto &z : zones_) {
    if (!is_rf_zone_of_(z, serial))
      continue;
    z.time = now;

    if (!accepts_(z, ZoneSource::ECHO, now)) {
      // Direct path has authoritative state; reject the ECP update entirely
      // so stale pre-event panel state cannot overwrite what was already
      // sent to Home Assistant.
      ESP_LOGD(TAG, "ECP-path update suppressed for serial %" PRIu32 " zone %d (direct path active)", serial, z.zone);
      continue;
    }
    z.open = (status_byte & rfloop_to_mask(z.rfloop)) != 0;
    z.rflowbat = lowbat;
    note_radio_battery_(&z, lowbat);
    publish_zone_(&z);
  }

#ifdef CC1101_RECEIVER
  const Zone *zt = get_zone_by_rf_serial(serial);
  if (zt != nullptr && zt->active && zt->emulated) {
    char emu_str[28];
    snprintf(emu_str, sizeof(emu_str), "%s:(emu)", serial_str);
    return std::string(emu_str);
  }
  {
    const int8_t rssi = fetch_rssi(serial);
    if (rssi != 0) {
      char rssi_str[28];
      snprintf(rssi_str, sizeof(rssi_str), "%s:%ddBm", serial_str, rssi);
      return std::string(rssi_str);
    }
  }
#endif
  return std::string(serial_str);
}

// ---------------------------------------------------------------------------
// Direct fast-path RF update
//
// Called by VistaESPHome::rf_direct_task() immediately after CC1101Receiver
// decodes a valid, non-duplicate, non-heartbeat packet.  Uses the raw
// ecp_status byte (same bit layout as the FB status byte from the panel)
// to update zone state and publish to Home Assistant without waiting for the
// panel's F1 poll → FA/FB round-trip.
//
// Records last_direct_time so that on_rf_zone_packet() can recognize and
// suppress the later ECP-path echo for the same event.
// ---------------------------------------------------------------------------

void ZoneManager::on_rf_direct(uint32_t serial, uint8_t ecp_status, int8_t rssi) {
#ifdef CC1101_RECEIVER
  // Cache RSSI for every serial before any early-return so that
  // on_rf_zone_packet() can include it for unregistered zones too.
  if (rssi != 0)
    store_rssi(serial, rssi);
#endif
  // Heartbeat packets carry no zone-state information.  The ECP path
  // still needs them for panel supervision, so they are not filtered
  // in CC1101Receiver; guard here as a safety net.  The battery bit is the
  // exception -- see apply_heartbeat_lowbat_().
  if (ecp_status & 0x04) {
    apply_heartbeat_lowbat_(serial, (ecp_status & 0x01) != 0);
    return;
  }

  ZoneMutexGuard guard(zone_mutex_);

  const bool lowbat = (ecp_status & 0x01) != 0;
  const int64_t now = esp_timer_get_time();
  bool matched = false;
  for (auto &z : zones_) {
    if (!is_rf_zone_of_(z, serial))
      continue;
    matched = true;
    z.last_direct_time = now;
    z.time = now;
    z.open = (ecp_status & rfloop_to_mask(z.rfloop)) != 0;
    z.rflowbat = lowbat;
    note_radio_battery_(&z, lowbat);

    ESP_LOGD(TAG, "RF direct: serial=%" PRIu32 "  zone=%d  open=%d  lowbat=%d  rssi=%d dBm", serial, z.zone, z.open,
             lowbat, rssi);

    publish_zone_(&z);
  }
  if (!matched)
    return;

  // Keep the combined ZONE_STATUS sensor in step with the per-zone
  // entities.  Without this it only updates inside refresh() on the
  // next F7, so the two representations of the same state disagree in
  // HA for up to a full poll cycle.  The mutex is already held.
  publish_zone_status_if_changed_();
}

// ---------------------------------------------------------------------------
// Direct fast-path for emulated zone fault changes
//
// Called by VistaESPHome::svc_set_zone_fault() immediately before it sends
// the fault state to the panel via send_emulated_fault().  Publishes the new
// open state to Home Assistant without waiting for the panel's ECP echo
// (FA expander packet for hardwired zones, FB RF packet for RF zones).
//
// Records last_direct_time so that both on_expander_zone_packet() and
// on_rf_zone_packet() will suppress the later ECP-path echo.
// ---------------------------------------------------------------------------

void ZoneManager::on_zone_direct(uint8_t zone_number, bool fault) {
  ZoneMutexGuard guard(zone_mutex_);

  Zone *z = get_zone(zone_number);
  if (z == nullptr || !z->active)
    return;

  const int64_t now = esp_timer_get_time();
  z->last_direct_time = now;
  z->time = now;
  z->open = fault;

  ESP_LOGD(TAG, "Zone direct: zone=%d  fault=%d", zone_number, fault);

  publish_zone_(z);
  publish_zone_status_if_changed_();  // mutex already held
}

// ---------------------------------------------------------------------------
// Emulated zone fault — called from VistaESPHome service callbacks
// via VistaBus.
// ---------------------------------------------------------------------------

void ZoneManager::send_emulated_fault(uint8_t zone_number, bool fault, VistaBus &bus) {
  // Reached from svc_set_zone_fault on the ESPHome main-loop task — a
  // third task alongside rf_direct_task and processReceiveQueue — so
  // the zones_ read below needs the mutex like every other accessor.
  // Snapshot the fields under the lock and release it before touching
  // the bus, so a blocking bus call never holds the zone lock.
  uint32_t serial = 0;
  uint8_t loop = 0;
  {
    ZoneMutexGuard guard(zone_mutex_);
    const Zone *z = get_zone(zone_number);
    if (z == nullptr) {
      ESP_LOGW(TAG, "send_emulated_fault: zone %d not registered", zone_number);
      return;
    }
    serial = z->rfserial;
    loop = z->rfloop;
  }

  if (serial != 0) {
    const uint8_t mask = rfloop_to_mask(loop);
    // fault=true sets only this zone's loop bit; fault=false clears it.  The
    // message must not carry 0x80 as a constant: 0x80 is loop 1's own bit, so
    // an earlier (0x80 | mask) / (0x80 & mask) form faulted loop 1 alongside
    // loops 2-4 and never restored a loop-1 zone.  Same encoding as the
    // heartbeat path.
    const uint8_t msg = fault ? mask : 0;
    ESP_LOGI(TAG, "Emulated RF zone %d fault:%d  serial:%" PRIu32, zone_number, fault, serial);
    bus.send_rf_msg(serial, msg);
  } else {
    ESP_LOGI(TAG, "Emulated hardwired zone %d fault:%d", zone_number, fault);
    bus.set_zone_status_bit(zone_number, fault);
  }
}

// ---------------------------------------------------------------------------
// Refresh — called from PartitionManager::process_status_flags() once per F7
// cycle after zone events have been applied.  Clears stale zone states that
// are no longer consistent with the panel's current light-state, then
// publishes the combined zone-status string if it has changed.
// ---------------------------------------------------------------------------

void ZoneManager::refresh(uint8_t partition, const LightStates &partition_lights, int64_t ttl) {
  ZoneMutexGuard guard(zone_mutex_);
  const int64_t now = esp_timer_get_time();

  for (auto &z : zones_) {
    if (!z.active || !z.partition)
      continue;

    // If the direct path has recently published authoritative state to HA,
    // skip reconciliation and publish for ALL zone types — not just RF zones.
    // Emulated expander zones (rfserial == 0) are equally vulnerable to a
    // stale F7 cycle arriving before the panel has processed the ECP echo.
    if (in_direct_window_(z, now))
      continue;

    // --- State reconciliation against panel light flags ---
    // Only for this partition's zones; the TTL expiry below applies to all.
    if (z.partition == partition)
      reconcile_with_lights_(z, partition_lights);

    // Panel-reported low battery lapses once the display stops naming the
    // zone.  Longer than the zone TTL: a trouble shares the keypad rotation
    // with everything else pending, and a battery flag that flickers is
    // worse than one that clears a little late.
    if (z.panel_lowbat && (now - z.panel_lowbat_time) > K_PANEL_LOWBAT_HOLD_US) {
      z.panel_lowbat = false;
      ESP_LOGI(TAG, "Zone %d: panel no longer reports low battery", z.zone);
    }

    // --- TTL-based expiry ---

    // Open and check states expire after TTL microseconds if the panel
    // has not re-reported them.  Bypassed zones are exempt.
    //
    // So are zones the pushed fault map owns: the map is complete and sent
    // on every change, so a zone is open until a push says otherwise.
    // Nothing else re-reports it in between unless the panel has an AUI
    // enabled in *189 (its fault broadcast), or shows "FAULT nn", which it
    // does not while armed -- so a zone left open while armed read as
    // closed a TTL after the push.  Zones with a direct path keep the TTL.
    if (owner_(z) != ZoneOwner::PUSH && !z.bypass && z.open && (now - z.time) > ttl)
      z.open = false;

    if (!z.bypass && z.check && (now - z.time) > ttl)
      z.check = false;

    publish_zone_(&z);
  }

  publish_zone_status_if_changed_();
}

// Clear zone flags that the owning partition's lights show to be stale.
// Caller holds zone_mutex_.
void ZoneManager::reconcile_with_lights_(Zone &z, const LightStates &partition_lights) {
  // If the panel reports ready, an open (non-bypassed) zone that F7 put
  // there is stale.  Not one whose owner reports its own restore -- a
  // direct path (CC1101 or emulated), or the panel's pushed fault map:
  // Ready says nothing about 24-hour zones, and the panel stayed Ready
  // through a fire alarm, so this cleared an emulated smoke zone 5 s into
  // the fire while it was still faulted.
  if (owner_(z) == ZoneOwner::DISPLAY && !z.bypass && z.open && partition_lights.ready) {
    ESP_LOGI(TAG, "Zone %d: open but panel ready — clearing open state", z.zone);
    z.open = false;
    z.check = false;
    z.alarm = false;
  }

  // If the bypass light is off, clear any lingering bypass flag.
  if (z.bypass && !partition_lights.bypass)
    z.bypass = false;

  // If the alarm and fire lights are both off, clear any lingering alarm
  // flag.  The fire light counts because a fire alarm ("FIRE nn") also
  // sets the zone's alarm flag.
  if (z.alarm && !partition_lights.alarm && !partition_lights.fire)
    z.alarm = false;
}

// ---------------------------------------------------------------------------
// RF heartbeat emulation
//
// Initializes heartbeat timers for all RF zones immediately after the task
// starts (staggered within the first 1–10 minutes so they do not all fire
// simultaneously), then fires periodic supervision messages at 70–90 minute
// intervals with random jitter.
// ---------------------------------------------------------------------------

void ZoneManager::init_rf_heartbeat_timers() {
  ZoneMutexGuard guard(zone_mutex_);
  for (auto &z : zones_) {
    if (z.rfnext_hb != 0) {
      // Stagger initial heartbeats across 1–10 minutes.
      z.rfnext_hb = esp_timer_get_time() + K_RF_HEARTBEAT_INITIAL_MIN_MINUTES * K_US_PER_MINUTE +
                    static_cast<int64_t>(esp_random() % K_RF_HEARTBEAT_INITIAL_JITTER_MINUTES) * K_US_PER_MINUTE;
    }
  }
}

void ZoneManager::handle_rf_heartbeats(VistaBus &bus) {
  if (external_heartbeat_mode_)
    return;

  ZoneMutexGuard guard(zone_mutex_);
  const int64_t now = esp_timer_get_time();
  for (auto &z : zones_) {
    if (z.rfnext_hb == 0 || z.rfserial == 0)
      continue;

    if (now <= z.rfnext_hb)
      continue;

    // Supervision heartbeat: supervision bit (0x04) plus current loop-fault
    // state so the panel's zone record stays consistent with actual zone state.
    const uint8_t loop_bit = z.open ? rfloop_to_mask(z.rfloop) : 0;
    const uint8_t msg = static_cast<uint8_t>(0x04 | loop_bit);
    bus.send_rf_msg(z.rfserial, msg);

    // Schedule next heartbeat: 70–90 minutes with random jitter.
    z.rfnext_hb = now + K_RF_HEARTBEAT_PERIOD_MIN_MINUTES * K_US_PER_MINUTE +
                  static_cast<int64_t>(esp_random() % K_RF_HEARTBEAT_PERIOD_JITTER_MINUTES) * K_US_PER_MINUTE;
  }
}

void ZoneManager::send_rf_heartbeat(uint8_t zone_number, bool fault, VistaBus &bus) {
  ZoneMutexGuard guard(zone_mutex_);
  Zone *z = get_zone(zone_number);
  if (z == nullptr || z->rfserial == 0 || z->rfnext_hb == 0) {
    ESP_LOGW(TAG, "send_rf_heartbeat: zone %d is not a registered RF zone", zone_number);
    return;
  }

  // Encode supervision bit (0x04) plus the loop-fault bit for the current
  // open state so the panel receives a fully-formed status byte.
  const uint8_t loop_bit = fault ? rfloop_to_mask(z->rfloop) : 0;
  const uint8_t msg = static_cast<uint8_t>(0x04 | loop_bit);
  ESP_LOGI(TAG, "send_rf_heartbeat: zone %d fault:%d serial:%" PRIu32 " msg:0x%02X", zone_number, fault, z->rfserial,
           msg);
  bus.send_rf_msg(z->rfserial, msg);

  // Reset the internal timer so it won't fire spuriously if mode is ever
  // switched back to internal.
  z->rfnext_hb = esp_timer_get_time() + K_RF_HEARTBEAT_PERIOD_MIN_MINUTES * K_US_PER_MINUTE +
                 static_cast<int64_t>(esp_random() % K_RF_HEARTBEAT_PERIOD_JITTER_MINUTES) * K_US_PER_MINUTE;
}

// ---------------------------------------------------------------------------
// Initial state broadcast
// ---------------------------------------------------------------------------

void ZoneManager::publish_initial_states() {
  for (auto &z : zones_)
    publish_zone_(&z);

  if (zone_status_sensor_ != nullptr)
    zone_status_sensor_->process("");
  previous_zone_status_ = "";
}

// ---------------------------------------------------------------------------
// Zone status string accessor (for use during initial sensor publish)
// ---------------------------------------------------------------------------

std::string ZoneManager::build_zone_status_string() const {
  ZoneMutexGuard guard(zone_mutex_);
  return build_zone_status_string_locked_();
}

// Caller must hold zone_mutex_.
std::string ZoneManager::build_zone_status_string_locked_() const {
  std::string msg;
  msg.reserve(64);
  char seg[16];

  for (const auto &z : zones_) {
    if (!z.active || !z.partition)
      continue;

    auto append_seg = [&](const char *prefix) {
      if (!msg.empty()) {
        snprintf(seg, sizeof(seg), ",%s:%d", prefix, z.zone);
      } else {
        snprintf(seg, sizeof(seg), "%s:%d", prefix, z.zone);
      }
      msg += seg;
    };

    if (z.open)
      append_seg("OP");
    if (z.alarm)
      append_seg("AL");
    if (z.bypass)
      append_seg("BY");
    if (z.check)
      append_seg("CK");
    if (z.rflowbat || z.panel_lowbat)
      append_seg("LB");
  }

  return msg;
}

}  // namespace esphome::alarm_panel
