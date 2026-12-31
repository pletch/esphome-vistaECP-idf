// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include <atomic>
#include <string>
#include <utility>

#include "esphome/core/defines.h"
#include "esphome/core/component.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/api/custom_api_device.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"

#include "ecp_bus/vista_bus.h"
#include "zone_manager.h"
#include "partition_manager.h"
#include "command_writer.h"
#include "aui_manager.h"
#include "packet_dispatcher.h"
#include "panel_text.h"
#include "ecp_bus/helper_enums.h"
#include "app_constants.h"
#include "sensor_interfaces.h"

#ifdef CC1101_RECEIVER
#include "cc1101_receiver.h"
#include "driver/spi_master.h"
#endif

#include <string>
#include <cstdint>

namespace esphome::alarm_panel {

// The ESPHome component.  It holds the YAML configuration, registers the services, publishes to Home Assistant and
// runs the tasks.  The work is done by:
//
//   vistabus_: the bus driver (honeywell-ecp-bus)
//   zones_: zone state and sensors, emulated zones
//   partitions_: partition state and sensors
//   cmd_: arm, disarm and key commands
//   aui_: touchscreen protocol: clock, zone faults, keys
//   dispatcher_: decodes packets and calls the others; created in setup(), once they are configured
//
// Data flow: the bus task and monitor task fill receiveQueue; process_receive_queue_ takes each packet to the
// dispatcher; the managers record new sensor values; loop() publishes them.
class VistaESPHome : public api::CustomAPIDevice, public PollingComponent {
 public:
  // --- Construction ---
  VistaESPHome(int receive_pin, int transmit_pin, int uartnum1, int monitor_tx_pin, int uartnum2);

  // --- Configuration, set by the generated code before setup() ---

  void set_access_code(const char *ac) { cmd_.set_access_code(ac); }
  void set_quick_arm(bool qa) { cmd_.set_quick_arm(qa); }
  void set_require_disarm_code(bool required) { cmd_.set_require_disarm_code(required); }
  void set_auiaddr(uint8_t addr) { aui_.set_device_address(addr); }
  // Use the AUI address as this partition's keypad.  Call after
  // set_auiaddr(), and in place of set_partition_keypad().
  void set_keys_from_aui(uint8_t partition_id) {
    partitions_.add_partition(partition_id, aui_.device_address());
    partitions_.set_watch_all_program_mode(true);
    aui_.enable_keys(partition_id);
    cmd_.set_aui_keys(&aui_);
  }
  void set_clocksync(bool cs) { aui_.set_auto_sync(cs); }
  // The time source for AUI panel clock sync and the set_panel_time service.
  // Optional: without one those log a warning and do nothing.
  void set_time(time::RealTimeClock *rtc) { rtc_ = rtc; }
  void set_lrr_supervisor(bool ls) { lrr_supervisor_ = ls; }
  void set_default_partition(uint8_t dp) { default_partition_ = dp; }
  void set_ttl(uint32_t t) { ttl_ = static_cast<int64_t>(t) * 1000 * 1000; }
  void set_debug(uint8_t db) { debug_ = db; }

  void set_rfr_emulation(bool rfr_emul, uint8_t rfr_addr) {
    rfr_emulation_enabled_ = rfr_emul;
    rfr_emulation_addr_ = rfr_addr;
  }

  void set_rf_heartbeat_external(bool external) { zones_.set_external_heartbeat_mode(external); }

  // RX / monitor line inversion; see VistaBus::set_line_inversion().
  void set_line_inversion(bool invert_rx, bool invert_monitor) {
    invert_rx_ = invert_rx;
    invert_monitor_ = invert_monitor;
  }

#ifdef CC1101_RECEIVER
  // The CC1101 receives for the emulated RF receiver, so rf_receiver_emulation must be on too.
  void init_cc1101(int mosi, int miso, int sck, int csn, int gdo0, int spi_bus) {
    const spi_host_device_t host = (spi_bus == 3) ? SPI3_HOST : SPI2_HOST;
    cc1101_receiver_ = new CC1101Receiver(vistabus_, mosi, miso, sck, csn, gdo0, host);
  }

  void set_cc1101_rssi_threshold(int8_t dbm) {
    if (cc1101_receiver_)
      cc1101_receiver_->set_rssi_threshold(dbm);
  }

  // Sensors for the radio's health, published from update().
  void set_rf_sensors(sensor::Sensor *packet_age, sensor::Sensor *overdue_count, sensor::Sensor *restarts,
                      sensor::Sensor *reinits) {
    rf_packet_age_sensor_ = packet_age;
    rf_overdue_count_sensor_ = overdue_count;
    rf_restarts_sensor_ = restarts;
    rf_reinits_sensor_ = reinits;
  }
#endif

  // --- Partitions; call before initialize_partition_sensors() ---

  void set_partition_keypad(uint8_t partition_id, uint8_t keypad_addr) {
    partitions_.add_partition(partition_id, keypad_addr);
  }

  // Must be called after all set_partitionKeypad() calls and before any
  // register_*() sensor call.  Allocates the per-partition sensor vectors.
  void initialize_partition_sensors() { partitions_.initialize_sensor_vectors(); }

  // --- Sensor registration ---

  void register_zone(VistaEcpBinarySensor *sensor, uint8_t partition_number, uint8_t zone_number, uint32_t rf_serial,
                     uint8_t rf_loop, bool emulated) {
    zones_.register_zone(sensor, partition_number, zone_number, rf_serial, rf_loop, emulated);
  }

  void register_zone_text(VistaEcpTextSensor *sensor, uint8_t partition_number, uint8_t zone_number) {
    zones_.register_zone_text(sensor, partition_number, zone_number);
  }

  void register_status_sensor(VistaEcpBinarySensor *sensor, uint8_t partition_number, const char *type) {
    partitions_.register_status_sensor(sensor, partition_number, type);
  }

  void register_text_sensor(VistaEcpTextSensor *sensor, uint8_t partition_number, const char *type) {
    // LRR and RF message sensors are not partition-specific; intercept
    // them here and store locally for PacketDispatcher::Config.
    if (strcmp(type, "LRR_MESSAGES") == 0) {
      lrr_sensor_ = sensor;
    } else if (strcmp(type, "RF_MESSAGES") == 0) {
      rf_sensor_ = sensor;
    } else if (strcmp(type, "ZONE_STATUS") == 0) {
      zones_.register_zone_status_sensor(sensor);
    } else {
      partitions_.register_text_sensor(sensor, partition_number, type);
    }
  }

  void set_chksum_fail_sensor(text_sensor::TextSensor *s) { chksum_fail_sensor_ = s; }

  void set_unrecognized_sensor(sensor::Sensor *s) { unrecognized_sensor_ = s; }

  void register_ac(VistaEcpBinarySensor *sensor) { partitions_.register_ac(sensor); }

  void register_bat(VistaEcpBinarySensor *sensor) { partitions_.register_bat(sensor); }

  void register_expander(uint8_t zone) { vistabus_.add_emulated_expander(zone); }

  // --- ESPHome component lifecycle ---

  float get_setup_priority() const override { return setup_priority::LATE; }
  void setup() override;
  void loop() override;
  void update() override;
  void dump_config() override;
  void stop();

  // --- Status accessor ---

  bool connected() const { return vistabus_.connected(); }

  // --- For YAML lambdas, same as the services ---

  void set_zone_fault(int32_t zone, bool fault) { svc_set_zone_fault_(zone, fault); }

  void set_rf_zone_heartbeat(int32_t zone, bool fault) { svc_set_rf_zone_heartbeat_(zone, fault); }

  // Send key presses to a partition, as the alarm_keypress_partition service.
  void alarm_keypress_partition(std::string keys, int32_t partition) {
    svc_alarm_keypress_partition_(std::move(keys), partition);
  }

 private:
  // --- Services ---

  // Refuse calls before setup() is done, such as from on_boot: nothing would send them yet.
  bool not_ready_(const char *what) const {
    if (!ready_) {
      ESP_LOGW(TAG, "%s called while the bus is not running — ignored", what);
      return true;
    }
    return false;
  }

  void svc_set_panel_time_() {
    if (not_ready_("set_panel_time"))
      return;
    aui_.request_time_sync();
  }

  // std::string must be taken by value in these callbacks: to_service_arg_type<> is not defined for a reference,
  // which compiles but fails to link.
  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  void svc_alarm_keypress_(std::string keys) {
    if (not_ready_("alarm_keypress"))
      return;
    // The keys may contain the access code; log length only.
    ESP_LOGI(TAG, "svc_alarm_keypress: %d key(s)", static_cast<int>(keys.length()));
    cmd_.keypress(keys, default_partition_);
  }

  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  void svc_alarm_keypress_partition_(std::string keys, int32_t partition) {
    if (not_ready_("alarm_keypress_partition"))
      return;
    ESP_LOGI(TAG, "svc_alarm_keypress_partition: %d key(s) partition=%d", static_cast<int>(keys.length()),
             static_cast<int>(partition));
    cmd_.keypress(keys, static_cast<int>(partition));
  }

  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  void svc_alarm_disarm_(std::string code, int32_t partition) {
    if (not_ready_("alarm_disarm"))
      return;
    ESP_LOGI(TAG, "svc_alarm_disarm: partition=%d", static_cast<int>(partition));
    cmd_.disarm(static_cast<int>(partition), code);
  }

  void svc_alarm_arm_home_(int32_t partition) {
    if (not_ready_("alarm_arm_home"))
      return;
    cmd_.arm_stay(static_cast<int>(partition));
  }

  void svc_alarm_arm_night_(int32_t partition) {
    if (not_ready_("alarm_arm_night"))
      return;
    cmd_.arm_night(static_cast<int>(partition));
  }

  void svc_alarm_arm_away_(int32_t partition) {
    if (not_ready_("alarm_arm_away"))
      return;
    cmd_.arm_away(static_cast<int>(partition));
  }

  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  void svc_alarm_trigger_panic_(std::string code, int32_t partition) {
    if (not_ready_("alarm_trigger_panic"))
      return;
    cmd_.trigger_panic(static_cast<int>(partition), code);
  }

  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  void svc_alarm_trigger_fire_(std::string code, int32_t partition) {
    if (not_ready_("alarm_trigger_fire"))
      return;
    cmd_.trigger_fire(static_cast<int>(partition), code);
  }

  void svc_set_zone_fault_(int32_t zone, bool fault) {
    if (not_ready_("set_zone_fault"))
      return;
    if (!zones_.is_emulated(zone)) {
      ESP_LOGW(TAG, "set_zone_fault: zone %d is not an emulated zone; ignored.", static_cast<int>(zone));
      return;
    }
    // Direct fast-path: publish to HA immediately without waiting for
    // the panel's ECP echo (FA expander or FB RF receiver packet).
    zones_.on_zone_direct(static_cast<uint8_t>(zone), fault);
    // ECP path: forward the fault to the panel so its alarm logic fires.
    zones_.send_emulated_fault(static_cast<uint8_t>(zone), fault, vistabus_);
  }

  // Send a check-in for an emulated RF zone.
  void svc_set_rf_zone_heartbeat_(int32_t zone, bool fault) {
    if (not_ready_("set_rf_zone_heartbeat"))
      return;
    if (!zones_.is_emulated(zone)) {
      ESP_LOGW(TAG, "set_rf_zone_heartbeat: zone %d is not an emulated zone; ignored.", static_cast<int>(zone));
      return;
    }
    ESP_LOGI(TAG, "svc_set_rf_zone_heartbeat: zone=%d fault=%d", static_cast<int>(zone), fault);
    zones_.send_rf_heartbeat(static_cast<uint8_t>(zone), fault, vistabus_);
  }

#ifdef DEBUG_RF_INJECT
  // Debug only (debug_rf_inject: true).  Send the panel one RF message with this serial and status byte: loops
  // 80/20/10/40, check-in 04, low battery 01.
  // The panel takes it as real: it can fault or restore the zone, and a check-in resets its supervision timer.
  void svc_debug_send_rf_message_(int32_t serial, int32_t status) {
    if (not_ready_("debug_send_rf_message"))
      return;
    if (!rfr_emulation_enabled_) {
      ESP_LOGW(TAG, "debug_send_rf_message: RF receiver emulation is off; nothing sent.");
      return;
    }
    if (serial <= 0 || serial > 0xFFFFF || status < 0 || status > 0xFF) {
      ESP_LOGW(TAG, "debug_send_rf_message: serial %d or status %d out of range; nothing sent.",
               static_cast<int>(serial), static_cast<int>(status));
      return;
    }
    ESP_LOGW(TAG, "debug_send_rf_message: injecting serial=%d status=0x%02X", static_cast<int>(serial),
             static_cast<unsigned>(status));
    vistabus_.send_rf_msg(static_cast<uint32_t>(serial), static_cast<uint8_t>(status));
  }
#endif

  // --- Receive task ---

  void process_receive_queue_(void *args);
  static void process_receive_queue_task_start(void *args);

#ifdef CC1101_RECEIVER
  // Applies messages from rf_direct_queue; see the .cpp.
  void rf_direct_task(void *args);
  static void rf_direct_task_start(void *args);
#endif

  // --- Collaborators (owned by value except dispatcher_) ---

  VistaBus vistabus_;
  ZoneManager zones_;
  PartitionManager partitions_;
  CommandWriter cmd_;  // holds refs to vistabus_ and partitions_
  AUIManager aui_;
  PacketDispatcher *dispatcher_{nullptr};  // created in setup()

#ifdef CC1101_RECEIVER
  CC1101Receiver *cc1101_receiver_{nullptr};

  void publish_rf_sensors();
  sensor::Sensor *rf_packet_age_sensor_{nullptr};
  sensor::Sensor *rf_overdue_count_sensor_{nullptr};
  sensor::Sensor *rf_restarts_sensor_{nullptr};
  sensor::Sensor *rf_reinits_sensor_{nullptr};
  int64_t last_rf_publish_us_{0};
#endif

  // OTA flash-safety guard — defined in vista_alarm.cpp to avoid
  // pulling ota_backend.h into headers compiled from subdirectories.
  struct OTAGuard;
  OTAGuard *ota_guard_{nullptr};

  // --- Sensors that belong to no partition ---

  VistaEcpTextSensor *lrr_sensor_{nullptr};
  VistaEcpTextSensor *rf_sensor_{nullptr};
  text_sensor::TextSensor *chksum_fail_sensor_{nullptr};
  uint32_t chksum_last_reported_{0};
  sensor::Sensor *unrecognized_sensor_{nullptr};
  uint32_t unrecognized_last_reported_{UINT32_MAX};  // so that the first pass publishes 0
  time::RealTimeClock *rtc_{nullptr};                // see set_time()

  // --- Configuration state set before setup() ---

  int rx_pin_{0};
  int tx_pin_{0};
  int uart1_{-1};
  int monitor_pin_{0};
  int uart2_{-1};
  bool invert_rx_{true};
  bool invert_monitor_{true};
  bool lrr_supervisor_{false};
  bool rfr_emulation_enabled_{false};
  uint8_t rfr_emulation_addr_{0};
  int default_partition_{1};
  uint8_t debug_{0};
  int64_t ttl_{30LL * 1000 * 1000};  // 30 s in µs

  // --- Runtime state ---

  TaskHandle_t process_receive_q_handle_{nullptr};
  int64_t last_connection_check_{0};
  std::atomic<bool> stop_requested_{false};  // set by stop(), read by both tasks
  TaskHandle_t caller_task_{nullptr};
  // Set true at the end of setup(); gates service calls (see not_ready()).
  bool ready_{false};
#ifdef CC1101_RECEIVER
  TaskHandle_t rf_direct_task_handle_{nullptr};
#endif

  static constexpr const char *TAG = "vista-alarm";
};

}  // namespace esphome::alarm_panel
