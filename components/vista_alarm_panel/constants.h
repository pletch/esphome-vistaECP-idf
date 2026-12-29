// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

inline constexpr uint8_t K_BIT_MASK_BYTE1_BEEP = 0x07;
inline constexpr uint8_t K_BIT_MASK_BYTE1_NIGHT = 0x10;

inline constexpr uint8_t K_BIT_MASK_BYTE2_ARMED_STAY = 0x80;
inline constexpr uint8_t K_BIT_MASK_BYTE2_LOW_BAT = 0x40;
inline constexpr uint8_t K_BIT_MASK_BYTE2_ALARM_ZONE = 0x20;  // displayed zone is a fire zone in alarm
inline constexpr uint8_t K_BIT_MASK_BYTE2_READY = 0x10;
inline constexpr uint8_t K_BIT_MASK_BYTE2_UNKNOWN = 0x08;
inline constexpr uint8_t K_BIT_MASK_BYTE2_SYSTEM_FLAG = 0x04;
inline constexpr uint8_t K_BIT_MASK_BYTE2_CHECK_FLAG = 0x02;
inline constexpr uint8_t K_BIT_MASK_BYTE2_FIRE = 0x01;

inline constexpr uint8_t K_BIT_MASK_BYTE3_INSTANT = 0x80;
inline constexpr uint8_t K_BIT_MASK_BYTE3_PROGRAM = 0x40;
inline constexpr uint8_t K_BIT_MASK_BYTE3_CHIME_MODE = 0x20;
inline constexpr uint8_t K_BIT_MASK_BYTE3_BYPASS = 0x10;
inline constexpr uint8_t K_BIT_MASK_BYTE3_AC_POWER = 0x08;
inline constexpr uint8_t K_BIT_MASK_BYTE3_ARMED_AWAY = 0x04;
inline constexpr uint8_t K_BIT_MASK_BYTE3_ZONE_ALARM = 0x02;
inline constexpr uint8_t K_BIT_MASK_BYTE3_IN_ALARM = 0x01;

inline constexpr uint8_t K_F6_ACK_MESSAGE_LENGTH = 4;
inline constexpr uint8_t K_F7_MESSAGE_LENGTH = 48;
inline constexpr uint8_t K_F9_MESSAGE_LENGTH = 12;
inline constexpr uint8_t K_F9_EXT_MESSAGE_LENGTH = 8;
inline constexpr uint8_t K_RF_ZONE_MESSAGE_LENGTH = 7;
inline constexpr uint8_t K_FA_MESSAGE_LENGTH = 6;
inline constexpr uint8_t K_FA_LEGACY_MESSAGE_LENGTH = 5;
// Physical expander zone report as dispatch_ext_fa() forwards it from the
// monitor UART: address byte, 3 body bytes and checksum.  Not the same thing
// as K_FA_LEGACY_MESSAGE_LENGTH, the SE main-bus FA frame length.
inline constexpr uint8_t K_FA_EXT_ZONE_MESSAGE_LENGTH = 5;
inline constexpr uint8_t K_FB_MESSAGE_LENGTH = 5;

inline constexpr uint8_t K_RX_BUF_SIZE = 128;
inline constexpr uint16_t K_UART_RX_TX_TASK_STACK_SIZE = 4096;
inline constexpr uint16_t K_UART_MONITOR_TASK_STACK_SIZE = 3072;
inline constexpr uint8_t K_UART_DELAY = 15;

// Per-byte wait for the panel's yellow-wire echo of a device reply, read by
// VistaECP::read_panel_echo_().  Both block rx_tx_task while waiting.
//
// After a normal F9 frame the echo lands ~24 ms after the frame; 30 ms is
// the long-standing value.  After a zero-length F8/F9 frame it was logged
// at 23-31 ms, so that gets more room.  The next frame followed 100 ms or
// more later in every case seen, and when the device stays silent (as for
// "F9 93 00") the whole wait is spent, so it must stay well short of that.
inline constexpr uint8_t K_F9_ECHO_WAIT_MS = 30;
inline constexpr uint8_t K_ZERO_LEN_ECHO_WAIT_MS = 50;

// Wait for the panel's echo after an F6 poll to another device, counted
// from the end of the poll.  The echo follows the device's reply, so it
// comes later the longer the reply: measured 32-36 ms after a 9-byte
// touchscreen reply, 47-48 ms after 14 bytes and 69-73 ms after 24.  The
// old 50 ms missed every 24-byte reply's echo.  No polled touchscreen
// failed to reply in four logs, so the full wait is rarely spent.
inline constexpr uint8_t K_F6_ECHO_WAIT_MS = 100;

// Depth of the UART driver's event queue for the primary (full-duplex) port.
//
// The driver posts one UART_DATA event per received byte, and the ISR drops
// events silently once the queue is full -- the bytes still land in the ring
// buffer, but nothing tells the reader they arrived, so a frame read returns
// short and the leftovers surface later as stray single bytes.  The depth is
// therefore a budget for how long rx_tx_task may be blocked elsewhere while
// traffic continues: at 4800 baud one byte is 2.5 ms, so 48 events covers about
// 120 ms of back-to-back reception.  A single 48-byte F7 alone is 48 events.
//
// Raised from 25 (about 62 ms) after truncated F2 frames were observed
// clustering around AUI writes, where the handler can block long enough for the
// shallower queue to overflow.
inline constexpr uint8_t K_UART_EVENT_QUEUE_DEPTH = 48;

// monitor_rx_task pacing, shared by both protocol handlers.
//
// The task waits for rx_tx_task to say which poll the panel just dispatched,
// then reads that device's reply off the green wire.  The notify wait is bounded
// so the task can observe stop_requested, and so a quiet bus gives it a moment
// at which flushing orphaned bytes is provably safe: every dispatcher notifies
// only once the poll's checksum validates, so a corrupted poll leaves its reply
// buffered with no context, and one stray message offsets every read after it.
//
// Half a second is longer than the interval between polls on an active bus, so
// the timeout does not fire during normal traffic.  It fires readily on an idle
// one, where the ring is empty and the flush does nothing.
inline constexpr uint32_t K_MONITOR_SYNC_NOTIFY_WAIT_MS = 500;

// The reply follows its poll immediately and is usually buffered before this
// task is woken, so the read itself needs only a short grace period.
inline constexpr uint32_t K_MONITOR_SYNC_READ_WAIT_MS = 20;

// How many green-wire bytes the F8, F9 and FB monitor handlers may read while
// looking for the start of a reply before giving up.
//
// Every device's address mark pulse lands in the monitor's ring.  Only our
// own are flushed (see mark_pulse_()); another device's carries no
// notification, so whichever handler reads next finds it ahead of the reply.
// A device at address 16 or above marks with three bytes -- FF FF FD for
// address 25, which is where the panel sends its F8 traffic -- and lone FF
// bytes turn up beside those exchanges too.  The old limit of 2 could not
// get past that: an emulated RF reply was once read as FF FD 00 54 89 F1 3E,
// four junk bytes ahead and its last two cut off, and counted as a checksum
// failure though the bus itself was clean.
//
// Mark bytes are never a valid reply start for these handlers (FF and FD
// mask to neither 0x03 nor 0x19, and an FB reply from receiver 0 begins with
// 00), so skipping them is safe.  The cost is bounded by K_UART_DELAY per
// read, and only when the reply never comes.
inline constexpr uint8_t K_MONITOR_SYNC_MAX_SKIP = 5;

// After the LRR's one-byte answer to a zero-length F9, more bytes follow on
// the green wire -- at least four, of unknown meaning.  Unread, they sat in
// the monitor buffer until the next touchscreen reply was read from the
// wrong byte (a "length" of 236 / 172 / 108).  dispatch_ext_f9() now reads
// them: it waits this long for the first, then K_UART_DELAY between bytes.
inline constexpr int K_LRR_ZERO_LEN_TAIL_FIRST_MS = 100;
inline constexpr int K_LRR_ZERO_LEN_TAIL_MAX_BYTES = 12;

// Keypad/AUI reply reader (dispatch_ext_f6): the most leading bytes it skips
// looking for the polled address, and the longest reply length it believes.
// Real replies run 02-16 hex bytes; a "length" above this means the address
// byte it matched was a stray, so it resumes scanning instead.
inline constexpr uint8_t K_MONITOR_F6_SYNC_MAX_SKIP = 10;
inline constexpr uint8_t K_F6_REPLY_MAX_LEN = 40;

inline constexpr uint16_t K_PULSE_CYCLE_PERIOD =
    550;  // maximum period of long low pulse cycle on yellow wire in ms. sets maximum delay of rx_tx_task looping.
          // Vista-20p pulse cycle is 330 ms but older panel such as 4140XMPT2 cycle is 525 ms.

// ECP-bus baud rates.  Standard ECP framing is 4800 8E2; the 2400 rate is used
// for SE-series legacy packets and for 2400-baud FA/FB expander transmissions.
inline constexpr uint32_t K_ECP_BAUD_STANDARD = 4800;
inline constexpr uint32_t K_ECP_BAUD_LEGACY = 2400;

// Timeout between a mark_pulse and the expected F6 ACK from the panel.
inline constexpr int64_t K_PULSE_ACK_TIMEOUT_US = 1'200'000;  // 1.2 s

// Panel "baud switch" mark: panel holds the yellow wire high for ~6 ms when it
// is about to transmit at 2400 baud.  The protocol code detects the mark by
// checking that the high period falls within this window.
inline constexpr int64_t K_BAUD_SWITCH_MARK_MIN_US = 5'700;
inline constexpr int64_t K_BAUD_SWITCH_MARK_MAX_US = 6'300;

// SE write-window bounds: the keypad may transmit a character when the yellow
// wire high-time falls outside the [min,max] range (i.e. the panel has opened
// the bus for keypad input).
inline constexpr int64_t K_SE_WRITE_WINDOW_BELOW_US = 60'000;
inline constexpr int64_t K_SE_WRITE_WINDOW_ABOVE_US = 150'000;

// ===========================================================================
// Runtime tunables
// ---------------------------------------------------------------------------
// Behavioral parameters consolidated here so they can be reviewed and adjusted
// in one place.  Hardware register definitions and protocol bit layouts remain
// in their domain headers (cc1101.h, honeywell_345.h, etc.).
// ===========================================================================

// --- FreeRTOS queue depths ---------------------------------------------------
inline constexpr uint16_t K_RECEIVE_QUEUE_DEPTH = 15;     // decoded panel frames awaiting dispatch
inline constexpr uint16_t K_SEND_QUEUE_DEPTH = 8;         // outbound commands awaiting transmission
inline constexpr uint16_t K_DEVICE_MSG_QUEUE_DEPTH = 16;  // pending expander/RF responses for next F1 poll

// How long a queued expander/RF message may wait for an F1 window before
// rx_tx_task gives up on it.
//
// This is a backstop against a message that can never be delivered -- a
// misprogrammed receiver address, say -- wedging the head of the queue, since
// the queue is served head-first and one stuck entry blocks every other device.
// It is not meant to fire in normal operation: the panel offers an FB poll
// roughly once a second, so 20 s is about twenty missed opportunities.
//
// It was 5 s, and a 7.7 s bus stall was enough to lose an RF restore. Losing one
// leaves the panel holding a stale zone state until that sensor next transmits,
// which for a physical device is on its own schedule -- there is no synthetic
// heartbeat to fall back on, and there should not be: fabricating supervision
// for a real sensor would stop the panel ever noticing a dead battery.
inline constexpr int64_t K_DEVICE_MSG_MAX_WAIT_US = 20LL * 1000 * 1000;
inline constexpr uint16_t K_RF_DIRECT_QUEUE_DEPTH = 8;  // CC1101 → HA fast path

// --- FreeRTOS task stack sizes (bytes) --------------------------------------
// Publishing (and so user automations) runs on the main loop, not these tasks.
inline constexpr uint16_t K_PROCESS_RX_TASK_STACK_SIZE = 4096;  // PacketDispatcher decode
