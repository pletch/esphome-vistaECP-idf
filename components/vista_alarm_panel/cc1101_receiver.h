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

// ---------------------------------------------------------------------------
// CC1101Receiver — FreeRTOS task wrapper for CC1101 hardware RF reception.
//
// The CC1101 is configured in Asynchronous Serial Mode (PKTCTRL0=0x32) with
// GDO0 set to raw demodulated OOK output (IOCFG0=0x0D).  GDO0 directly
// mirrors the OOK carrier: high when carrier is present, low otherwise.
// The ESP32 RMT peripheral captures pulse widths from GDO0 and notifies the
// receive task via on_recv_done callback.  The task decodes the pulse-width
// stream via honeywell345_parse() and forwards all valid packets — including
// supervision heartbeats — to VistaBus via send_rf_msg().  The panel requires
// heartbeat packets to maintain sensor supervision; suppressing them would
// cause trouble conditions for enrolled sensors.
//
// From send_rf_msg() the existing emulated RF receiver flow handles delivery to
// the physical panel (F1 poll → ECP bus write → monitor capture →
// dispatch_extFB → receiveQueue → ZoneManager::on_rf_zone_packet()).
//
// begin() must be called after vistabus_.emulateRFR() has been invoked so
// that the emulated RF receiver address is already configured before any
// packets can arrive.
// ---------------------------------------------------------------------------

// K_CC1101_RMT_SYMBOLS is defined in app_constants.h based on SOC_RMT_SUPPORT_DMA:
//   512 symbols on chips with RMT DMA (ESP32-S3) — buffer in system RAM.
//   128 symbols on all other chips       — buffer in on-chip RMT SRAM
//                                          (2 × 64-word hardware blocks on original ESP32;
//                                           sufficient for a full Honeywell burst of ≤110 symbols).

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

  // bus:      VistaBus reference — used only to call send_rf_msg().
  // mosi/miso/sck/csn/gdo0: SPI pin numbers for the CC1101 module.
  // spi_host: IDF SPI host to use (SPI2_HOST or SPI3_HOST, default SPI2_HOST).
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

  // Enable or disable the packet-absence recoveries.  Should be set true only
  // when at least one physical RF sensor is configured — without one, long
  // stretches of silence are normal and recovering from them, up to rebooting,
  // would be pointless.  The chip and capture checks always run.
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
  // Forward the final state of any burst that ended on a different state
  // from the one forwarded at its start.  Returns the time until the next
  // pending tail is due, in us, or -1 if none is pending.
  int64_t flush_burst_tails_(int64_t now);
  DedupeEntry dedupe_history_[K_DEDUPE_HISTORY_SIZE]{};
  uint8_t dedupe_idx_{0};
  int8_t rssi_threshold_{-87};

  static constexpr const char *TAG = "cc1101-rcv";
};

#endif  // CC1101_RECEIVER
