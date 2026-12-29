// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf.
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "esphome/core/defines.h"
#ifdef CC1101_RECEIVER

#include "cc1101_receiver.h"
#include "app_constants.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "soc/rmt_struct.h"
#endif

#include <algorithm>
#include <cinttypes>

// Set in the RMT done notification so a capture with no symbols cannot be
// mistaken for a notification timeout, which also returns 0.  Taking one for
// the other would leave rx_task waiting on a capture that has already finished.
static constexpr uint32_t K_RMT_DONE_FLAG = 1UL << 31;

// ESP32-S3 lost-EOF workaround.  In DMA mode the IDF driver (seen on 5.5.6)
// leaves RMT interrupts off and learns a capture has finished only from the
// GDMA EOF.  On hardware, the RMT occasionally ends a frame (RX_END) while also
// flagging a memory owner error, and the EOF never arrives: the driver waits
// forever and reception stops with nothing logged.  rx_task watches RX_END
// itself and restarts the channel when no EOF follows.  The DMA-capable RX
// channel is always channel 7 on the S3, so its flags are at fixed bits.
#define CC1101_RMT_EOF_CHECK (CONFIG_IDF_TARGET_ESP32S3 && SOC_RMT_SUPPORT_DMA)

#if CC1101_RMT_EOF_CHECK
// Channel 7 bits in RMT_INT_RAW/CLR.
static constexpr uint32_t K_RMT_CH7_RX_END = 1UL << 19;
static constexpr uint32_t K_RMT_CH7_ERR = 1UL << 23;
static constexpr uint32_t K_RMT_CH7_RX_THR = 1UL << 27;
static constexpr uint32_t K_RMT_CH7_DMA_FAIL = 1UL << 29;
static constexpr uint32_t K_RMT_CH7_RX_FLAGS = K_RMT_CH7_RX_END | K_RMT_CH7_ERR | K_RMT_CH7_RX_THR | K_RMT_CH7_DMA_FAIL;
#endif

CC1101Receiver::CC1101Receiver(VistaBus &bus, int mosi, int miso, int sck, int csn, int gdo0,
                               spi_host_device_t spi_host)
    : bus_(bus), radio_(mosi, miso, sck, csn, gdo0, spi_host) {}

void CC1101Receiver::log_config() const {
  ESP_LOGCONFIG(TAG, "    MOSI: %d  MISO: %d  SCK: %d  CSN: %d  GDO0: %d", radio_.mosi_pin(), radio_.miso_pin(),
                radio_.sck_pin(), radio_.csn_pin(), radio_.gdo0_pin());
  ESP_LOGCONFIG(TAG, "    RSSI threshold: %d dBm", rssi_threshold_);
}

bool CC1101Receiver::begin() {
  if (!radio_.begin()) {
    ESP_LOGE(TAG, "CC1101 hardware init failed — receiver task not started");
    return false;
  }

  // Initialize RMT RX Channel to capture demodulated pulses from GDO0.
  // Buffer size and DMA flag are selected at compile time via K_CC1101_RMT_SYMBOLS.
  rmt_rx_channel_config_t rx_chan_config = {.gpio_num = static_cast<gpio_num_t>(radio_.gdo0_pin()),
                                            .clk_src = RMT_CLK_SRC_DEFAULT,
                                            .resolution_hz = 1000000,  // 1 µs resolution
                                            .mem_block_symbols = K_CC1101_RMT_SYMBOLS,
                                            .intr_priority = 3,
#ifdef SOC_RMT_SUPPORT_DMA
                                            .flags = {.invert_in = false, .with_dma = true}
#else
                                            .flags = {.invert_in = false, .with_dma = false}
#endif
  };
  // RMT init must degrade gracefully: the CC1101 is an optional peripheral, so a
  // failure here must not abort the firmware and take down wired-zone monitoring
  // and ECP panel comms.  Return false (like the radio_.begin() path above) and
  // let setup() simply skip the RF direct task; the panel keeps running.
  esp_err_t err = rmt_new_rx_channel(&rx_chan_config, &rmt_rx_chan_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "rmt_new_rx_channel failed: %s — RF receiver disabled", esp_err_to_name(err));
    return false;
  }

  rmt_rx_event_callbacks_t cbs = {
      .on_recv_done = [](rmt_channel_handle_t, const rmt_rx_done_event_data_t *edata, void *user_data) {
        auto *self = static_cast<CC1101Receiver *>(user_data);
        if (self->task_handle_ != nullptr) {
          // Pass symbol count as notification value
          xTaskNotifyIndexedFromISR(self->task_handle_, 0, edata->num_symbols | K_RMT_DONE_FLAG, eSetValueWithOverwrite,
                                    NULL);
        }
        return false;
      }};
  err = rmt_rx_register_event_callbacks(rmt_rx_chan_, &cbs, this);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "rmt_rx_register_event_callbacks failed: %s — RF receiver disabled", esp_err_to_name(err));
    rmt_del_channel(rmt_rx_chan_);
    rmt_rx_chan_ = nullptr;
    return false;
  }
  err = rmt_enable(rmt_rx_chan_);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "rmt_enable failed: %s — RF receiver disabled", esp_err_to_name(err));
    rmt_del_channel(rmt_rx_chan_);
    rmt_rx_chan_ = nullptr;
    return false;
  }

  xTaskCreate(rx_task, "cc1101_rx", K_CC1101_RX_TASK_STACK_SIZE, static_cast<void *>(this), 5, &task_handle_);

  ESP_LOGI(TAG, "CC1101 Direct-Mode RMT receiver task started");
  return true;
}

void CC1101Receiver::rx_task(void *param) {
  auto *self = static_cast<CC1101Receiver *>(param);

  // The receive buffer must live in internal SRAM — required for DMA-mode chips and
  // safe on all others (internal SRAM is always DMA-capable).  Stack allocation is
  // not used because rmt_receive() rejects non-DMA-capable addresses on DMA channels.
  const size_t symbols_size_bytes = K_CC1101_RMT_SYMBOLS * sizeof(rmt_symbol_word_t);
  rmt_symbol_word_t *symbols =
      static_cast<rmt_symbol_word_t *>(heap_caps_malloc(symbols_size_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  if (symbols == nullptr) {
    ESP_LOGE(TAG, "Failed to allocate RMT DMA buffer. Task exiting.");
    vTaskDelete(NULL);
    return;
  }

  rmt_receive_config_t recv_config = {
      .signal_range_min_ns = K_CC1101_RMT_SIGNAL_MIN_NS,
      .signal_range_max_ns = K_CC1101_RMT_SIGNAL_MAX_NS,
  };

  // Start the watchdog clocks now, not from boot (which would be unfair if the
  // rx_task starts late).
  const int64_t start_us = esp_timer_get_time();
  self->last_packet_us_ = start_us;
  self->last_capture_us_ = start_us;
  self->last_stats_us_ = start_us;
  for (auto &sensor : self->watched_sensors_)
    sensor.last_heard_s = static_cast<uint32_t>(start_us / 1000000);

  const int64_t health_period_us = static_cast<int64_t>(K_CC1101_HEALTH_CHECK_PERIOD_MS) * 1000;
  int64_t next_health_us = start_us + health_period_us;

  while (1) {
    const int64_t loop_us = esp_timer_get_time();
    // Checked on every pass, not only when the wait below times out: noise on
    // GDO0 can complete captures faster than any timeout would expire.
    if (loop_us >= next_health_us) {
      self->check_health(loop_us);
      next_health_us = loop_us + health_period_us;
    }

    const int64_t tail_due_us = self->flush_burst_tails_(loop_us);

    if (!self->receive_armed_) {
#if CC1101_RMT_EOF_CHECK
      // The driver never clears these raw flags in DMA mode, so clear them
      // here: any RX_END seen later then belongs to this capture.
      RMT.int_clr.val = K_RMT_CH7_RX_FLAGS;
#endif
      // Start RMT asynchronous receive. rmt_receive() takes buffer size in bytes.
      esp_err_t ret = rmt_receive(self->rmt_rx_chan_, symbols, symbols_size_bytes, &recv_config);
      if (ret != ESP_OK) {
        // Avoid crashing on transient errors (like ESP_ERR_INVALID_STATE during noise).
        // If it persists, check_health() restarts the channel.
        ESP_LOGE(TAG, "rmt_receive failed: %s (0x%X)", esp_err_to_name(ret), ret);
        vTaskDelay(pdMS_TO_TICKS(100));
        continue;
      }
      self->receive_armed_ = true;
    }

    // Wait for RMT to finish, or until the next health check is due.  On a
    // timeout the rmt_receive is still pending, so we must not re-arm.
    uint32_t wait_ms = static_cast<uint32_t>(std::max<int64_t>(next_health_us - loop_us, 0) / 1000) + 1;
#if CC1101_RMT_EOF_CHECK
    wait_ms = std::min(wait_ms, K_CC1101_RMT_EOF_CHECK_MS);
#endif
    if (tail_due_us >= 0)
      wait_ms = std::min(wait_ms, static_cast<uint32_t>(tail_due_us / 1000) + 1);
    uint32_t notification = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
#if CC1101_RMT_EOF_CHECK
    // Lost-EOF check (see top of file).  A healthy EOF follows RX_END within
    // microseconds, so after a short grace period, restart the channel.
    if ((notification & K_RMT_DONE_FLAG) == 0 && self->receive_armed_ && (RMT.int_raw.val & K_RMT_CH7_RX_END)) {
      notification = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(K_CC1101_RMT_EOF_GRACE_MS));
      if ((notification & K_RMT_DONE_FLAG) == 0) {
        const int64_t now = esp_timer_get_time();
        self->log_stall(now, "EOF lost");
        self->restart_capture(now);
        continue;
      }
    }
#endif
    if ((notification & K_RMT_DONE_FLAG) == 0)
      continue;

    // Receive completed; next iteration must re-arm rmt_receive.
    self->receive_armed_ = false;
    self->last_capture_us_ = esp_timer_get_time();
    self->stats_.captures++;

    const uint32_t num_symbols = notification & ~K_RMT_DONE_FLAG;
    if (num_symbols == 0) {
      self->stats_.empty++;
      continue;
    }

    // The capture only completes after K_CC1101_RMT_SIGNAL_MAX_NS of idle, so
    // this reads the channel just after the burst, not during it.
    int8_t rssi = self->radio_.rssi_now();
    const bool rssi_gated = rssi < self->rssi_threshold_;
    if (rssi_gated)
      self->stats_.rssi_gated++;
    if (num_symbols >= 40) {
      ESP_LOGV(TAG, "RMT RX: %u symbols, RSSI: %d dBm", (unsigned int) num_symbols, rssi);
    }

    // Parse the pulse durations
    HoneywellPacket pkt = honeywell345_parse(symbols, num_symbols);

    if (pkt.valid) {
      int64_t now = esp_timer_get_time();
      // Any valid decode (including duplicates and heartbeats) is proof the
      // chip and antenna are working, so the watchdog stands down.
      self->last_packet_us_ = now;
      self->consecutive_reinits_ = 0;
      for (auto &sensor : self->watched_sensors_) {
        if (sensor.serial == pkt.serial)
          sensor.last_heard_s = static_cast<uint32_t>(now / 1000000);
      }

      // The RSSI gate still drops the packet, but a packet that passed its CRC
      // is not noise, so make the loss visible.
      if (rssi_gated) {
        self->stats_.gated_valid++;
        ESP_LOGW(TAG, "RF sensor 0x%05lX status 0x%02X dropped: post-burst RSSI %d dBm is below threshold %d dBm",
                 (unsigned long) pkt.serial, pkt.ecp_status, rssi, self->rssi_threshold_);
        continue;
      }

      bool is_duplicate = false;

      // Two-tier dedup:
      //   Burst tier  (serial only, 300 ms): collapses all retransmissions
      //     within a single RF burst, including interleaved fault/clear status
      //     bytes that some sensors emit during state transitions.  The
      //     latest status heard in the window is kept, and if it differs
      //     from the one forwarded it is forwarded when the window closes,
      //     so a real open-then-close inside 300 ms is not left open until
      //     the sensor's next heartbeat.
      //   Long-range  (serial+status, 2.5 s): suppresses exact repeats that
      //     slip through after the burst window.
      //   The burst tier is checked across all entries first, so the tail is
      //   recorded on the burst's own entry, not an older one for the serial.
      for (auto &entry : self->dedupe_history_) {
        if (entry.serial != pkt.serial || now - entry.timestamp >= K_DEDUPE_BURST_WINDOW_US)
          continue;
        // The supervision bit alone is not a change of state.
        entry.tail_pending = ((pkt.ecp_status ^ entry.status) & ~0x04) != 0;
        entry.tail_status = pkt.ecp_status;
        entry.tail_rssi = rssi;
        is_duplicate = true;
        break;
      }
      for (const auto &entry : self->dedupe_history_) {
        if (is_duplicate)
          break;
        if (entry.serial == pkt.serial && entry.status == pkt.ecp_status &&
            now - entry.timestamp < K_DEDUPE_LONG_RANGE_WINDOW_US)
          is_duplicate = true;
      }

      if (is_duplicate) {
        ESP_LOGV(TAG, "RF sensor: Ignoring duplicate repetition from 0x%05lX", (unsigned long) pkt.serial);
        continue;
      } else
        ESP_LOGI(TAG, "RF sensor: serial=0x%05lX (%lu)  ecp_status=0x%02X  hb=%d  rssi=%d dBm",
                 (unsigned long) pkt.serial, (unsigned long) pkt.serial, pkt.ecp_status, pkt.heartbeat, rssi);

      // Add to circular history buffer
      self->dedupe_history_[self->dedupe_idx_] = {pkt.serial, pkt.ecp_status, now};
      self->dedupe_idx_ = (self->dedupe_idx_ + 1) % K_DEDUPE_HISTORY_SIZE;

      self->forward_(pkt.serial, pkt.ecp_status, rssi);
    }
  }
}

void CC1101Receiver::forward_(uint32_t serial, uint8_t status, int8_t rssi) {
  stats_.forwarded++;

  // Post all valid packets (including heartbeats) to rf_direct_queue.
  // Non-heartbeat packets: rf_direct_task publishes zone state to HA
  //   immediately, bypassing the panel F1 poll → FA/FB round-trip.
  // Heartbeat packets: on_rf_direct() stores RSSI in the cache then
  //   returns early without updating zone state, so that on_rf_zone_packet()
  //   can append RSSI to the rf_messages heartbeat string.
  if (bus_.rf_direct_queue != nullptr) {
    RfDirectMsg direct{serial, status, rssi};
    xQueueSend(bus_.rf_direct_queue, &direct, 0);  // non-blocking
  }

  // ECP path: always forward to the panel via the emulated RF receiver.
  bus_.send_rf_msg(serial, status);
}

int64_t CC1101Receiver::flush_burst_tails_(int64_t now) {
  int64_t next_due = -1;
  for (auto &entry : dedupe_history_) {
    if (!entry.tail_pending)
      continue;
    const int64_t due = entry.timestamp + K_DEDUPE_BURST_WINDOW_US;
    if (now < due) {
      if (next_due < 0 || due - now < next_due)
        next_due = due - now;
      continue;
    }
    entry.tail_pending = false;
    ESP_LOGI(TAG, "RF sensor: serial=0x%05lX burst ended on status 0x%02X (forwarded 0x%02X); forwarding it",
             (unsigned long) entry.serial, entry.tail_status, entry.status);
    // Restart the windows from the forwarded state, as for any new packet.
    entry.status = entry.tail_status;
    entry.timestamp = now;
    forward_(entry.serial, entry.tail_status, entry.tail_rssi);
  }
  return next_due;
}

// ---------------------------------------------------------------------------
// Health watchdog — called from rx_task every K_CC1101_HEALTH_CHECK_PERIOD_MS.
//
// Chip checks (every call):  A failed register readback means the chip lost its
//   configuration, so re-init it.  This never leads to a reboot, because a
//   false mismatch must not be able to put the device in a reboot loop.
//   MARCSTATE outside RX gets a SIDLE+SRX kick.
//
// Packet absence (only with physical RF sensors configured):  Silence shorter
//   than a heartbeat interval is normal and must not trigger anything.
//   Two sensors overdue:  Each has gone 75 min unheard, with no packet from
//           anything since the first came due.  Full radio_.begin() re-init and
//           capture restart.  A single dead sensor cannot trigger this.
//   75 min of total silence, or since the last re-init:  Re-init again.  If
//           begin() fails, SPI is broken and we reboot.
//   After two re-inits have not brought a packet back:  Reboot at the next
//           expiry, at most 3.75 h into the silence.
//
// Capture stall:  No capture has completed in 2 min, so restart the channel.
//   Recovers RMT itself, which none of the radio-side actions above can reach.
//   On the S3 the lost-EOF check in rx_task normally catches a stall within a
//   quarter second; this is the backstop for any other kind.
//
// Scheduled:  Log the counters hourly.  This changes nothing on the radio.
// ---------------------------------------------------------------------------
void CC1101Receiver::check_health(int64_t now) {
  if (now - last_stats_us_ >= K_CC1101_STATS_PERIOD_US) {
    last_stats_us_ = now;
    ESP_LOGI(TAG,
             "Health: captures=%" PRIu32 " empty=%" PRIu32 " rssi_gated=%" PRIu32 " gated_valid=%" PRIu32
             " forwarded=%" PRIu32 " restarts=%" PRIu32 " reinits=%" PRIu32 " last_valid=%llds ago",
             stats_.captures, stats_.empty, stats_.rssi_gated, stats_.gated_valid, stats_.forwarded, stats_.restarts,
             stats_.reinits, (now - last_packet_us_.load()) / 1000000);
  }

  const int64_t silence_us = now - last_packet_us_.load();
  const bool watchdog_expired =
      packet_watchdog_enabled_ && now - std::max(last_packet_us_.load(), last_reinit_us_) > K_CC1101_PACKET_WATCHDOG_US;

  if (watchdog_expired && consecutive_reinits_ >= K_CC1101_REINITS_BEFORE_REBOOT) {
    ESP_LOGE(TAG, "Watchdog: no valid packet in %lld s after %u re-inits — rebooting", silence_us / 1000000,
             consecutive_reinits_);
    vTaskDelay(pdMS_TO_TICKS(100));  // let the log line get out
    esp_restart();
  }

  // Only for the first re-init of a silence: after that, the sensors still to
  // come due would escalate to a reboot far too quickly, so the watchdog paces it.
  const size_t missed = sensors_missed_in_silence(now);
  const size_t missed_needed = std::min<size_t>(K_CC1101_MISSED_SENSORS_TO_REINIT, watched_sensors_.size());
  const bool sensors_missed =
      packet_watchdog_enabled_ && consecutive_reinits_ == 0 && missed_needed > 0 && missed >= missed_needed;

  const bool config_ok = radio_.config_intact();
  if (watchdog_expired || sensors_missed ||
      (!config_ok && now - last_reinit_us_ >= K_CC1101_CONFIG_REINIT_SPACING_US)) {
    if (watchdog_expired || sensors_missed) {
      consecutive_reinits_++;
    }
    if (sensors_missed && !watchdog_expired) {
      ESP_LOGE(TAG, "Watchdog: %u sensors overdue, no valid packet in %lld s — re-initializing CC1101",
               static_cast<unsigned>(missed), silence_us / 1000000);
    } else if (watchdog_expired) {
      ESP_LOGE(TAG, "Watchdog: no valid packet in %lld s — re-initializing CC1101", silence_us / 1000000);
    } else {
      ESP_LOGE(TAG, "Watchdog: CC1101 lost its configuration — re-initializing");
    }
    if (!radio_.begin()) {
      ESP_LOGE(TAG, "CC1101 begin() failed during watchdog recovery — rebooting");
      vTaskDelay(pdMS_TO_TICKS(100));  // let the log line get out
      esp_restart();                   // SPI is dead; reboot is the only option.
    }
    stats_.reinits++;
    last_reinit_us_ = now;
    // The reset briefly put GDO0 back on its default clock output, so anything
    // captured across it is garbage.
    restart_capture(now);
    return;
  }

  const uint8_t state = radio_.marcstate();
  if (state != CC1101Status::MARCSTATE_RX) {
    ESP_LOGW(TAG, "Watchdog: MARCSTATE=0x%02X (expected 0x%02X) — kicking back to RX", state,
             CC1101Status::MARCSTATE_RX);
    radio_.kick_rx();
  }

  if (now - last_capture_us_ >= K_CC1101_CAPTURE_STALL_US) {
    log_stall(now, "no capture");
    restart_capture(now);
  }
}

void CC1101Receiver::log_stall(int64_t now, const char *reason) const {
#if CC1101_RMT_EOF_CHECK
  // end=1 own=1 is the lost-EOF signature described at the top of the file.
  const uint32_t status = RMT.chmstatus[3].val;
  const uint32_t int_raw = RMT.int_raw.val;
  ESP_LOGW(TAG,
           "RMT capture stalled (%s, last capture %lld ms ago) — restarting capture.  "
           "end=%d own=%" PRIu32 " err=%d dma_fail=%d",
           reason, (now - last_capture_us_) / 1000, (int_raw & K_RMT_CH7_RX_END) != 0, (status >> 25) & 1,
           (int_raw & K_RMT_CH7_ERR) != 0, (int_raw & K_RMT_CH7_DMA_FAIL) != 0);
#else
  ESP_LOGW(TAG, "RMT capture stalled (%s, last capture %lld ms ago) — restarting capture", reason,
           (now - last_capture_us_) / 1000);
#endif
}

void CC1101Receiver::add_watched_sensor(uint32_t serial) {
  for (const auto &sensor : watched_sensors_) {
    if (sensor.serial == serial)
      return;
  }
  watched_sensors_.push_back({serial, 0});
}

size_t CC1101Receiver::sensors_missed_in_silence(int64_t now) const {
  const int64_t last_packet = last_packet_us_.load();
  size_t missed = 0;
  for (const auto &sensor : watched_sensors_) {
    const int64_t due = sensor.last_heard_s * 1000000LL + K_CC1101_PACKET_WATCHDOG_US;
    if (due > last_packet && due <= now)
      missed++;
  }
  return missed;
}

size_t CC1101Receiver::sensors_overdue(int64_t now) const {
  size_t overdue = 0;
  for (const auto &sensor : watched_sensors_) {
    if (sensor.last_heard_s * 1000000LL + K_CC1101_PACKET_WATCHDOG_US <= now)
      overdue++;
  }
  return overdue;
}

void CC1101Receiver::restart_capture(int64_t now) {
  esp_err_t err = rmt_disable(rmt_rx_chan_);
  if (err != ESP_OK)
    ESP_LOGW(TAG, "rmt_disable failed: %s", esp_err_to_name(err));
  err = rmt_enable(rmt_rx_chan_);
  if (err != ESP_OK)
    ESP_LOGE(TAG, "rmt_enable failed: %s", esp_err_to_name(err));

  // Discard a done notification that raced the disable; it belongs to the
  // capture being thrown away.
  ulTaskNotifyTake(pdTRUE, 0);

  receive_armed_ = false;
  last_capture_us_ = now;
  stats_.restarts++;
}

#endif  // CC1101_RECEIVER
