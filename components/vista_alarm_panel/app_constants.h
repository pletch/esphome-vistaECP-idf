// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

// Constants of this component alone.  Those the bus code needs, or that describe
// the panel's frames, are in constants.h of the honeywell-ecp-bus component.

#include "ecp_bus/constants.h"

// Checksum failures and unrecognized messages this soon after boot are logged but not counted: the receive task joins
// mid-conversation and flash writes delay it.  Covers safe_mode marking the boot good (about 30 s).
inline constexpr int64_t K_CHKSUM_SETTLE_US = 60LL * 1000 * 1000;

// RF supervision heartbeat scheduling (all in microseconds).
inline constexpr int64_t K_US_PER_MINUTE = 60'000'000LL;
inline constexpr int64_t K_RF_HEARTBEAT_INITIAL_MIN_MINUTES = 1;      // earliest first heartbeat
inline constexpr int64_t K_RF_HEARTBEAT_INITIAL_JITTER_MINUTES = 10;  // added random jitter
inline constexpr int64_t K_RF_HEARTBEAT_PERIOD_MIN_MINUTES = 70;      // baseline interval
inline constexpr int64_t K_RF_HEARTBEAT_PERIOD_JITTER_MINUTES = 20;   // added random jitter

// --- FreeRTOS task stack sizes (bytes) --------------------------------------
inline constexpr uint16_t K_RF_DIRECT_TASK_STACK_SIZE = 4096;  // ZoneManager decode
inline constexpr uint16_t K_CC1101_RX_TASK_STACK_SIZE = 5120;  // RMT decode + Honeywell parser

// --- CC1101 health watchdog ---
// How often the health check runs.
inline constexpr uint32_t K_CC1101_HEALTH_CHECK_PERIOD_MS = 60'000;
// Restart RMT capture if none has completed in this long.  Background noise completes many a second, so this means
// capture has stopped, not that the air is quiet.
inline constexpr int64_t K_CC1101_CAPTURE_STALL_US = 2LL * 60 * 1000 * 1000;
// Minimum spacing of re-inits triggered by a failed register check.
inline constexpr int64_t K_CC1101_CONFIG_REINIT_SPACING_US = 10LL * 60 * 1000 * 1000;
// ESP32-S3 lost-EOF check: how often to look at the RX_END flag, and how long the DMA EOF may lag it.  See
// cc1101_receiver.cpp.
inline constexpr uint32_t K_CC1101_RMT_EOF_CHECK_MS = 250;
inline constexpr uint32_t K_CC1101_RMT_EOF_GRACE_MS = 20;
// Reset the radio if no valid packet arrived in this long.  Sensors check in every 55-75 minutes, so all of them have
// then missed one.  Sensors with a longer period would cause harmless extra resets, and a reboot after 3.75 h of
// silence.
inline constexpr int64_t K_CC1101_PACKET_WATCHDOG_US = 75LL * 60 * 1000 * 1000;
// Reset earlier once this many sensors are each overdue, with no packet from anything since the first came due.  A
// single dead sensor must not trigger resets.
inline constexpr uint8_t K_CC1101_MISSED_SENSORS_TO_REINIT = 2;
// Reboot at the next expiry after this many resets in a row without a packet: at most 3.75 h into the silence.
inline constexpr uint8_t K_CC1101_REINITS_BEFORE_REBOOT = 2;
// How often the receiver's counters are written to the log.
inline constexpr int64_t K_CC1101_STATS_PERIOD_US = 60LL * 60 * 1000 * 1000;
// How often the receiver's counters are published to Home Assistant.
inline constexpr int64_t K_CC1101_SENSOR_PERIOD_US = 60LL * 1000 * 1000;

// --- CC1101 RMT receive capture ---------------------------------------------
// Glitch filter: drop pulses shorter than this (Honeywell chips ≈ 136 µs).
inline constexpr uint32_t K_CC1101_RMT_SIGNAL_MIN_NS = 3'000;
// End-of-frame: terminate capture after this much idle (inter-burst gap ≥ 30 ms).
inline constexpr uint32_t K_CC1101_RMT_SIGNAL_MAX_NS = 2'000'000;
// RMT capture buffer size (symbols).  Larger on chips with DMA-capable RMT.
#ifdef SOC_RMT_SUPPORT_DMA
inline constexpr size_t K_CC1101_RMT_SYMBOLS = 512;
#else
inline constexpr size_t K_CC1101_RMT_SYMBOLS = 128;
#endif

// --- CC1101 / RF de-duplication ---------------------------------------------
// Ring buffer of recently seen (serial, status) packets.
inline constexpr uint8_t K_DEDUPE_HISTORY_SIZE = 16;
// Drop repeats of a serial within this window whatever their status: some sensors mix fault and clear packets in one
// burst.
inline constexpr int64_t K_DEDUPE_BURST_WINDOW_US = 300'000;
// Long-range exact-match suppressor: same (serial, status) seen within this
// window is dropped.
inline constexpr int64_t K_DEDUPE_LONG_RANGE_WINDOW_US = 2'500'000;

// After a direct report, ignore the panel's echo for that zone for this long, so that older state cannot overwrite
// it.
inline constexpr int64_t K_DIRECT_SUPPRESS_US = 3'000'000LL;

// The same for the AUI fault list, which can answer a query sent up to 6 s earlier.
inline constexpr int64_t K_DIRECT_SUPPRESS_LIST_US = 10'000'000LL;

// How long a panel "LOBAT nn" display keeps a zone's low-battery flag after
// the display last named it.  See ZoneManager::refresh().
inline constexpr int64_t K_PANEL_LOWBAT_HOLD_US = 120'000'000LL;

// How long the panel's low-battery flag holds after the last frame showing it.  The display shows it as one message
// in its rotation, so a short timeout would flap.  Does not run while armed.
inline constexpr int64_t K_PANEL_BATTERY_HOLD_US = 300'000'000LL;

// A "LOBAT nn" frame within this long of the sensor's radio reporting a
// good battery is taken as lagging, and does not set the flag again.
inline constexpr int64_t K_PANEL_LOWBAT_RADIO_GUARD_US = 10'000'000LL;

// An alarm hold ends when one message fills this many frames in a row over at least this long.  Both are needed: a
// keypress makes the panel resend the current text.  Steady displays repeat every 4-10 s.
inline constexpr int K_ALARM_STEADY_MIN_FRAMES = 3;

// After the F8 partition status ends an alarm hold, a keypad frame still carrying the alarm flag within this long is
// taken as lagging.  The keypad followed F8 by about 1.1 s; a new alarm reaches F8 first and lifts the guard.
inline constexpr int64_t K_F8_CLEAR_GUARD_US = 5'000'000LL;
inline constexpr int64_t K_ALARM_STEADY_MIN_US = 8'000'000LL;

// Shortest time between AUI zone-fault queries.  The panel repeats its fault broadcast every second or two, and
// answering each would keep the outgoing slot busy and starve the expander and RF messages.
inline constexpr int64_t K_AUI_ZONE_QUERY_MIN_INTERVAL_US = 15LL * 1000 * 1000;

// --- AUI sign-on (see AUIManager::tick_sign_on_) ---
// Wait after first hearing the panel: long enough for a keypad frame to show whether it is in program mode.
inline constexpr int64_t K_AUI_SIGN_ON_SETTLE_US = 5LL * 1000 * 1000;

// Wait for each sign-on answer, and quiet time after any other AUI write.  A write leaves only when the panel polls
// our address, up to 3.1 s apart, so a shorter wait would queue a second copy.
inline constexpr int64_t K_AUI_SIGN_ON_REPLY_US = 6LL * 1000 * 1000;

// Times each sign-on query is sent before giving up.
inline constexpr uint8_t K_AUI_SIGN_ON_TRIES = 3;

// No packet for this long means contact with the panel was lost; the same 30 s
// as VistaBus's connection watchdog.
inline constexpr int64_t K_AUI_CONTACT_LOST_US = 30LL * 1000 * 1000;

// --- Keys from the AUI address (keys_from_aui) ---
// Sign on again after this long with no keypad frame addressed to us.  An idle panel repeats it about every 10 s.
inline constexpr int64_t K_AUI_UNLISTED_RETRY_US = 60LL * 1000 * 1000;

// Drop keys that have waited this long for a sign-on: an arm or disarm must not go out late.
inline constexpr int64_t K_AUI_KEYS_MAX_WAIT_US = 15LL * 1000 * 1000;
inline constexpr uint8_t K_AUI_KEYS_QUEUE_DEPTH = 8;

// Signal levels kept for the rf_messages sensor.
inline constexpr uint8_t K_RSSI_CACHE_SIZE = 8;
