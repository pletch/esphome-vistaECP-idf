// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "partition_manager.h"
#include "sensor_interfaces.h"
#include "panel_text.h"
#include "translation.h"
#include "app_constants.h"
#include <cstring>
#include <string>

namespace esphome::alarm_panel {
static constexpr const char *TAG = "vista-partition";

// --- Setup ---

void PartitionManager::add_partition(uint8_t partition_id, uint8_t keypad_addr) {
  Partition p;
  p.partition = partition_id;
  p.assigned_keypad = keypad_addr;
  p.keypad_sequence = (keypad_addr & 0x0F) | 0x10;
  partitions_.push_back(p);
}

void PartitionManager::initialize_sensor_vectors() {
  // Must be called after all add_partition() calls, before any registration.
  for (size_t i = 0; i < partitions_.size(); i++) {
    text_sensors_.push_back(TextSensors{});
    status_sensors_.push_back(StatusSensors{});
  }
}

int PartitionManager::index_for_partition_(uint8_t partition_id) const {
  for (size_t i = 0; i < partitions_.size(); i++) {
    if (partitions_[i].partition == partition_id)
      return static_cast<int>(i);
  }
  return -1;
}

// --- Sensor registration ---

void PartitionManager::register_text_sensor(VistaEcpTextSensor *sensor, uint8_t partition_number, const char *type) {
  // Resolve to the vector index rather than assuming partition_number - 1.
  const int found = index_for_partition_(partition_number);
  if (found < 0) {
    ESP_LOGE(TAG, "No partition %d configured. Aborting %s registration.", partition_number, type);
    return;
  }

  const size_t idx = static_cast<size_t>(found);

  if (strcmp(type, "SYSTEM_STATUS") == 0) {
    text_sensors_[idx].system_status = sensor;
  } else if (strcmp(type, "LINE1") == 0) {
    text_sensors_[idx].line1 = sensor;
  } else if (strcmp(type, "LINE2") == 0) {
    text_sensors_[idx].line2 = sensor;
  } else if (strcmp(type, "BEEPS") == 0) {
    text_sensors_[idx].beeps = sensor;
  } else {
    ESP_LOGW(TAG, "Unknown text sensor type '%s' for partition %d.", type, partition_number);
  }

  ESP_LOGI(TAG, "Registered text sensor '%s' for partition %d.", type, partition_number);
}

void PartitionManager::register_status_sensor(VistaEcpBinarySensor *sensor, uint8_t partition_number,
                                              const char *type) {
  const int found = index_for_partition_(partition_number);
  if (found < 0) {
    ESP_LOGE(TAG, "No partition %d configured. Aborting %s registration.", partition_number, type);
    return;
  }

  const size_t idx = static_cast<size_t>(found);

  if (strcmp(type, "READY") == 0) {
    status_sensors_[idx].rdy = sensor;
  } else if (strcmp(type, "TROUBLE") == 0) {
    status_sensors_[idx].trbl = sensor;
  } else if (strcmp(type, "BYPASS") == 0) {
    status_sensors_[idx].byp = sensor;
  } else if (strcmp(type, "ARMED_AWAY") == 0) {
    status_sensors_[idx].arma = sensor;
  } else if (strcmp(type, "ARMED_STAY") == 0) {
    status_sensors_[idx].arms = sensor;
  } else if (strcmp(type, "ARMED_INSTANT") == 0) {
    status_sensors_[idx].armi = sensor;
  } else if (strcmp(type, "ARMED_NIGHT") == 0) {
    status_sensors_[idx].armn = sensor;
  } else if (strcmp(type, "ARMED") == 0) {
    status_sensors_[idx].arm = sensor;
  } else if (strcmp(type, "CHIME") == 0) {
    status_sensors_[idx].chm = sensor;
  } else if (strcmp(type, "ALARM") == 0) {
    status_sensors_[idx].alm = sensor;
  } else if (strcmp(type, "FIRE") == 0) {
    status_sensors_[idx].fire = sensor;
  } else {
    ESP_LOGW(TAG, "Unknown status sensor type '%s' for partition %d.", type, partition_number);
  }

  ESP_LOGI(TAG, "Registered status sensor '%s' for partition %d.", type, partition_number);
}

// --- Initial state broadcast ---

void PartitionManager::publish_initial_states() {
  const LightStates zero{};
  for (size_t kpi = 0; kpi < partitions_.size(); kpi++) {
    publish_system_state_(kpi, SysState::UNAVAILABLE);
    publish_light_states_(kpi, zero, zero, partitions_[kpi].partition_state.published_armed_states,
                          /*force=*/true, /*include_armed_states=*/true);
    if (text_sensors_[kpi].beeps != nullptr)
      text_sensors_[kpi].beeps->process("0");
  }

  if (ac_sensor_ != nullptr)
    ac_sensor_->process(false);
  if (bat_sensor_ != nullptr)
    bat_sensor_->process(false);
}

// --- Sequence tracking ---

void PartitionManager::on_keypad_ack(uint8_t raw_f6_addr_byte) {
  // The raw F6 address byte encodes the keypad in the lower nibble.
  const uint8_t kp_addr = (raw_f6_addr_byte & 0x0F) | 0x10;
  for (auto &p : partitions_) {
    if (kp_addr == p.assigned_keypad) {
      p.keypad_sequence += 0x40;
      break;
    }
  }
}

bool PartitionManager::get_partition_info(int partition_id, uint8_t &keypad_addr, uint8_t &sequence) const {
  for (const auto &p : partitions_) {
    if (p.partition == static_cast<uint8_t>(partition_id)) {
      keypad_addr = p.assigned_keypad;
      sequence = p.keypad_sequence;
      return true;
    }
  }
  return false;
}

bool PartitionManager::is_armed(int partition_id) const {
  for (const auto &p : partitions_) {
    if (p.partition == static_cast<uint8_t>(partition_id))
      return p.partition_state.previous_light_states.armed;
  }
  return false;
}

// --- Updates from the panel ---

void PartitionManager::on_partition_status(uint8_t partition, bool alarm, ZoneManager &zones, int64_t ttl) {
  for (size_t kpi = 0; kpi < partitions_.size(); kpi++) {
    Partition &part = partitions_[kpi];
    if (part.partition != partition)
      continue;
    PartitionState &ps = part.partition_state;
    const int64_t now = esp_timer_get_time();
    if (alarm) {
      ps.f8_clear_time = 0;
      continue;
    }
    if (ps.f8_clear_time == 0)
      ps.f8_clear_time = now;
    if (ps.last_alarm_frame_time == 0)
      continue;  // no hold to end

    // The panel has reset the alarm.  End the hold now rather than at the next keypad frame, up to one rotation step
    // (4.5 s seen) later.
    ESP_LOGI(TAG, "Partition %d: alarm cleared (panel partition status reports no alarm).", part.partition);
    ps.last_alarm_frame_time = 0;
    ps.quiet_prompt_count = 0;
    ps.quiet_last = -1;
    ps.fire_held = false;
    LightStates cur = ps.previous_light_states;
    if (!cur.alarm && !cur.fire)
      continue;
    cur.alarm = false;
    cur.fire = false;
    zones.refresh(part.partition, cur, ttl);
    publish_light_states_(kpi, cur, ps.previous_light_states, ps.published_armed_states, false, false);
    ps.previous_light_states = cur;
  }
}

// Another partition's frames say nothing about the one being programmed, so
// only a frame that shares a keypad with the program-mode one ends it.
void PartitionManager::watch_program_mode_(const StatusFlags &flags) {
  if (flags.program_mode) {
    for (int i = 0; i < 4; i++)
      program_mode_keypads_[i] = static_cast<uint8_t>(flags.keypad[i]);
    last_program_mode_ = true;
    return;
  }
  for (int i = 0; i < 4; i++) {
    if ((program_mode_keypads_[i] & static_cast<uint8_t>(flags.keypad[i])) != 0)
      last_program_mode_ = false;
  }
}

int PartitionManager::process_status_flags(const StatusFlags &flags, ZoneManager &zones, int64_t ttl) {
  if (watch_all_program_mode_)
    watch_program_mode_(flags);

  if (flags.partition == 0) {
    ESP_LOGW(TAG, "No keypad associated with received partition. Skipping.");
    return -1;
  }

  // Locate the partition index.
  size_t kpi = 0;
  bool found = false;
  for (size_t i = 0; i < partitions_.size(); i++) {
    if (partitions_[i].partition == flags.partition) {
      kpi = i;
      found = true;
      break;
    }
  }
  if (!found) {
    ESP_LOGW(TAG, "Received flags for unknown partition %d.", flags.partition);
    return -1;
  }

  Partition &part = partitions_[kpi];

  // --- Periodic force-refresh ---
  const int64_t now = esp_timer_get_time();
  bool force_refresh = false;
  if (now - last_force_refresh_ > 300LL * 1000 * 1000) {
    force_refresh = true;
    last_force_refresh_ = now;
  }

  // Cache program_mode for in_program_mode() accessor used by the
  // receive task to suppress AUI writes during panel programming.
  if (!watch_all_program_mode_)
    last_program_mode_ = flags.program_mode;

  // --- Display lines and beeps ---
  update_display_lines_(kpi, flags);

  if (part.partition_state.last_beeps != flags.beeps && text_sensors_[kpi].beeps != nullptr) {
    char buf[4];
    snprintf(buf, sizeof(buf), "%u", flags.beeps);
    text_sensors_[kpi].beeps->process(buf);
  }
  part.partition_state.last_beeps = flags.beeps;

  // Zone events go through ZoneManager's methods, which take its lock; never write through a Zone*.  A number above
  // 255 has no zone slot and becomes 0, which matches none.
  const uint8_t zone_no = (flags.zone >= 1 && flags.zone <= 255) ? static_cast<uint8_t>(flags.zone) : 0;

  // "FIRE nn" is an alarm on that zone, not a fault: the display repeats it until the alarm is silenced, long after
  // the detector has cleared.
  const bool zone_fire = flags.fire_zone && !flags.system_flag;

  // Check status
  if (flags.check) {
    zones.set_zone_check(zone_no, true);
    // Assign partition to zone if not yet known.
    zones.assign_partition(zone_no, part.partition);
    // Every time, not only on the change, so that the zone does not expire meanwhile.
    zones.touch_zone_time(zone_no);
  }

  // "ALARM nn" marks the zone as in alarm ("A" in its text); refresh() clears it with the alarm light.  It does not
  // open the zone, which may have restored long before the alarm is reset.
  if ((flags.alarm || zone_fire) && !flags.check && !flags.program_mode) {
    zones.set_zone_alarm(zone_no, true);
    zones.assign_partition(zone_no, part.partition);
  }

  // Fault status (only when no complicating flags are active)
  const bool armed = flags.instant || flags.armed_away || flags.armed_stay || flags.night;
  if (flags.low_battery && !flags.system_flag && !flags.program_mode) {
    // "LOBAT nn" names a transmitter with a low battery, not a fault.  Noted while armed or in alarm too, since the
    // panel keeps showing it then.
    zones.note_panel_lowbat(zone_no);
    zones.assign_partition(zone_no, part.partition);
  } else if (!flags.system_flag && !flags.check && !flags.bypass && !flags.alarm && !zone_fire && !flags.program_mode &&
             !armed) {
    // ZoneManager decides whether the display may open the zone; see ZoneSource.
    zones.report_display_fault(zone_no);
  }

  // Bypass status
  if (!flags.system_flag && !flags.check && flags.bypass && !flags.alarm && !zone_fire && !armed) {
    zones.set_zone_bypass(zone_no, true);
    zones.touch_zone_time(zone_no);
  }

  // Program-mode frames leave the AC bit clear with the power on (VISTA-20P
  // rev 10, December 2026 capture), so keep the last known AC state.
  if (!flags.program_mode)
    current_ac_state_ = flags.ac_power;

  // --- Derive current light and system states ---
  LightStates current = decode_light_states_(flags);

  // Hold the alarm light while the display rotates: with a fire alarm and a low battery pending, only every other
  // frame carries the alarm flag.  The hold ends on the first of:
  //   - the F8 partition status reporting no alarm; see on_partition_status()
  //   - the display going round without the alarm, see below
  //   - the TTL since the last alarm frame
  PartitionState &ps = part.partition_state;
  if (current.alarm && ps.last_alarm_frame_time == 0 && ps.f8_clear_time != 0 &&
      now - ps.f8_clear_time < K_F8_CLEAR_GUARD_US) {
    // The F8 frame has just reported the partition clear; this keypad
    // frame lags it.  A new alarm would have reached F8 first.
    current.alarm = false;
    current.fire = false;
  } else if (current.alarm) {
    ps.last_alarm_frame_time = now;
    ps.quiet_prompt_count = 0;
    ps.quiet_last = -1;
    ps.fire_held = ps.fire_held || current.fire;
  } else if (ps.last_alarm_frame_time != 0) {
    const char *reason = nullptr;
    if (now - ps.last_alarm_frame_time >= ttl) {
      reason = "TTL";
    } else {
      // The display has gone round without the alarm when a text comes back after a different one, or when one text
      // has filled K_ALARM_STEADY_MIN_FRAMES frames over K_ALARM_STEADY_MIN_US.  Time alone is not enough: a keypress
      // makes the panel resend the current text.
      int i = 0;
      for (; i < ps.quiet_prompt_count; i++) {
        if (strncmp(ps.quiet_prompts[i], flags.prompt1, 16) == 0)
          break;
      }
      if (i == ps.quiet_prompt_count && ps.quiet_prompt_count < PartitionState::k_quiet_prompts) {
        strncpy(ps.quiet_prompts[i], flags.prompt1, 16);
        ps.quiet_prompts[i][16] = '\0';
        ps.quiet_prompt_count++;
        ps.quiet_last = -1;  // a new text starts a new run below
      }
      if (i < ps.quiet_prompt_count) {
        if (i == ps.quiet_last) {
          ps.quiet_run_frames++;
          if (ps.quiet_run_frames >= K_ALARM_STEADY_MIN_FRAMES && now - ps.quiet_run_start >= K_ALARM_STEADY_MIN_US)
            reason = "keypad display settled without it";
        } else {
          if (ps.quiet_last != -1)
            reason = "keypad rotation completed without it";
          ps.quiet_last = i;
          ps.quiet_run_frames = 1;
          ps.quiet_run_start = now;
        }
      }
    }
    if (reason != nullptr) {
      ESP_LOGI(TAG, "Partition %d: alarm cleared (%s).", part.partition, reason);
      ps.last_alarm_frame_time = 0;
      ps.quiet_prompt_count = 0;
      ps.quiet_last = -1;
      ps.fire_held = false;
    } else {
      current.alarm = true;
      current.fire = current.fire || ps.fire_held;
    }
  }
  const SysState sys = decode_system_state_(flags, current);

  // Refresh zone sensors (clears stale open/bypass/alarm states)
  zones.refresh(part.partition, current, ttl);

  // The low-battery hold does not run while any partition is armed: it starts over at disarm.
  bool any_armed = current.armed;
  for (const auto &p : partitions_)
    any_armed = any_armed || p.partition_state.previous_light_states.armed;
  if ((flags.low_battery && (flags.system_flag || flags.check)) || (current_bat_state_ && any_armed)) {
    current_bat_state_ = true;
    bat_seen_time_ = now;
  } else if (current_bat_state_ && (now - bat_seen_time_) > K_PANEL_BATTERY_HOLD_US) {
    ESP_LOGI(TAG, "Panel low battery not shown for %lld s; clearing.",
             static_cast<long long>(K_PANEL_BATTERY_HOLD_US / 1'000'000LL));
    current_bat_state_ = false;
  }

  // --- Publish system state if changed ---
  if (flags.system_flag || current.ready || current.armed) {
    if (sys != part.partition_state.previous_system_states)
      publish_system_state_(kpi, sys);
    part.partition_state.previous_system_states = sys;
    part.partition_state.refresh_status = false;
  }

  // --- Publish light-state binary sensors ---
  const LightStates &prev = part.partition_state.previous_light_states;
  publish_light_states_(kpi, current, prev, part.partition_state.published_armed_states, force_refresh,
                        flags.system_flag || current.ready || current.armed);

  part.partition_state.previous_light_states = current;

  return static_cast<int>(kpi);
}

// --- Private helpers ---

LightStates PartitionManager::decode_light_states_(const StatusFlags &flags) const {
  LightStates s;

  // Only AC and battery carry over from the last frame.
  s.ac = current_ac_state_;
  s.ready = flags.ready;
  s.chime = flags.chime;
  s.bypass = flags.bypass;
  s.check = flags.check;
  s.instant = flags.instant;
  s.alarm = flags.alarm || flags.in_alarm;
  // The fire bit goes off when the alarm is silenced, but the panel still shows "FIRE nn" until it is cleared, so the
  // fire-zone bit counts too.
  s.fire = flags.fire || (flags.fire_zone && !flags.system_flag);

  if (flags.armed_away || flags.armed_stay) {
    s.armed = true;
    if (flags.night) {
      s.night = true;
      s.stay = true;
    } else if (flags.armed_away) {
      s.away = true;
    } else {
      s.stay = true;
    }
  }

  // Low battery is not carried by every frame, so use the held value (see
  // process_status_flags()) so publish_light_states compares consistently.
  s.bat = current_bat_state_;

  // Trouble is a derived flag: no AC, low battery, or device check.
  s.trouble = !s.ac || s.bat || s.check;

  return s;
}

SysState PartitionManager::decode_system_state_(const StatusFlags &flags, const LightStates &lights) const {
  // lights.fire covers a silenced fire alarm, which the panel shows as Ready.  A silenced burglary alarm is neither
  // Ready nor armed, so its status stays until it is cleared.
  if (flags.fire || flags.in_alarm || lights.fire)
    return SysState::TRIGGERED;

  if (lights.armed) {
    if (lights.night)
      return SysState::ARMED_NIGHT;
    if (lights.away)
      return SysState::ARMED_AWAY;
    return SysState::ARMED_STAY;
  }

  if (flags.ready)
    return SysState::DISARMED;

  return SysState::UNAVAILABLE;
}

void PartitionManager::publish_system_state_(size_t kpi, SysState state) {
  // kpi is already the vector index — see index_for_partition().
  if (kpi >= text_sensors_.size())
    return;

  VistaEcpTextSensor *sensor = text_sensors_[kpi].system_status;
  if (sensor == nullptr)
    return;

  switch (state) {
    case SysState::TRIGGERED:
      sensor->process(STATUS_TRIGGERED);
      break;
    case SysState::ARMED_AWAY:
      sensor->process(STATUS_ARMED);
      break;
    case SysState::ARMED_NIGHT:
      sensor->process(STATUS_NIGHT);
      break;
    case SysState::ARMED_STAY:
      sensor->process(STATUS_STAY);
      break;
    case SysState::DISARMED:
      sensor->process(STATUS_OFF);
      break;
    default:
      sensor->process(STATUS_NOT_READY);
      break;
  }
}

// Macro-like helper to reduce the sensor-publish repetition.
// Only fires when the value changed OR a force-refresh was requested.
#define PUBLISH_BIN(sensor_ptr, cur_val, prev_val, force) \
  do { \
    if (((cur_val) != (prev_val) || (force)) && (sensor_ptr) != nullptr) \
      (sensor_ptr)->process(cur_val); \
  } while (0)

void PartitionManager::publish_light_states_(size_t kpi, const LightStates &cur, const LightStates &prev,
                                             LightStates &published_armed, bool force, bool include_armed_states) {
  if (kpi >= status_sensors_.size())
    return;
  StatusSensors &ss = status_sensors_[kpi];

  PUBLISH_BIN(ss.fire, cur.fire, prev.fire, force);
  PUBLISH_BIN(ss.alm, cur.alarm, prev.alarm, force);
  PUBLISH_BIN(ss.trbl, cur.trouble, prev.trouble, force);
  PUBLISH_BIN(ss.chm, cur.chime, prev.chime, force);
  PUBLISH_BIN(ss.byp, cur.bypass, prev.bypass, force);
  PUBLISH_BIN(ss.rdy, cur.ready, prev.ready, force);

  // Armed-state sensors only update when we have system_flag or a state
  // change, and compare against what was last published, not last decoded.
  if (include_armed_states) {
    PUBLISH_BIN(ss.arma, cur.away, published_armed.away, force);
    PUBLISH_BIN(ss.arms, cur.stay, published_armed.stay, force);
    PUBLISH_BIN(ss.armn, cur.night, published_armed.night, force);
    PUBLISH_BIN(ss.armi, cur.instant, published_armed.instant, force);
    PUBLISH_BIN(ss.arm, cur.armed, published_armed.armed, force);
    published_armed = cur;
  }

  // Bug fix from original: ac_sensor fires on AC change, not bat change.
  if ((cur.ac != prev.ac || force) && ac_sensor_ != nullptr)
    ac_sensor_->process(cur.ac);

  PUBLISH_BIN(bat_sensor_, cur.bat, prev.bat, force);
}

#undef PUBLISH_BIN

void PartitionManager::update_display_lines_(size_t kpi, const StatusFlags &flags) {
  // Bounds-check the partition sensor index before use.
  if (kpi >= text_sensors_.size())
    return;

  const uint8_t pos = flags.promptPos;
  std::string p1 = flags.prompt1;
  std::string p2 = flags.prompt2;

  // Insert cursor bracket at the cursor position reported by the panel.
  if (pos > 0) {
    char buf[10];
    std::string sub1, sub2;

    if (pos > 15) {
      // Cursor is on line 2
      const uint8_t line2_pos = pos - 16;
      if (line2_pos < p2.size()) {
        sub1 = p2.substr(0, line2_pos);
        if (line2_pos + 1 < p2.size())
          sub2 = p2.substr(line2_pos + 1);
        snprintf(buf, sizeof(buf), "[%c]", p2[line2_pos]);
        p2 = sub1 + std::string(buf) + sub2;
      }
    } else {
      // Cursor is on line 1
      if (pos < p1.size()) {
        sub1 = p1.substr(0, pos);
        if (pos + 1 < p1.size())
          sub2 = p1.substr(pos + 1);
        snprintf(buf, sizeof(buf), "[%c]", p1[pos]);
        p1 = sub1 + std::string(buf) + sub2;
      }
    }
  }

  if (text_sensors_[kpi].line1 != nullptr)
    text_sensors_[kpi].line1->process_if_changed(p1);
  if (text_sensors_[kpi].line2 != nullptr)
    text_sensors_[kpi].line2->process_if_changed(p2);
}

}  // namespace esphome::alarm_panel
