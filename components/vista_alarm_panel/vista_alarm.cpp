// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

// The ESPHome component: setup, services, publishing and the tasks.  The logic is in the managers; see vista_alarm.h.

#include "esphome/core/defines.h"
#include "vista_alarm.h"
#include "app_constants.h"
#include "ecp_bus/ecp_log.h"
#include "esphome/core/log.h"
#include "loop_publisher.h"
#include "panel_text.h"
// #include "esp_log.h"
#include "esp_timer.h"
#include "esphome/components/ota/ota_backend.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cinttypes>
#include <cstring>

namespace esphome::alarm_panel {

// Suspends our tasks while an OTA write has the flash cache off.  Defined here to keep ota_backend.h out of the
// header.
struct VistaESPHome::OTAGuard : public ota::OTAGlobalStateListener {
  VistaESPHome *owner{nullptr};

  void on_ota_global_state(ota::OTAState state, float, uint8_t, ota::OTAComponent *) override {
    if (!owner)
      return;
    if (state == ota::OTA_STARTED) {
      ESP_LOGI("vista", "OTA start — suspending tasks");
      // Consumers first, then feeders, so that no task is inside bus code when the cache goes off.  The yields let
      // each task reach a point where it can be suspended.
      if (owner->process_receive_q_handle_) {
        vTaskSuspend(owner->process_receive_q_handle_);
        taskYIELD();
      }
#ifdef CC1101_RECEIVER
      if (owner->rf_direct_task_handle_) {
        vTaskSuspend(owner->rf_direct_task_handle_);
        taskYIELD();
      }
      if (owner->cc1101_receiver_)
        owner->cc1101_receiver_->suspend();
#endif
      owner->vistabus_.suspend_monitor();
      owner->vistabus_.suspend_rx_tx();
    } else if (state == ota::OTA_COMPLETED || state == ota::OTA_ABORT || state == ota::OTA_ERROR) {
      ESP_LOGI("vista", "OTA end — resuming tasks");
      owner->vistabus_.resume_tasks();
      if (owner->process_receive_q_handle_)
        vTaskResume(owner->process_receive_q_handle_);
#ifdef CC1101_RECEIVER
      if (owner->cc1101_receiver_)
        owner->cc1101_receiver_->resume();
      if (owner->rf_direct_task_handle_)
        vTaskResume(owner->rf_direct_task_handle_);
#endif
    }
  }
};

}  // namespace esphome::alarm_panel

namespace esphome::alarm_panel {
// cmd_ holds references to vistabus_ and partitions_, so it is declared after them.

VistaESPHome::VistaESPHome(int receive_pin, int transmit_pin, int uartnum1, int monitor_tx_pin, int uartnum2)
    : cmd_(vistabus_, partitions_)  // holds refs — must come after both
      ,
      rx_pin_(receive_pin),
      tx_pin_(transmit_pin),
      uart1_(uartnum1),
      monitor_pin_(monitor_tx_pin),
      uart2_(uartnum2) {}

// --- ESPHome component lifecycle ---

// Sends the bus code's log lines to ESPHome's logger, under their own tags.
static void bus_log_hook(EcpLogLevel level, const char *tag, int line, const char *format, va_list args) {
  static constexpr int LEVELS[] = {ESPHOME_LOG_LEVEL_ERROR, ESPHOME_LOG_LEVEL_WARN, ESPHOME_LOG_LEVEL_INFO,
                                   ESPHOME_LOG_LEVEL_DEBUG};
  esp_log_vprintf_(LEVELS[static_cast<int>(level)], tag, line, format, args);
}
// Set before main() so nothing is lost: some of these lines come before setup().
[[maybe_unused]] static const bool BUS_LOG_HOOKED = (ecp_set_log_hook(bus_log_hook), true);

void VistaESPHome::setup() {
  ESP_LOGD(TAG, "Setup start — free heap: %" PRIu32, esp_get_free_heap_size());

  // Every sensor exists by now; size the publish queue before anything is
  // published, including the initial states below.
  LoopPublisher::start();

  // --- Register ESPHome API services ---
  register_service(&VistaESPHome::svc_set_panel_time_, "set_panel_time", {});
  register_service(&VistaESPHome::svc_alarm_keypress_, "alarm_keypress", {"keys"});
  register_service(&VistaESPHome::svc_alarm_keypress_partition_, "alarm_keypress_partition", {"keys", "partition"});
  register_service(&VistaESPHome::svc_alarm_disarm_, "alarm_disarm", {"code", "partition"});
  register_service(&VistaESPHome::svc_alarm_arm_home_, "alarm_arm_home", {"partition"});
  register_service(&VistaESPHome::svc_alarm_arm_night_, "alarm_arm_night", {"partition"});
  register_service(&VistaESPHome::svc_alarm_arm_away_, "alarm_arm_away", {"partition"});
  register_service(&VistaESPHome::svc_alarm_trigger_panic_, "alarm_trigger_panic", {"code", "partition"});
  register_service(&VistaESPHome::svc_alarm_trigger_fire_, "alarm_trigger_fire", {"code", "partition"});
  register_service(&VistaESPHome::svc_set_zone_fault_, "set_zone_fault", {"zone", "fault"});
  register_service(&VistaESPHome::svc_set_rf_zone_heartbeat_, "set_rf_zone_heartbeat", {"zone", "fault"});
#ifdef DEBUG_RF_INJECT
  register_service(&VistaESPHome::svc_debug_send_rf_message_, "debug_send_rf_message", {"serial", "status"});
#endif

  // Until the panel pushes zone status, F7 is the only fault source without an AUI address.
  zones_.set_alarm_counts_as_open(aui_.device_address() == 0);

  // --- Publish initial sensor states ---
  partitions_.publish_initial_states();
  zones_.publish_initial_states();

  if (lrr_sensor_ != nullptr)
    lrr_sensor_->process(" ");
  if (rf_sensor_ != nullptr)
    rf_sensor_->process(" ");

  // --- Configure VistaBus emulation modes ---
  vistabus_.emulate_lrr(lrr_supervisor_);
  if (rfr_emulation_enabled_)
    vistabus_.emulate_rfr(rfr_emulation_addr_);

#ifdef CC1101_RECEIVER
  // After emulate_rfr().  If the radio fails to start, the panel keeps running without it.
  if (cc1101_receiver_ != nullptr) {
    for (const uint32_t serial : zones_.physical_rf_serials())
      cc1101_receiver_->add_watched_sensor(serial);
  }
  if (cc1101_receiver_ != nullptr && cc1101_receiver_->begin()) {
    // Without physical sensors, silence is normal and must not reset the radio.
    cc1101_receiver_->set_packet_watchdog_enabled(zones_.has_physical_rf_zones());

    // Publishes sensor messages as they are decoded, ahead of the panel's round trip.
    xTaskCreate(rf_direct_task_start, "rf_direct", K_RF_DIRECT_TASK_STACK_SIZE, static_cast<void *>(this),
                8,  // priority 8: above cc1101_rx (5), below pRQtask (10)
                &rf_direct_task_handle_);
  }
#endif

  // An OTA write turns the flash cache off for each page, and a task running from flash then crashes.  So suspend
  // ours when an OTA starts and resume them when it ends.
  ota_guard_ = new OTAGuard();
  ota_guard_->owner = this;
  ota::get_global_ota_callback()->add_global_state_listener(ota_guard_);

  // --- Build PacketDispatcher ---
  // Deferred until here so all collaborators are fully configured.
  PacketDispatcher::Config cfg;
  cfg.zones = &zones_;
  cfg.partitions = &partitions_;
  cfg.aui = &aui_;
  cfg.cmd = &cmd_;
  cfg.lrr_sensor = lrr_sensor_;
  cfg.rf_sensor = rf_sensor_;
  cfg.rtc = rtc_;  // may be nullptr: no time source configured
  cfg.ttl = ttl_;

  dispatcher_ = new PacketDispatcher(vistabus_, cfg);

  // --- Start receive task ---
  xTaskCreate(process_receive_queue_task_start, "pRQtask", K_PROCESS_RX_TASK_STACK_SIZE, static_cast<void *>(this), 10,
              &process_receive_q_handle_);

  // --- Start VistaBus (must come after task creation) ---
  vistabus_.set_line_inversion(invert_rx_, invert_monitor_);
  vistabus_.begin(uart1_, rx_pin_, tx_pin_, uart2_, monitor_pin_);

  last_connection_check_ = esp_timer_get_time();
  // Bus task is running and emulation modes are configured; service
  // calls are now safe to honor.
  ready_ = true;
  ESP_LOGD(TAG, "Setup complete — free heap: %" PRIu32, esp_get_free_heap_size());
}

// State decoded on the bus tasks is published here, on the main loop.  The
// tasks wake the loop when they record a value, so this runs promptly.
void VistaESPHome::loop() {
  LoopPublisher::drain();

  if (chksum_fail_sensor_ != nullptr && dispatcher_ != nullptr) {
    const uint32_t failures = dispatcher_->chksum_failures();
    if (failures != chksum_last_reported_) {
      chksum_last_reported_ = failures;
      char buf[12];
      snprintf(buf, sizeof(buf), "%" PRIu32, failures);
      chksum_fail_sensor_->publish_state(buf);
    }
  }

  if (unrecognized_sensor_ != nullptr && dispatcher_ != nullptr) {
    const uint32_t count = dispatcher_->unrecognized_messages();
    if (count != unrecognized_last_reported_) {
      unrecognized_last_reported_ = count;
      unrecognized_sensor_->publish_state(static_cast<float>(count));
    }
  }
}

void VistaESPHome::update() {
  // Connection watchdog — log if no data has arrived in 30 seconds.
  if (!vistabus_.connected() && (esp_timer_get_time() - last_connection_check_) > 30LL * 1000 * 1000) {
    ESP_LOGE(TAG, "Data timeout — is the panel connected?");
    last_connection_check_ = esp_timer_get_time();
  }

#ifdef CC1101_RECEIVER
  publish_rf_sensors();
#endif
}

#ifdef CC1101_RECEIVER
// Worked out on the main loop, so the age keeps climbing even if the receiver task has stopped.  If the receiver
// never started, the sensors stay unknown.
void VistaESPHome::publish_rf_sensors() {
  if (cc1101_receiver_ == nullptr || !cc1101_receiver_->running() || rf_packet_age_sensor_ == nullptr)
    return;
  const int64_t now = esp_timer_get_time();
  if (now - last_rf_publish_us_ < K_CC1101_SENSOR_PERIOD_US)
    return;
  last_rf_publish_us_ = now;

  const CC1101Receiver::Stats &stats = cc1101_receiver_->stats();
  rf_packet_age_sensor_->publish_state(static_cast<float>((now - cc1101_receiver_->last_packet_us()) / 1000000));
  rf_overdue_count_sensor_->publish_state(static_cast<float>(cc1101_receiver_->sensors_overdue(now)));
  rf_restarts_sensor_->publish_state(static_cast<float>(stats.restarts));
  rf_reinits_sensor_->publish_state(static_cast<float>(stats.reinits));
}
#endif

void VistaESPHome::dump_config() {
  ESP_LOGCONFIG(TAG, "Vista Alarm Panel:");
  ESP_LOGCONFIG(TAG, "  UART: %d  RX pin: %d (%s)  TX pin: %d", uart1_, rx_pin_,
                invert_rx_ ? "inverted" : "not inverted", tx_pin_);
  if (monitor_pin_ != -1)
    ESP_LOGCONFIG(TAG, "  Monitor UART: %d  Monitor pin: %d (%s)", uart2_, monitor_pin_,
                  invert_monitor_ ? "inverted" : "not inverted");
  ESP_LOGCONFIG(TAG, "  Default partition: %d", default_partition_);
  ESP_LOGCONFIG(TAG, "  Connection TTL: %lld s", ttl_ / (1000LL * 1000));
  ESP_LOGCONFIG(TAG, "  LRR supervisor: %s", lrr_supervisor_ ? "enabled" : "disabled");
  if (rfr_emulation_enabled_) {
    ESP_LOGCONFIG(TAG, "  RF receiver emulation: enabled  address: %d", rfr_emulation_addr_);
#ifdef CC1101_RECEIVER
    if (cc1101_receiver_ != nullptr) {
      ESP_LOGCONFIG(TAG, "  CC1101 hardware receiver: enabled (~344.985 MHz, OOK, async serial)");
      cc1101_receiver_->log_config();
    } else {
      ESP_LOGCONFIG(TAG, "  CC1101 hardware receiver: disabled (software emulation only)");
    }
#endif
  } else {
    ESP_LOGCONFIG(TAG, "  RF receiver emulation: disabled");
  }
  if (aui_.device_address() != 0) {
    ESP_LOGCONFIG(TAG, "  AUI address: %d  Auto clock sync: %s  Time source: %s", aui_.device_address(),
                  aui_.auto_sync() ? "yes" : "no", rtc_ != nullptr ? "configured" : "none");
  } else {
    ESP_LOGCONFIG(TAG, "  AUI: disabled");
  }
  if (aui_.keys_enabled())
    ESP_LOGCONFIG(TAG, "  Keys sent from the AUI address; no virtual keypad");
  ESP_LOGCONFIG(TAG, "  Partitions:");
  for (const auto &p : partitions_.partitions())
    ESP_LOGCONFIG(TAG, "    Partition %d  keypad address: %d", p.partition, p.assigned_keypad);
}

void VistaESPHome::stop() {
  // Refuse service calls from here on: nothing will drain sendQueue once the
  // bus tasks have exited, so commands would only fill it.
  ready_ = false;

#ifdef CC1101_RECEIVER
  // Likewise stop the radio feeding deviceMsgQueue, which nothing will
  // drain either; every packet would otherwise log a queue-full error.
  if (cc1101_receiver_ != nullptr)
    cc1101_receiver_->suspend();
#endif

  // Before stop_requested_: otherwise the task could exit while vistabus_.stop() blocks, find no one to notify, and
  // leave us waiting the full 2 s below.
  if (process_receive_q_handle_ != nullptr)
    caller_task_ = xTaskGetCurrentTaskHandle();

  stop_requested_ = true;

#ifdef CC1101_RECEIVER
  // Unblock rf_direct_task if it is waiting on an empty rf_direct_queue.
  if (rf_direct_task_handle_ != nullptr) {
    RfDirectMsg sentinel{};
    xQueueSend(vistabus_.rf_direct_queue, &sentinel, 0);
  }
#endif

  vistabus_.stop();

  if (process_receive_q_handle_ != nullptr) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
    process_receive_q_handle_ = nullptr;
  }

  delete dispatcher_;
  dispatcher_ = nullptr;
}

// --- Receive task ---
// Handles packets one at a time, and runs the AUI tick and the emulated check-ins in between.

void VistaESPHome::process_receive_queue_task_start(void *args) {
  VistaESPHome *self = static_cast<VistaESPHome *>(args);
  self->process_receive_queue_(args);
}

void VistaESPHome::process_receive_queue_(void * /*args*/) {
  // Stagger initial RF heartbeat timers now that all zones are registered.
  if (rfr_emulation_enabled_)
    zones_.init_rf_heartbeat_timers();

  // Small delay to let VistaBus tasks settle before we start reading.
  vTaskDelay(pdMS_TO_TICKS(250));

  while (!stop_requested_) {
    // Per-iteration housekeeping.
    if (rfr_emulation_enabled_)
      zones_.handle_rf_heartbeats(vistabus_);

    // AUI tick: expire timed-out zone-fault requests and trigger
    // periodic clock sync.
    aui_.tick(vistabus_, partitions_.in_program_mode(), rtc_);

    // Block on the receive queue and dispatch one packet.
    if (dispatcher_ != nullptr)
      dispatcher_->dispatch_one();
  }

  if (caller_task_ != nullptr)
    xTaskNotifyGive(caller_task_);

  vTaskDelete(nullptr);
}

#ifdef CC1101_RECEIVER
// --- Direct RF task ---
// Applies each message from the CC1101 as soon as it is decoded.  The panel's echo follows 50-500 ms later, and
// ZoneManager ignores it for a while.

void VistaESPHome::rf_direct_task_start(void *args) { static_cast<VistaESPHome *>(args)->rf_direct_task(args); }

void VistaESPHome::rf_direct_task(void * /*args*/) {
  while (!stop_requested_) {
    RfDirectMsg msg;
    if (xQueueReceive(vistabus_.rf_direct_queue, &msg, pdMS_TO_TICKS(500)) == pdPASS) {
      if (!stop_requested_)
        zones_.on_rf_direct(msg.serial, msg.ecp_status, msg.rssi);
    }
  }
  rf_direct_task_handle_ = nullptr;
  vTaskDelete(nullptr);
}
#endif  // CC1101_RECEIVER

}  // namespace esphome::alarm_panel
