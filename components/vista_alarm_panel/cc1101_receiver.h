// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf.
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once
#include "esphome/core/defines.h"
#ifdef CC1101_RECEIVER

#include <atomic>
#include <vector>

#include "cc1101.h"
#include "app_constants.h"
#include "driver/rmt_rx.h"
#include "honeywell_345.h"
#include "ecp_bus/vista_bus.h"

// Task that receives 5800-series sensors through the CC1101.
//
// The RMT peripheral captures the pulses on GDO0, honeywell345_parse() decodes them, and each valid packet goes two
// ways: to the panel through the emulated RF receiver (send_rf_msg()), and to rf_direct_queue for Home Assistant.
// Check-ins are sent on too, because the panel supervises its sensors by them.
//
// Call begin() after VistaBus::emulate_rfr(), which sets the receiver's address.

// K_CC1101_RMT_SYMBOLS: 512 with RMT DMA (ESP32-S3), else 128, which is enough for one burst (110 at most).

class CC1101Receiver {
 public:
  // Totals since boot.  Written only by rx_task; each field is a single aligned
  // word, so the main loop can read them while the task runs.
  struct Stats {
    uint32_t captures;     // completed RMT captures
    uint32_t empty;        // captures that completed with no symbols
    uint32_t rssi_gated;   // captures below the RSSI threshold
    uint32_t gated_valid;  // ...of which decoded to a valid packet anyway
    uint32_t forwarded;    // valid, non-duplicate packets sent onward
    uint32_t restarts;     // capture restarts
    uint32_t reinits;      // full re-inits
  };

  // bus is used to send the messages on; the pins are those of the module.
  CC1101Receiver(VistaBus &bus, int mosi, int miso, int sck, int csn, int gdo0, spi_host_device_t spi_host = SPI2_HOST);

  // Initialize the CC1101 hardware and start the receive task.
  // Returns false if the CC1101 does not respond (check wiring / power).
  bool begin();

  // Suspend/resume the receive task around flash-cache-disabling events
  // (e.g. OTA writes).  Safe to call from any task context.
  void suspend() {
    if (task_handle_)
      vTaskSuspend(task_handle_);
  }
  void resume() {
    if (task_handle_)
      vTaskResume(task_handle_);
  }

  // Log SPI and GDO0 pin assignments via ESP_LOGCONFIG.
  void log_config() const;

  // RSSI gating threshold in dBm. Packets received below this level are
  // discarded as noise. Valid range -95..-65; default -87.
  void set_rssi_threshold(int8_t dbm) { rssi_threshold_ = dbm; }

  // Turn on the recoveries for missing packets.  Only with a physical sensor: otherwise silence is normal.  The chip
  // and capture checks always run.
  void set_packet_watchdog_enabled(bool enabled) { packet_watchdog_enabled_ = enabled; }

  // Add an enrolled physical sensor to the missed-heartbeat check.  Call before
  // begin(): the list is not locked, because rx_task owns it once running.
  void add_watched_sensor(uint32_t serial);

  // How many watched sensors have gone K_CC1101_PACKET_WATCHDOG_US unheard, for
  // any reason.
  size_t sensors_overdue(int64_t now) const;

  // True once begin() has started the receive task.
  bool running() const { return task_handle_ != nullptr; }
  const Stats &stats() const { return stats_; }
  // Timestamp (esp_timer_get_time, µs) of the last valid decoded packet.
  int64_t last_packet_us() const { return last_packet_us_.load(); }

 private:
  static void rx_task(void *param);

  // Health watchdog, called from rx_task every K_CC1101_HEALTH_CHECK_PERIOD_MS
  // whether or not captures are arriving.  See the comment above the definition.
  void check_health(int64_t now);

  // How many watched sensors came due with no packet heard from anything since.
  size_t sensors_missed_in_silence(int64_t now) const;

  // Stop and restart the RMT channel, discarding any capture in progress, so
  // rx_task re-arms from a clean state.
  void restart_capture(int64_t now);

  // Log a capture restart for a stall.  reason: "EOF lost" (the S3 check in
  // rx_task) or "no capture" (the 2-minute check in check_health()).
  void log_stall(int64_t now, const char *reason) const;

  VistaBus &bus_;
  CC1101 radio_;
  TaskHandle_t task_handle_{nullptr};
  rmt_channel_handle_t rmt_rx_chan_{nullptr};

  // True while an rmt_receive() is outstanding.  Only touched by rx_task.
  bool receive_armed_{false};

  // Timestamps (esp_timer_get_time, µs) consulted by check_health().
  // Atomic because the main loop reads it, and a 64-bit access is not atomic here.
  std::atomic<int64_t> last_packet_us_{0};  // last valid decoded packet
  int64_t last_capture_us_{0};              // last completed capture, or capture restart
  int64_t last_reinit_us_{0};               // last full begin()
  int64_t last_stats_us_{0};                // last counter summary in the log

  // When each enrolled physical sensor was last heard.  Written only by rx_task
  // once it is running.
  struct WatchedSensor {
    uint32_t serial;
    uint32_t last_heard_s;  // one aligned word, so the main loop can read it
  };
  std::vector<WatchedSensor> watched_sensors_;

  // Full re-inits since the last valid packet.
  uint8_t consecutive_reinits_{0};

  Stats stats_{};

  // Packet-absence recovery gate — see set_packet_watchdog_enabled() above.
  bool packet_watchdog_enabled_{false};

  // De-duplication state
  struct DedupeEntry {
    uint32_t serial;
    uint8_t status;  // status last forwarded
    int64_t timestamp;
    // Latest status heard inside the burst window, if it differs from the
    // one forwarded.  Forwarded when the window closes: see flush_burst_tails().
    bool tail_pending{false};
    uint8_t tail_status{0};
    int8_t tail_rssi{0};
  };
  // Forward a packet to Home Assistant (rf_direct_queue) and the panel.
  void forward_(uint32_t serial, uint8_t status, int8_t rssi);
  // Send on the last state of a burst if it differs from the first.  Returns the time until the next one is due, in
  // us, or -1.
  int64_t flush_burst_tails_(int64_t now);
  DedupeEntry dedupe_history_[K_DEDUPE_HISTORY_SIZE]{};
  uint8_t dedupe_idx_{0};
  int8_t rssi_threshold_{-87};

  static constexpr const char *TAG = "cc1101-rcv";
};

#endif  // CC1101_RECEIVER
