// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

// Types of this component alone.  Those the bus code needs are in
// helper_structs.h of the honeywell-ecp-bus component.

#include "ecp_bus/helper_structs.h"

enum class SysState : uint8_t {
  OFFLINE,
  ARMED_AWAY,
  ARMED_STAY,
  BYPASS,
  AC,
  CHIME,
  BATTERY,
  CHECK,
  ARMED_NIGHT,
  DISARMED,
  TRIGGERED,
  UNAVAILABLE,
  TROUBLE,
  ALARM,
  FIRE,
  INSTANT,
  READY,
  ARMED,
  ARMING
};

struct LrrStatusFlags {
  int code{0};
  uint8_t qual{0};
  int data{0};
  uint8_t partition{0};
};

struct PanelClock {
  int64_t next_sync{2LL * 60 * 1000 * 1000};  // first sync 2 min after boot
  bool auto_sync{false};
};

struct AUIDevice {
  uint8_t address{0};
  uint8_t sequence1{0};
  uint8_t sequence2{0x6F};
};

struct AUIRequest {
  bool pending{false};
  int64_t time{0};       // when the outstanding query was issued
  int64_t last_sent{0};  // when any query was last issued; rate limiting
};

// Keys waiting for AUIManager to send them; see AUIManager::queue_keys().
struct AUIKeys {
  char keys[24]{};
  uint8_t size{0};
  int64_t time{0};  // when they were asked for
};

// AUI sign-on progress; see AUIManager::tick_sign_on_().
struct AUISignOn {
  enum class Step : uint8_t {
    IDLE,    // nothing in flight
    HOME,    // asked for the home partition
    SELECT,  // asked to select it
  };
  Step step{Step::IDLE};
  bool due{false};           // a sign-on is wanted, as soon as it may be sent
  uint8_t tries{0};          // sends of the query in flight
  char home{0};              // home partition as the panel gave it, ASCII digit
  int64_t sent{0};           // when the query in flight was last queued
  int64_t contact{0};        // when the panel was first heard, or heard again
  int64_t last_tick{0};      // gap detection
  int64_t listed{0};         // last keypad frame addressed to us
  bool heard{false};         // the panel is being heard
  bool signed_on{false};     // the last sign-on worked, and contact has held since
  bool program_mode{false};  // as of the last tick, to see it end
};

struct LightStates {
  bool away{false};
  bool stay{false};
  bool night{false};
  bool instant{false};
  bool bypass{false};
  bool ready{false};
  bool ac{false};
  bool chime{false};
  bool bat{false};
  bool alarm{false};
  bool check{false};
  bool fire{false};
  bool trouble{false};
  bool armed{false};
};

struct PartitionState {
  // Must have an initializer: add_partition() default-initializes Partition,
  // and process_status_flags() compares against this on the very first F7.
  SysState previous_system_states{SysState::UNAVAILABLE};
  // Latest decoded frame; keep separate because is_armed() reads this cache.
  LightStates previous_light_states;
  // Armed-mode values last sent to HA. Only the armed fields are meaningful.
  // An unready frame skips the armed publish but still advances
  // previous_light_states, so that cache can't detect a pending change.
  LightStates published_armed_states;
  int last_beeps{0};
  bool refresh_status{false};
  // When a keypad frame last carried the alarm flag.  The panel rotates its
  // display -- "FIRE 16", then "LOBAT 13", then back -- and only the alarm
  // message carries the flag, so the alarm light is held across the rest of
  // the rotation rather than following each frame.
  int64_t last_alarm_frame_time{0};
  // A fire alarm was shown during the current hold.  The Fire light (and
  // the triggered status) stay on with the hold, so a silenced fire alarm
  // -- "FIRE 95" with only the fire-zone bit left -- does not flicker off
  // on the other messages of the rotation.
  bool fire_held{false};
  // Keypad texts shown since the last alarm frame, used to tell when the
  // display has gone round without the alarm message -- see
  // process_status_flags().  quiet_last is the index of the latest frame's
  // text; quiet_run_* count that text's frames in a row and when the run
  // began.
  static constexpr int k_quiet_prompts = 8;
  char quiet_prompts[k_quiet_prompts][17]{};
  int quiet_prompt_count{0};
  int quiet_last{-1};
  int quiet_run_frames{0};
  int64_t quiet_run_start{0};
  // When the panel's F8 partition status frame began reporting no alarm
  // here; 0 while it reports one (or before any frame).  Guards the hold
  // against a keypad frame that lags the clear -- see process_status_flags().
  int64_t f8_clear_time{0};
};

struct Partition {
  uint8_t partition{0};
  uint8_t assigned_keypad{0};
  uint8_t keypad_sequence{0};
  PartitionState partition_state;
};
