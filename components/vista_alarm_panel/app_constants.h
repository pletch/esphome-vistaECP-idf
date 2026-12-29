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

// Checksum failures reported before this much uptime are logged but not counted.
//
// The first seconds after a reset are the least representative period the device
// ever sees: safe_mode writes its boot-counter reset to NVS, the preferences
// component flushes, the network stack connects, and the receive task joins a
// bus conversation already in progress rather than at a frame boundary.  Failures
// there are transient and self-correcting, and counting them leaves the
// diagnostic entity sitting at a non-zero value on every boot -- which is exactly
// the value someone watches to decide whether anything is wrong long-term.
//
// Long enough to cover safe_mode marking the boot good (about 30 s) and the
// preferences flush that follows it.  Suppressed failures still reach the log at
// INFO, so nothing is hidden -- only kept out of the counter.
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

// --- CC1101 receiver health watchdog ----------------------------------------
// Cadence of the health check.  Driven by elapsed time, so a steady stream of
// noise captures on GDO0 cannot hold it off.
inline constexpr uint32_t K_CC1101_HEALTH_CHECK_PERIOD_MS = 60'000;
// Restart RMT capture if no capture has completed in this long.  Background
// noise on GDO0 completes captures many times a second, so two minutes without
// one means capture has stopped, not that the air is quiet.  With the health
// check's 60 s cadence, a stall is caught 2-3 min after it starts.
inline constexpr int64_t K_CC1101_CAPTURE_STALL_US = 2LL * 60 * 1000 * 1000;
// Minimum spacing of re-inits triggered by a failed register check.
inline constexpr int64_t K_CC1101_CONFIG_REINIT_SPACING_US = 10LL * 60 * 1000 * 1000;
// ESP32-S3 lost-EOF check: with a capture armed and nothing completing, look at
// the RMT channel's RX_END flag this often, and restart capture if the DMA EOF
// has not followed it within the grace period.  See cc1101_receiver.cpp.
inline constexpr uint32_t K_CC1101_RMT_EOF_CHECK_MS = 250;
inline constexpr uint32_t K_CC1101_RMT_EOF_GRACE_MS = 20;
// Full radio_.begin() re-init if no valid packet has been decoded in this
// window.  Measured Honeywell heartbeats are about 73 min for door contacts and
// glass break and 56 min for motion, so with every sensor silent for this long,
// each has missed a heartbeat.  An installation with sensors on a longer period
// would see harmless extra re-inits, and reboots if that silence lasts 3.75 h.
inline constexpr int64_t K_CC1101_PACKET_WATCHDOG_US = 75LL * 60 * 1000 * 1000;
// Re-init early, once this many physical sensors have each gone a full
// K_CC1101_PACKET_WATCHDOG_US without being heard, with no packet from anything
// since the first of them came due.  Sensors that were already overdue before
// the last packet do not count: that packet proves the radio was working, so a
// dead sensor must not be able to trigger resets.
inline constexpr uint8_t K_CC1101_MISSED_SENSORS_TO_REINIT = 2;
// Reboot at the next watchdog expiry once this many consecutive re-inits have
// failed to bring a packet back.  Each later watchdog expiry is a full window
// after the previous re-init, so this reboots at most 3.75 h into the silence.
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
// Burst suppressor: any retransmission of the same serial within this window
// is dropped, regardless of status byte.  Catches interleaved fault/clear
// packets that some sensors emit during state transitions.
inline constexpr int64_t K_DEDUPE_BURST_WINDOW_US = 300'000;
// Long-range exact-match suppressor: same (serial, status) seen within this
// window is dropped.
inline constexpr int64_t K_DEDUPE_LONG_RANGE_WINDOW_US = 2'500'000;

// --- Direct/ECP path coherency ----------------------------------------------
// When ZoneManager::on_rf_direct() runs, ECP-path zone updates for the same
// serial are suppressed for this long so the panel's later FB echo can't
// overwrite the authoritative direct-path state.
inline constexpr int64_t K_DIRECT_SUPPRESS_US = 3'000'000LL;

// How long a panel "LOBAT nn" display keeps a zone's low-battery flag after
// the display last named it.  See ZoneManager::refresh().
inline constexpr int64_t K_PANEL_LOWBAT_HOLD_US = 120'000'000LL;

// How long the panel's own low-battery flag holds after the last frame that
// showed it.  The panel shows low battery as one message in its display
// rotation, not on every frame, so a timeout on the order of the zone TTL
// would flap.  Deliberately generous: a late clear costs little.  The hold
// does not run while any partition is armed.
inline constexpr int64_t K_PANEL_BATTERY_HOLD_US = 300'000'000LL;

// A "LOBAT nn" frame within this long of the sensor's radio reporting a
// good battery is taken as lagging, and does not set the flag again.
inline constexpr int64_t K_PANEL_LOWBAT_RADIO_GUARD_US = 10'000'000LL;

// When the display has settled on one message after an alarm, the hold
// ends once that message has filled this many frames in a row over at least
// this long.  A keypress makes the panel resend the current text, and
// stretched one rotation step to 5.7 s with two frames.  Steady displays
// repeat every ~4-10 s.
inline constexpr int K_ALARM_STEADY_MIN_FRAMES = 3;

// After the F8 partition status frame ends an alarm hold, a keypad frame
// still carrying the alarm flag within this long is taken as lagging, not
// as a new alarm.  The keypad followed F8 arming changes by ~1.1 s; no
// alarm frame followed an F8 clear within 15 s in four alarm tests.  A new
// alarm reaches F8 first, which lifts the guard.
inline constexpr int64_t K_F8_CLEAR_GUARD_US = 5'000'000LL;
inline constexpr int64_t K_ALARM_STEADY_MIN_US = 8'000'000LL;

// Minimum spacing between AUI zone-fault queries.
//
// The panel rebroadcasts a fault every second or two for as long as one is
// present.  Answering every broadcast keeps the single outgoing bus slot busy
// almost continuously, which starves the expander/RF relay that requestF1()
// needs -- and a relayed message is dropped after K_DEVICE_MSG_MAX_WAIT_US
// without an F1 window.
// The fault list does not change fast enough for the traffic to be worth it.
inline constexpr int64_t K_AUI_ZONE_QUERY_MIN_INTERVAL_US = 15LL * 1000 * 1000;

// --- AUI sign-on (see AUIManager::tick_sign_on_) -------------------------------
// Wait after the panel is first heard, or heard again, before signing on: long
// enough for a keypad frame to show whether it is in program mode.
inline constexpr int64_t K_AUI_SIGN_ON_SETTLE_US = 5LL * 1000 * 1000;

// How long each sign-on query waits for its answer.  A write leaves only when
// the panel polls our address (1.7-2.6 s measured, polls up to 3.1 s apart), so
// anything near 3 s would queue a second copy while the first was still waiting,
// wasting a try.  Also the quiet time left after any other AUI write before
// signing on.
inline constexpr int64_t K_AUI_SIGN_ON_REPLY_US = 6LL * 1000 * 1000;

// Times each sign-on query is sent before giving up.
inline constexpr uint8_t K_AUI_SIGN_ON_TRIES = 3;

// No packet for this long means contact with the panel was lost; the same 30 s
// as VistaBus's connection watchdog.
inline constexpr int64_t K_AUI_CONTACT_LOST_US = 30LL * 1000 * 1000;

// --- Keys from the AUI address (keys_from_aui) ---------------------------------
// With no keypad frame addressed to us for this long, sign on again: either the
// last sign-on failed or the panel has dropped us.  An idle panel repeats the
// frame about every 10 s.
inline constexpr int64_t K_AUI_UNLISTED_RETRY_US = 60LL * 1000 * 1000;

// Keys wait this long for a sign-on to finish, then are dropped: an arm or
// disarm must not go out long after it was asked for.  Covers the settle time
// plus a normal sign-on.
inline constexpr int64_t K_AUI_KEYS_MAX_WAIT_US = 15LL * 1000 * 1000;
inline constexpr uint8_t K_AUI_KEYS_QUEUE_DEPTH = 8;

// --- RSSI cache --------------------------------------------------------------
// Number of (serial, rssi) entries retained for use by the rf_messages text
// sensor.  8 is enough for typical home deployments without rapid eviction.
inline constexpr uint8_t K_RSSI_CACHE_SIZE = 8;
