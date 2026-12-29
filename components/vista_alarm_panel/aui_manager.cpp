// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "esphome/core/defines.h"
#include "aui_manager.h"
#include <cstring>
#include <cstdio>
#include <cstdlib>  // abs()

namespace esphome::alarm_panel {
static constexpr const char *TAG = "vista-aui";

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void AUIManager::set_device_address(uint8_t addr) {
  // sequence1 encodes the address in the lower 5 bits with bit 5 set,
  device_.address = addr;
  device_.sequence1 = 0x20 | addr;
  sign_on_.due = addr != 0;
}

void AUIManager::set_auto_sync(bool enabled) { clock_.auto_sync = enabled; }

void AUIManager::enable_keys(uint8_t partition) {
  keys_partition_ = partition;
  if (keys_queue_ == nullptr)
    keys_queue_ = xQueueCreate(K_AUI_KEYS_QUEUE_DEPTH, sizeof(AUIKeys));
}

// ---------------------------------------------------------------------------
// Internal sequence helper
//
// sequence2 cycles through 0x68–0x6F, wrapping from 0x6F back to 0x68.
// ---------------------------------------------------------------------------

void AUIManager::advance_sequence2_() {
  device_.sequence2 = (device_.sequence2 == 0x6F) ? 0x68 : device_.sequence2 + 1;
}

// ---------------------------------------------------------------------------
// Tick — called each iteration of the processReceiveQueue task loop
//
// Handles three time-driven responsibilities, and sends queued keys:
//   1. Sign-on; see tick_sign_on_().  All other writes wait until it is over.
//   2. Request timeout: if a zone-fault query has not been answered within
//      6 seconds, mark it as no longer pending so a new one can be issued.
//   3. Periodic clock sync: if auto_sync is enabled and the next-sync time
//      has been reached, request the panel time.
//
// in_program_mode — prevents AUI requests during panel programming.
// rtc             — used to determine whether to set rather than just check
//                   the panel clock; may be nullptr if time is not configured.
// ---------------------------------------------------------------------------

void AUIManager::tick(VistaBus &bus, bool in_program_mode, time::RealTimeClock *rtc) {
  const int64_t now = esp_timer_get_time();

  // Expire a pending zone-fault request after 6 seconds with no response.
  if (request_.pending && (now - request_.time > 6LL * 1000 * 1000)) {
    ESP_LOGW(TAG, "Zone fault request timed out with no response.");
    request_.pending = false;
  }

  tick_sign_on_(bus, in_program_mode, now);
  send_queued_keys_(bus, now);
  if (signing_on_())
    return;  // both clock jobs below stay due

  // A time set requested by the set_panel_time service.
  if (time_sync_requested_.exchange(false))
    set_panel_time_(bus, in_program_mode, rtc);

  // Periodic panel clock synchronization.
  if (clock_.auto_sync && now > clock_.next_sync) {
    request_panel_time_(bus, in_program_mode);
    // Advance next sync by 6 hours regardless of whether the request
    // succeeded — avoids a tight retry loop if the panel is busy.
    clock_.next_sync += static_cast<int64_t>(6) * 60 * 60 * 1000 * 1000;
  }
}

// ---------------------------------------------------------------------------
// Sign-on
//
// A 6270 sends two queries whenever it starts, and repeats the second when
// program mode ends:
//
//   k 0D "CC"    -> FE "1"   this address's home partition
//   k 0E "EC=1"  -> FE       select it; the answer carries no data
//
// Until then the panel answers an AUI address's queries but leaves it out of
// the partition's keypads: its bit is missing from the F7 address mask, and
// keys sent from it are acknowledged and ignored (VISTA-20P 10.23, December
// 2026).
//
// Sent once the panel is first heard, after lost contact (it may have
// restarted) and when program mode ends; never during program mode.
//
// With keys_from_aui the partition's display depends on it too, so it is also
// sent again when no keypad frame has been addressed to us for
// K_AUI_UNLISTED_RETRY_US, whether it failed or the panel dropped us.
//
// The low three bits of a reply's payload[7] repeat those of the query's
// sequence2 (2703 of 2705 replies in the captures), which is how a late
// answer to some older query is told from ours.
// ---------------------------------------------------------------------------

void AUIManager::tick_sign_on_(VistaBus &bus, bool in_program_mode, int64_t now) {
  if (device_.address == 0)
    return;

  // Lost contact shows as a gap between ticks: the receive task blocks until
  // a packet arrives, so it seldom gets to see connected() go false.
  const bool gap = sign_on_.last_tick != 0 && now - sign_on_.last_tick > K_AUI_CONTACT_LOST_US;
  sign_on_.last_tick = now;
  if (gap || !bus.connected())
    sign_on_.heard = sign_on_.signed_on = false;
  if (!bus.connected())
    return;
  if (!sign_on_.heard) {
    sign_on_.heard = true;
    sign_on_.contact = now;
    sign_on_.step = AUISignOn::Step::IDLE;
    sign_on_.due = true;
  }

  const bool program_mode_ended = sign_on_.program_mode && !in_program_mode;
  sign_on_.program_mode = in_program_mode;
  if (in_program_mode) {
    // Drop a sign-on in flight; it starts over when program mode ends.
    sign_on_.step = AUISignOn::Step::IDLE;
    return;
  }
  if (program_mode_ended)
    sign_on_.due = true;

  if (sign_on_.step != AUISignOn::Step::IDLE) {
    if (now - sign_on_.sent < K_AUI_SIGN_ON_REPLY_US)
      return;
    if (sign_on_.tries < K_AUI_SIGN_ON_TRIES) {
      send_sign_on_(bus);
      return;
    }
    ESP_LOGW(TAG, "AUI sign-on at address %d: no usable answer to the %s query after %d tries.", device_.address,
             sign_on_.step == AUISignOn::Step::HOME ? "home partition" : "select partition", K_AUI_SIGN_ON_TRIES);
    fail_sign_on_();
    return;
  }

  if (keys_enabled() && !sign_on_.due && now - sign_on_.listed > K_AUI_UNLISTED_RETRY_US &&
      now - sign_on_.sent > K_AUI_UNLISTED_RETRY_US) {
    if (sign_on_.signed_on)
      ESP_LOGW(TAG, "The panel no longer sends keypad frames to AUI address %d; signing on again.", device_.address);
    sign_on_.signed_on = false;
    sign_on_.due = true;
  }

  // Start only with nothing else of ours outstanding.
  if (!sign_on_.due || now - sign_on_.contact < K_AUI_SIGN_ON_SETTLE_US || request_.pending ||
      (last_write_ != 0 && now - last_write_ < K_AUI_SIGN_ON_REPLY_US))
    return;
  sign_on_.due = false;
  sign_on_.step = AUISignOn::Step::HOME;
  sign_on_.tries = 0;
  send_sign_on_(bus);
}

void AUIManager::fail_sign_on_() {
  sign_on_.step = AUISignOn::Step::IDLE;
  sign_on_.signed_on = false;
  if (keys_enabled())
    ESP_LOGE(TAG, "Not signed on: partition %d has no display and cannot take commands. Trying again in %d s.",
             keys_partition_, static_cast<int>(K_AUI_UNLISTED_RETRY_US / 1000000));
}

void AUIManager::send_sign_on_(VistaBus &bus) {
  advance_sequence2_();
  const char seq = static_cast<char>(device_.sequence2);
  if (sign_on_.step == AUISignOn::Step::HOME) {
    const char bytes[6] = {0, seq, 0x6B, 0x0D, 0x43, 0x43};
    bus.writedirect(bytes, sizeof(bytes), device_.address, device_.sequence1);
  } else {
    const char bytes[8] = {0, seq, 0x6B, 0x0E, 0x45, 0x43, static_cast<char>(0xF5), sign_on_.home};
    bus.writedirect(bytes, sizeof(bytes), device_.address, device_.sequence1);
  }
  device_.sequence1 += 0x40;
  sign_on_.tries++;
  sign_on_.sent = esp_timer_get_time();
  ESP_LOGD(TAG, "AUI sign-on: %s query sent (try %d).",
           sign_on_.step == AUISignOn::Step::HOME ? "home partition" : "select partition", sign_on_.tries);
}

void AUIManager::on_sign_on_reply_(uint8_t reply_seq, uint8_t sum, const char *f2data, uint8_t data_len,
                                   VistaBus &bus) {
  if ((reply_seq & 0x07) != (device_.sequence2 & 0x07))
    return;  // a late answer to an older query

  if (sum == 0 && data_len > 0 && static_cast<uint8_t>(f2data[0]) == 0xFD) {
    ESP_LOGW(TAG, "AUI sign-on at address %d: the panel answered the %s query with error \"%s\".", device_.address,
             sign_on_.step == AUISignOn::Step::HOME ? "home partition" : "select partition", &f2data[1]);
    fail_sign_on_();
    return;
  }

  // Any other answer is left for the timeout, which asks again.
  if (sign_on_.step == AUISignOn::Step::HOME) {
    if (sum == 1 && data_len == 1 && f2data[0] >= '1' && f2data[0] <= '8') {
      if (keys_enabled() && f2data[0] != '0' + keys_partition_) {
        // Going on would send one partition's commands to another.
        ESP_LOGE(TAG,
                 "AUI address %d has home partition %c, but keys_from_aui is for partition %d (default_partition).",
                 device_.address, f2data[0], keys_partition_);
        fail_sign_on_();
        return;
      }
      sign_on_.home = f2data[0];
      sign_on_.step = AUISignOn::Step::SELECT;
      sign_on_.tries = 0;
      send_sign_on_(bus);
    }
  } else if (sum == 1 && data_len == 0) {
    ESP_LOGI(TAG, "AUI signed on at address %d, partition %c.", device_.address, sign_on_.home);
    sign_on_.step = AUISignOn::Step::IDLE;
    sign_on_.signed_on = true;
  }
}

// ---------------------------------------------------------------------------
// Keys from the AUI address
//
// Queries go out with bit 5 of the first byte set, keys with it clear; the top
// two bits are one counter for both (6270 captures: keys 05/45/85/C5, queries
// 25/65/A5/E5).  Commands arrive on the main loop, so they are queued here for
// the receive task, the counter's only user.
//
// The panel acknowledges keys from an address that is not signed on and then
// ignores them, so keys wait for the sign-on rather than vanish.  Program mode
// does not hold them back: they may be what ends it.
// ---------------------------------------------------------------------------

bool AUIManager::queue_keys(const char *keys, int size, VistaBus &bus) {
  AUIKeys k;
  if (keys_queue_ == nullptr || size < 1 || size > static_cast<int>(sizeof(k.keys)))
    return false;
  memcpy(k.keys, keys, size);
  k.size = static_cast<uint8_t>(size);
  k.time = esp_timer_get_time();
  if (xQueueSend(keys_queue_, &k, 0) != pdPASS)
    return false;
  bus.wake_receiver();  // an idle panel can be silent for seconds
  return true;
}

void AUIManager::send_queued_keys_(VistaBus &bus, int64_t now) {
  AUIKeys k;
  while (keys_queue_ != nullptr && xQueuePeek(keys_queue_, &k, 0) == pdPASS) {
    if (now - k.time > K_AUI_KEYS_MAX_WAIT_US) {
      ESP_LOGE(TAG, "Dropped %d key(s) for partition %d: not signed on at AUI address %d.", k.size, keys_partition_,
               device_.address);
    } else {
      if (!sign_on_.signed_on || signing_on_())
        return;
      if (!bus.write(k.keys, k.size, device_.address, device_.sequence1 & ~0x20))
        return;  // send queue full; try again on the next tick
      device_.sequence1 += 0x40;
    }
    xQueueReceive(keys_queue_, &k, 0);
  }
}

// ---------------------------------------------------------------------------
// F2 packet handler — called by PacketDispatcher
//
// The F2 (AUI) packet carries several sub-message types differentiated by
// a type-sum value decoded from the packet header.  This method handles the
// two sub-types relevant to AUIManager:
//
//   sum == 20 — Panel time response.  Compare with RTC; if drift > 60 s and
//               auto_sync is enabled, push the corrected time to the panel.
//   sum == 23 — Faulted zone list response.
//   sum ==  4 — All-zones-clear response (also clears the pending flag).
//
// Other sub-types (1, 2, 21, 22) are logged under DEBUG_LOG but otherwise
// ignored by AUIManager — they are informational only.
//
// payload — full raw F2 payload as received from VistaBus::read_packet()
// size    — number of valid bytes in payload
// zones   — ZoneManager to update when a zone-fault list is decoded
// rtc     — RealTimeClock used for panel-time comparison; may be nullptr
// ---------------------------------------------------------------------------

void AUIManager::on_f2_packet_(const char *payload, int size, ZoneManager &zones, time::RealTimeClock *rtc,
                               VistaBus &bus) {
  // payload[1], [7] and [8] are read below before any other length
  // check, so reject short frames up front.
  //
  // Silent by design: dispatchF6() tags every poll of primary keypad
  // addresses 1/2/5/6 as source 0xF2 with size 2, and those arrive
  // several times a second.  They are not AUI packets and never were —
  // previously they fell through the sub-type tests below by reading
  // zeros out of the caller's memset buffer.  Logging here would spam.
  if (size < 9)
    return;

  // Only handle the 0x5x sub-type (data response packets).
  if ((payload[7] & 0xF0) != 0x50) {
    // 0x6x is the panel's zone-fault broadcast: notification that the
    // fault list has changed.  It carries no fault data itself -- the
    // list comes back only in response to a query -- so issue one and
    // let the reply arrive as a later F2 (sum 23 for a fault list,
    // sum 4 for all-clear, both handled at the bottom of this
    // function).
    //
    // This is the only caller of get_zone_faults().  Without it the
    // AUI zone path is inert and hardwired zone state falls back to
    // F7, which reports one faulted zone at a time -- fast full-list
    // closure status is the reason aui_addr exists at all.  The wiring
    // was lost when this handling moved out of the monolith into the
    // manager classes: the detection below survived, the call did not.
    //
    // payload[22] distinguishes all-clear (0x01) from fault (0x06) or alarm (0x04),
    // and the two are answered differently.
    //
    // 0x01 needs no query: "every zone is clear" is the complete
    // answer, so apply it directly rather than spending a bus write
    // asking the panel to repeat itself.  0xFE is the all-clear marker
    // process_zone_faults() already documents.
    //
    // 0x06 and 0x04 carry no list, so the list has to be asked for.
    // get_zone_faults() self-throttles on request_.pending -- cleared
    // by a response, or by tick() after 6 s -- so a burst of fault
    // broadcasts still produces one query.
    constexpr int k_broadcast_type_index = 22;
    if ((payload[7] & 0xF0) == 0x60 && static_cast<uint8_t>(payload[8]) == 0x63 &&
        static_cast<uint8_t>(payload[1]) == 0x16 && size > k_broadcast_type_index) {
      const uint8_t kind = static_cast<uint8_t>(payload[k_broadcast_type_index]);
      if (kind == 0x01) {
        // Honored whatever else is configured -- with no AUI address of
        // our own, and while the panel pushes zone status -- because it
        // costs no bus write and is the panel's own word that nothing is
        // faulted.  It is also what corrects a missed record 03: a
        // dropped "zone cleared" frame would otherwise leave the zone
        // held open by the keep-alive below until the next push.  (Zones
        // with a direct radio path are left to it, as for any list.)
        ESP_LOGD(TAG, "AUI zone-fault broadcast: all zones clear.");
        const char all_clear[2] = {static_cast<char>(0xFE), '\0'};
        process_zone_faults_(all_clear, zones);
        // Any query still outstanding is moot now.
        request_.pending = false;
        memset(push_mask_, 0, sizeof(push_mask_));
      } else if (status_push_seen_) {
        // Pushed status is the fault source now, and it arrives only on a
        // change.  ZoneManager::refresh() expires an open zone after the
        // TTL unless something re-reports it -- the role the 15 s query
        // played -- so the panel's own repeating fault broadcast (every
        // ~10 s while anything is faulted) re-reports the pushed faults.
        zones.touch_zones_in_mask(push_mask_);
      } else {
        // 0x06 is a plain fault; 0x04 came with "ALARM 08 FLOOD" and
        // lasted the whole alarm.  Querying only on 0x06 left the flood
        // zone unreported for the alarm's duration, while the panel's
        // touchscreens, which asked, were told "8" every time.  Anything
        // other than all-clear means some zone is not clear, so ask.
        // The query self-throttles, so an unexpected kind costs at most
        // one query per K_AUI_ZONE_QUERY_MIN_INTERVAL_US.
        if (device_.address != 0) {
          ESP_LOGD(TAG, "AUI zone-fault broadcast: kind 0x%02X; querying list.", kind);
          get_zone_faults_(bus);
        }
      }
    }
    return;
  }

  // Everything below is a reply, matched to us by target address.  With
  // no AUI address there are none of ours -- and an unrecognized target
  // decodes to 0, which would match -- so stop here.  The broadcast
  // above is still handled without one.
  if (device_.address == 0)
    return;

  // --- Decode the packet header to get type-sum and data length ---

  uint8_t n = 8;
  uint8_t sum = 0;
  uint8_t data_len = 0;

  // Walk the header bytes (0xFE, 0xEC, 0xF5 are header-type markers).
  // Each one contributes (0xFF - byte) to the type-sum.
  while (n < static_cast<uint8_t>(payload[1] + 1) &&
         (static_cast<uint8_t>(payload[n]) == 0xFE || static_cast<uint8_t>(payload[n]) == 0xEC ||
          static_cast<uint8_t>(payload[n]) == 0xF5)) {
    sum += static_cast<uint8_t>(0xFF - payload[n]);
    n++;
  }

  // Data length depends on whether the last header byte was 0xEC.
  if (static_cast<uint8_t>(payload[n - 1]) == 0xEC) {
    data_len = payload[1] - sum + 11;
  } else {
    data_len = payload[1] - sum - 7;
  }

  // A zero-length data section is not malformed and must not short-
  // circuit the sum dispatch below.  The panel answers a clock set with
  // a 0x5x response carrying only its header byte (sum 1, nothing to
  // do), but the zone-fault all-clear arrives the same shape -- four
  // 0xFE markers, sum 4, no list -- and that one has to reach
  // process_zone_faults() to clear the zones and retire the pending
  // request.  An empty list decodes to all-zero masks, which is exactly
  // the all-clear.  Warning here instead is what left a query pending
  // until tick() timed it out six seconds later.
  if (data_len > 40 || (size - static_cast<int>(data_len) - 1) < 0) {
    ESP_LOGW(TAG, "F2 packet has invalid data_len=%d (size=%d); ignoring.", data_len, size);
    return;
  }

  // Decode target address from payload[2].
  uint8_t target = 0;
  switch (static_cast<uint8_t>(payload[2])) {
    case 0x40:
      target = 6;
      break;
    case 0x20:
      target = 5;
      break;
    case 0x04:
      target = 2;
      break;
    case 0x02:
      target = 1;
      break;
    default:
      break;
  }

  // Copy the data section into a fixed-size null-terminated buffer,
  // replacing embedded nulls with spaces so string functions are safe.
  char f2data[41];
  memset(f2data, '\0', sizeof(f2data));
  memcpy(f2data, &payload[size - data_len - 1], data_len);

  if (f2data[0] > 0x19 && f2data[0] < 0x80) {
    for (uint8_t i = 1; i < data_len; i++) {
      if (f2data[i] == 0)
        f2data[i] = 0x20;
    }
  }

#ifdef DEBUG_LOG
  log_f2_type(sum, target, f2data, data_len);
#endif

  // --- Dispatch by type-sum ---

  // Sign-on answers have sum 1, or 0 for an error, so nothing below takes
  // them for a clock or zone answer.
  if (sign_on_.step != AUISignOn::Step::IDLE && target == device_.address)
    on_sign_on_reply_(static_cast<uint8_t>(payload[7]), sum, f2data, data_len, bus);

  // Panel time response — compare with RTC and optionally correct.
  if (sum == 20 && target == device_.address)
    handle_panel_time_response_(f2data, data_len, rtc, bus);

  // Zone fault list or all-clear — update ZoneManager and clear pending.
  //
  // Only replies addressed to us.  Sum 23 (FE FE FE FE EC) is not unique
  // to the fault list: the panel answers a touchscreen's event-log
  // request with the same header, carrying text such as
  // "P1 12/10 09:17PM R441 U000".  Parsed as a zone list, every log
  // entry drove a different set of zones open and closed the rest.
  //
  // Once the panel pushes zone status, a reply to a query sent before the
  // switch is dropped: the AUI list keeps an alarmed zone listed until the
  // alarm is reset, so it would reopen a zone the push had already closed.
  if ((sum == 23 || sum == 4) && target == device_.address) {
    if (!status_push_seen_)
      process_zone_faults_(f2data, zones);
    request_.pending = false;
  }
}

// ---------------------------------------------------------------------------
// Pushed zone status (F8 record 03)
// ---------------------------------------------------------------------------

// The panel keeps a status table for Remote Interactive Services (RIS,
// i.e. Total Connect) on ECP address 25 -- answered by the cellular/IP
// communicator when one is fitted -- and sends it record by record over F8
// on every change.  Whether a VISTA-20P sends it depends on its revision:
// below 9.12 there is no RIS; on 9.12 and 9.18 the second entry of data
// field *91 switches it (2 on, 0 off -- confirmed to stop F8 on 9.18);
// from revision 10 it is always on, whatever *91 holds.  It depends on
// neither an AUI nor an active Total Connect subscription: on a rev 10
// panel with no subscription it kept arriving with every AUI disabled in
// *189, and upstream logs show it with nothing at address 25
// acknowledging it.  Record 03 is the zone
// fault map, confirmed for zones 8 (hardwired), 9, 12 and 13.
//
// Why it replaces the AUI query rather than joining it:
//
//   - It is the physical state.  In an alarm the AUI list keeps the zone
//     until the alarm is reset at the keypad; record 03 cleared zone 8
//     the moment the flood sensor restored, 14 s earlier.  Fed both, a
//     late AUI reply would reopen a zone the push had just closed.
//   - It costs no bus writes.  The query holds the one outgoing slot for
//     a whole poll cycle, which is what starves the RF relay.
//   - It is faster: no broadcast, query and poll round trip.
//
// It needs a device at address 25 to answer the panel, so it is absent on
// systems without one; there the AUI query carries on as before.
void AUIManager::on_zone_status_push(const uint8_t *bitmap, int nbytes, ZoneManager &zones) {
  uint32_t mask[4] = {0, 0, 0, 0};
  for (int n = 0; n < nbytes; n++) {
    for (int b = 0; b < 8; b++) {
      const int z = 8 * n + b + 1;
      if (z > 128)
        break;
      if ((bitmap[n] >> b) & 0x01u)
        mask[(z - 1) / 32] |= (1u << ((z - 1) % 32));
    }
  }

  if (!status_push_seen_) {
    ESP_LOGI(TAG, "Panel is pushing zone status (F8 record 03); AUI zone-fault queries disabled.");
    status_push_seen_ = true;
    request_.pending = false;
    // A physical fault source now exists, so F7 alarms go back to being
    // only alarms.
    zones.set_alarm_counts_as_open(false);
    zones.set_faults_pushed(true);
  }

  memcpy(push_mask_, mask, sizeof(push_mask_));
  apply_zone_fault_masks_(mask, zones);
}

// ---------------------------------------------------------------------------
// Private — AUI bus writes
// ---------------------------------------------------------------------------

void AUIManager::request_panel_time_(VistaBus &bus, bool in_program_mode) {
  if (in_program_mode || device_.address == 0)
    return;

  ESP_LOGD(TAG, "Requesting panel time...");

  char bytes[6] = {0, 0, 0x05, 0x02, 0x43, 0x43};
  advance_sequence2_();
  bytes[1] = static_cast<char>(device_.sequence2);

  bus.writedirect(bytes, 6, device_.address, device_.sequence1);
  device_.sequence1 += 0x40;
  last_write_ = esp_timer_get_time();
}

void AUIManager::set_panel_time_(VistaBus &bus, bool in_program_mode, time::RealTimeClock *rtc) {
  if (in_program_mode || device_.address == 0)
    return;
  if (signing_on_()) {
    // A clock answer that arrived after a sign-on fell due: tick() sends
    // the correction once that is over.
    time_sync_requested_.store(true);
    return;
  }
  if (rtc == nullptr) {
    ESP_LOGW(TAG, "No time source configured (time_id); cannot set panel time.");
    return;
  }

  const ESPTime t = rtc->now();
  if (!t.is_valid()) {
    ESP_LOGW(TAG, "RTC time is not valid; cannot set panel time.");
    return;
  }

  ESP_LOGD(TAG, "Setting panel time...");

  // Fixed AUI time-set command preamble; bytes[8..20] are filled below.
  char bytes[22] = {0, 0, 0x05, 0x02, 0x45, 0x43, 0xF5, 0xEC, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  advance_sequence2_();
  bytes[1] = static_cast<char>(device_.sequence2);

  // Format: YYMMDDHHmmssW  (13 ASCII chars + null = 14 bytes from bytes[8]).
  // day_of_week is 1-based in ESPTime; the panel expects 0-based.
  snprintf(&bytes[8], 14, "%02d%02d%02d%02d%02d%02d%d", t.year % 100, t.month % 100, t.day_of_month % 100, t.hour % 100,
           t.minute % 100, t.second % 100, (t.day_of_week + 9) % 10);

  bus.writedirect(bytes, 21, device_.address, device_.sequence1);
  device_.sequence1 += 0x40;
  last_write_ = esp_timer_get_time();
}

void AUIManager::get_zone_faults_(VistaBus &bus) {
  // The panel repeats its fault broadcast, so a query skipped for the
  // sign-on is asked again soon after it.
  if (device_.address == 0 || request_.pending || signing_on_())
    return;

  // Yield to the expander/RF relay.  requestF1() and writedirect()
  // share a single outgoing slot, and this query holds it for a whole
  // poll cycle -- 1.7 to 2.6 s measured, waiting for the panel to poll
  // our AUI address.  A queued RF message is dropped after
  // K_DEVICE_MSG_MAX_WAIT_US (20 s) without an F1 window, so a run of
  // back-to-back queries can still cost one.
  //
  // Losing one matters far more than this query does.  The panel has no
  // receiver of its own for a CC1101 sensor; the relay is the only way
  // it ever learns that zone restored.  Drop the restore and the panel
  // holds the fault indefinitely, which then keeps the fault broadcast
  // running, which triggers more queries -- a loop that does not
  // recover on its own.  This query is only ever informational, and
  // apply_zone_fault_masks() already discards its answer for every zone
  // that has a direct path.
  if (bus.device_msg_pending()) {
    ESP_LOGD(TAG, "Zone fault query deferred; device message pending.");
    return;
  }

  // Backstop against the same contention when the queue happens to be
  // momentarily empty.  The panel rebroadcasts a fault every second or
  // two for as long as one is present, and answering every one of them
  // keeps the outgoing slot permanently busy for no benefit -- the
  // fault list does not change that fast.
  const int64_t now = esp_timer_get_time();
  if (request_.last_sent != 0 && (now - request_.last_sent) < K_AUI_ZONE_QUERY_MIN_INTERVAL_US)
    return;

  char bytes[22] = {0,    0,    0x62, 0x31, 0x45, 0x49, 0xF5, 0x31, 0xFB, 0x45, 0x4A,
                    0xF5, 0x32, 0xFB, 0x45, 0x43, 0xF5, 0x31, 0xFB, 0x43, 0x6C};
  advance_sequence2_();
  bytes[1] = static_cast<char>(device_.sequence2);

  bus.writedirect(bytes, 21, device_.address, device_.sequence1);
  device_.sequence1 += 0x40;

  request_.pending = true;
  request_.time = esp_timer_get_time();
  request_.last_sent = request_.time;
  last_write_ = request_.time;
  ESP_LOGD(TAG, "Zone fault query sent.");
}

// ---------------------------------------------------------------------------
// Private — panel time response handler
// ---------------------------------------------------------------------------

void AUIManager::handle_panel_time_response_(const char *f2data, uint8_t data_len, time::RealTimeClock *rtc,
                                             VistaBus &bus) {
  if (rtc == nullptr || data_len < 12)
    return;

  ESPTime rtc_time = rtc->now();
  if (!rtc_time.is_valid())
    return;

  // Decode the panel's BCD-encoded time string: YYMMDDHHmmss
  ESPTime panel_time{};
  panel_time.year = 2000 + 10 * (f2data[0] - '0') + (f2data[1] - '0');
  panel_time.month = 10 * (f2data[2] - '0') + (f2data[3] - '0');
  panel_time.day_of_month = 10 * (f2data[4] - '0') + (f2data[5] - '0');
  panel_time.hour = 10 * (f2data[6] - '0') + (f2data[7] - '0');
  panel_time.minute = 10 * (f2data[8] - '0') + (f2data[9] - '0');
  panel_time.second = 10 * (f2data[10] - '0') + (f2data[11] - '0');
  panel_time.recalc_timestamp_local();

  // ESPTime::timestamp is 64-bit; truncating the difference to int32_t
  // could wrap if the panel reports a wildly wrong year.
  const int64_t delta = llabs(static_cast<int64_t>(rtc_time.timestamp) - static_cast<int64_t>(panel_time.timestamp));

#ifdef DEBUG_LOG
  char s[32];
  panel_time.strftime(s, sizeof(s), "%Y-%m-%d %H:%M:%S");
  ESP_LOGD(TAG, "Panel time: %s", s);
  rtc_time.strftime(s, sizeof(s), "%Y-%m-%d %H:%M:%S");
  ESP_LOGD(TAG, "RTC time:   %s", s);
  ESP_LOGD(TAG, "Drift: %lld s", static_cast<long long>(delta));
#endif

  if (clock_.auto_sync && delta > 60) {
    ESP_LOGI(TAG, "Panel clock drift %lld s — will correct.", static_cast<long long>(delta));
    set_panel_time_(bus, false, rtc);
  }
}

// ---------------------------------------------------------------------------
// Private — zone fault list parser
//
// Parses a space-separated string of zone numbers and optional ranges
// (e.g. "3 7 12-15 22") into bitmasks covering zones 1–128, then updates
// each registered zone's open state via ZoneManager.
// ---------------------------------------------------------------------------

void AUIManager::process_zone_faults_(const char *list, ZoneManager &zones) {
  uint32_t mask[4] = {0, 0, 0, 0};  // masks for zones 1-32, 33-64, 65-96, 97-128

  // 0xFE as the first byte signals "no data" / all zones clear.
  if (static_cast<uint8_t>(list[0]) == 0xFE) {
    apply_zone_fault_masks_(mask, zones);
    return;
  }

  // Numbers are read whole, whatever their digit count: zones above 99
  // arrive as three digits, and splitting into fixed digit pairs turned
  // "104" into zones 10 and 4.  Values are capped while accumulating so
  // a long digit run cannot overflow; anything past 128 is rejected below.
  constexpr int k_num_cap = 1000;
  auto set_zone = [&mask](int z) {
    if (z >= 1 && z <= 128) {
      mask[(z - 1) / 32] |= (1u << ((z - 1) % 32));
    } else {
      ESP_LOGW(TAG, "Zone %d out of supported range (1–128); skipped.", z);
    }
  };

  int cur = -1;          // number being read, -1 when none
  int range_start = -1;  // left side of an "a-b" range, -1 when none

  // Walk one past the end so the terminating null commits the last token.
  for (const char *p = list;; p++) {
    const char c = *p;

    if (c >= '0' && c <= '9') {
      cur = (cur < 0 ? 0 : cur) * 10 + (c - '0');
      if (cur > k_num_cap)
        cur = k_num_cap;
    } else if (c == '-') {
      range_start = cur;
      cur = -1;
    } else {
      // Space, terminator or any other byte ends the token.
      if (cur >= 0) {
        if (range_start >= 0) {
          // Clamp to the supported span so a bad range cannot loop long.
          const int lo = range_start < 1 ? 1 : range_start;
          const int hi = cur > 128 ? 128 : cur;
          if (range_start < 1 || cur > 128)
            ESP_LOGW(TAG, "Zone range %d-%d exceeds 1–128; clamped.", range_start, cur);
          for (int z = lo; z <= hi; z++)
            set_zone(z);
        } else {
          set_zone(cur);
        }
      }
      cur = -1;
      range_start = -1;
      if (c == '\0')
        break;
    }
  }

  apply_zone_fault_masks_(mask, zones);
}

// Applies the four 32-bit zone bitmasks to ZoneManager, updating the open
// state of each registered zone.  A bit set means the zone is faulted/open.
void AUIManager::apply_zone_fault_masks_(const uint32_t mask[4], ZoneManager &zones) {
  // Zones are numbered 1-based; mask[0] covers zones 1-32, etc.
  // ZoneManager::apply_fault_mask() walks the registered zones once under a
  // single lock: faulted zones are opened and have their time refreshed,
  // the rest closed.
  //
  // Zones driven by a direct path -- a CC1101 sensor, or an emulated
  // zone fed from Home Assistant -- are never driven from here.
  //
  // The fault list is stale by construction.  The panel broadcasts
  // roughly 0.9 s after the event, the query then waits for an F6
  // poll of our address (measured at 1.7-1.9 s, and the poll interval
  // itself is 2.6-3.1 s), and the reply follows ~0.1 s later.  So the
  // answer describes the bus as it was some 2.7 s ago, and longer if
  // the query just missed a slot.  The direct path already published
  // the truth within milliseconds.
  //
  // The display path does hold a 3 s suppression window against exactly
  // this, but 2.7 s of unavoidable latency inside a 3 s guard is not a
  // margin worth relying on -- and once a zone has a direct path there is
  // nothing the AUI answer can contribute even when it happens to agree.
  // Skipping outright is both safer and cheaper than racing.
  zones.apply_fault_mask(mask);

  // Keep the combined Zone Status sensor in step with the per-zone ones;
  // otherwise it lags until the next F7 refresh (about 3 s in testing).
  zones.publish_zone_status();
}

// ---------------------------------------------------------------------------
// Private — debug logging
// ---------------------------------------------------------------------------

#ifdef DEBUG_LOG
void AUIManager::log_f2_type(uint8_t sum, uint8_t target, const char *f2data, uint8_t data_len) const {
  const char *type_str = nullptr;
  char unknown_buf[16];

  switch (sum) {
    case 1:
      type_str = "Partition";
      break;
    case 2:
    case 3:
      // A bare number: a count or the configuration counter (which
      // program mode raises), depending on the query; the dispatcher's
      // AUI decode names it.  The panel puts two FE markers before most
      // of them and three before the event-log count ("k EI=0;EJ=14;Ca",
      // December 2026 capture: FE FE FE "100").
      type_str = "Count";
      break;
    case 4:
      type_str = "All-Zones-Clear";
      break;
    case 20:
      type_str = "Panel-Time";
      break;
    case 21:
      type_str = "Panel-Info";
      break;
    case 22:
      type_str = "Device/Zone-Info";
      break;
    case 23:
      type_str = "Faulted-Zone(s)";
      break;
    default:
      snprintf(unknown_buf, sizeof(unknown_buf), "Unknown(%d)", sum);
      type_str = unknown_buf;
      break;
  }

  // Event-log entries share the fault list's header ("P1 12/11 ...");
  // the dispatcher's AUI decode logs those.
  if (sum == 23 && f2data[0] == 'P' && f2data[1] >= '0' && f2data[1] <= '9' && f2data[2] == ' ')
    return;
  // The code check's answer has the panel time's header (FE EC) but is
  // "000 1" or "???", not a 12-digit time; the dispatcher's AUI decode
  // names it from the query.
  if (sum == 20) {
    uint8_t digits = 0;
    while (digits < data_len && f2data[digits] >= '0' && f2data[digits] <= '9')
      digits++;
    if (digits < 12)
      return;
  }
  if (f2data[0] > 0x19 && f2data[0] < 0x80)
    ESP_LOGI(TAG, "AUI target:%d  type:%s  data:%s", target, type_str, f2data);
  else if (sum == 4)
    ESP_LOGI(TAG, "AUI target:%d  type:%s", target, type_str);
}
#endif

// ---------------------------------------------------------------------------
// Bus-aware F2 entry point — the only entry point PacketDispatcher uses.
// ---------------------------------------------------------------------------

void AUIManager::on_f2_packet_with_bus(const char *payload, int size, ZoneManager &zones, time::RealTimeClock *rtc,
                                       VistaBus &bus) {
  on_f2_packet_(payload, size, zones, rtc, bus);
}

}  // namespace esphome::alarm_panel
