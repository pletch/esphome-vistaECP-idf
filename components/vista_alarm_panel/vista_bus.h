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

/*
The Vistabus class interfaces with the Ademco Vista Keybus via one (or optionally two) hardware UARTs on the ESP32
family devices. The primary RX / TX traffic (yellow / green wires) is collected in the first required UART via a
FreeRTOS Task that handles both data receipt and writing to the bus. If configured, a second FreeRTOS task is
instantiated to handle the second optional UART to receive additional data emitted to the bus on the TX (green wire)
associated with expansion devices such as RF wireless sensors.

Zone reports from physical expander modules are decoded from the monitor UART; relay modules are not handled.

Data is exchanged / exposed with calling application via separate FreeRTOS Queues.

Written by Tim Pletcher.
Date: 2-Feb-2025

*/

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "hal/uart_ll.h"
#include "esp_clk_tree.h"
#include "esp_private/periph_ctrl.h"
#include "soc/soc_caps.h"

#include <vector>
#include <memory>
#include "esphome/core/log.h"
#include "esphome/core/defines.h"
#include "helper_structs.h"
#include "helper_funcs.h"
#include "constants.h"

// Select the ECP protocol implementation at compile time.
// Vista20P handles modern 20P-series panels; VistaSE handles older SE-series panels.
#ifndef LEGACY_SE_PROTOCOL
class Vista20P;
#else
class VistaSE;
#endif

class VistaBus {
 public:
  VistaBus();
  ~VistaBus();

  // Initialize the primary UART (uartnum/rxpin/txpin) and optionally a
  // second monitor-only UART (extuartnum/monitorpin) for expansion-bus traffic.
  void begin(int uartnum, int rxpin, int txpin, int extuartnum = -1, int monitorpin = -1);

  // Software inversion of the receive lines, to match the interface hardware.
  // true (the default) suits interfaces whose RX / monitor path is
  // non-inverting -- the GPIO follows the bus wire, as on the reference
  // optocoupler and divider circuits.  false suits a path that inverts, such
  // as a common-emitter transistor stage ahead of a digital isolator.  TX is
  // always inverted: every supported driver turns on when its GPIO is high, so
  // an inverted TX keeps the driver off while the line idles.  Call before
  // begin().
  void set_line_inversion(bool invert_rx, bool invert_monitor) {
    invert_rx_ = invert_rx;
    invert_monitor_ = invert_monitor;
  }

  // Bus-side view of the RX pin.  The break / address-pulse handlers time the
  // panel's marks on the bus wire itself, so they read the level and arm edges
  // through these rather than on the raw GPIO, which is the wire's complement
  // when invert_rx is false.
  bool rx_bus_high() const { return (gpio_get_level(rx_pin) != 0) == invert_rx_; }
  gpio_int_type_t rx_bus_rising_edge() const { return invert_rx_ ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE; }
  gpio_int_type_t rx_bus_falling_edge() const { return invert_rx_ ? GPIO_INTR_NEGEDGE : GPIO_INTR_POSEDGE; }

  // Signal both tasks to shut down and wait for them to exit before deleting
  // the UART drivers.  Returns true when the shutdown is complete.
  bool stop();

  // Suspend / resume both UART tasks around flash-cache-disabling events
  // (OTA writes).  Safe to call from any task context; no-ops if the task
  // handles are null.
  void suspend_monitor() {
    if (monitor_rx_task_Handle) {
      vTaskSuspend(monitor_rx_task_Handle);
      taskYIELD();
    }
  }
  void suspend_rx_tx() {
    if (rx_tx_task_Handle) {
      vTaskSuspend(rx_tx_task_Handle);
      taskYIELD();
    }
  }
  void resume_tasks() {
    if (rx_tx_task_Handle)
      vTaskResume(rx_tx_task_Handle);
    if (monitor_rx_task_Handle)
      vTaskResume(monitor_rx_task_Handle);
  }

  // Queue a keypad-command payload for transmission.  The payload is treated
  // as raw bytes (not a C-string) so the full 'size' bytes are copied via
  // memcpy.  type=1 indicates a normal keypad write.
  bool write(const char *data_to_write, int size, int keypadaddress, int sequence);

  // Queue a pre-encoded hex payload for direct transmission without further
  // protocol encoding.  type=0 bypasses the normal encoding path.
  bool writedirect(const char *hex_data_to_write, int size, int keypadaddress, int sequence);

  // Unblock a task waiting in read_packet(), from any task.  It gets an empty
  // packet of type -1.
  void wake_receiver();

  // Returns true if a valid panel data frame was received within the last 30 s.
  bool connected() const;

  // Dequeue one received packet from receiveQueue.  If with_delay is true the
  // call blocks indefinitely until a packet arrives; otherwise it returns
  // immediately with false if the queue is empty.
  bool read_packet(char *data, int &len, int &type, int &src, bool with_delay = false);

  // Enable / disable emulation of a Long-Range Radio (LRR) reporting module.
  void emulate_lrr(bool enabled);

  // Register a zone number so the bus driver will emulate the zone-expander
  // module that owns that zone.
  void add_emulated_expander(uint8_t zone);

  // Enable emulation of an RF receiver at the given keybus address.
  void emulate_rfr(uint8_t address);

  // Set or clear the status bit (zone open/closed) for a zone on its emulated
  // expander and notify the panel via the deviceMsgQueue.
  void set_zone_status_bit(uint8_t zone, bool open);

  // Forward an RF sensor message (identified by serial number and message
  // byte) to the panel through the emulated RF receiver.
  void send_rf_msg(uint32_t serial, uint8_t msg);

  // True while an expander or RF message is queued for delivery to the panel.
  //
  // Those relays are the only way the panel learns the state of a zone whose
  // sensor it cannot hear itself, so they are functionally required and must
  // not be made to wait.  requestF1() and writedirect() share one outgoing
  // slot, so anything optional that writes to the bus should check this first
  // and defer.
  bool device_msg_pending() const { return deviceMsgQueue != nullptr && uxQueueMessagesWaiting(deviceMsgQueue) > 0; }

  // --- FreeRTOS inter-task communication handles ---
  // uartevtQueue  – fed by the ESP-IDF UART ISR; consumed by handle_UART_events().
  // sendQueue     – commands queued by the application for transmission.
  // receiveQueue  – decoded packets delivered to the application via read_packet().
  // deviceMsgQueue– pending expander / RF device notifications waiting for an F1 poll slot.
  //                 Carries two message families distinguished by DeviceMsg::address:
  //                   expander (setZoneStatusBit): address 7-11 (1 on legacy SE),
  //                                                source = zone number
  //                   RF       (send_rf_msg):        address = emulated RF receiver,
  //                                                source = 20-bit sensor serial
  //
  //                 Consumers (quick_decodeFA / quick_decodeFB) take the head
  //                 without inspecting its address, which is safe because the
  //                 head is always the message the current exchange is for:
  //                   - rx_tx_task only nudges when the queue is non-empty, and
  //                     takes the nudge address from the peeked head.
  //                   - Only one nudge is outstanding at a time (gated on
  //                     !req_to_send), and mark_pulse asserts just that address.
  //                   - The panel does not queue requests: it always answers a
  //                     nudge with an FA/FB 0xF1 grant for that device, and only
  //                     ever sends 0xF1 in response to one.  Supervision polls
  //                     (FA 0xF7, FB 0x60/0x81/0x82) do not touch this queue.
  //                   - Single-consumer: every dequeue happens on rx_tx_task.
  //                 So no interleaving can put another device's message at the
  //                 head mid-exchange, and address filtering is unnecessary.
  // rf_direct_queue – RfDirectMsg items posted by CC1101Receiver for the fast
  //                   direct-to-HA path; consumed by VistaESPHome::rf_direct_task().
  QueueHandle_t uartevtQueue;
  QueueHandle_t sendQueue;
  QueueHandle_t receiveQueue;
  QueueHandle_t deviceMsgQueue;
  QueueHandle_t rf_direct_queue;

  // Task handles used to track task lifecycle; set to nullptr on exit so
  // stop() can detect when each task has finished.
  TaskHandle_t rx_tx_task_Handle;
  TaskHandle_t monitor_rx_task_Handle;

  uart_port_t uart_num;      // Primary UART (keypad RX+TX).
  uart_port_t ext_uart_num;  // Secondary (monitor) UART for expansion-bus traffic.
  gpio_num_t rx_pin;         // Primary UART RX gpio.

  // --- fast line-rate switching for the 2400-baud FA/FB preamble ---
  //
  // Byte 0 of an FA/FB frame is clocked at 2400 and bytes 1-4 at 4800, so the
  // divider has to be back at 4800 before the panel starts byte 1.  That
  // start bit follows byte 0's stop bits with only about one bit time
  // (208 us) of slack, and uart_set_baudrate() spends a meaningful part of
  // that budget: it queries the clock source and performs a 32-bit division
  // on every call, with nothing stopping an interrupt landing in the middle.
  // If the divider is still wrong when byte 1's start bit is sampled the
  // receiver mis-qualifies the edge and the byte reads back shifted one bit
  // position -- 0x02 comes out as 0x81 with a parity error but no framing
  // error, which is exactly the corruption seen on the bus.
  // Resolved once by cache_baud_clock() and reused on every switch.  Skipping
  // that lookup is the entire optimization: the register writes were never the
  // expensive part of uart_set_baudrate() -- esp_clk_tree_src_get_freq_hz() is.
  uint32_t baud_sclk_freq{0};

  // Arms the fast path.  False leaves set_baud_fast() on the driver call, which
  // is correct on every target and merely slower.
  bool baud_fast_valid{false};

  // One frequency serves both UARTs: init_uart() configures every port from the
  // same uart_config_t with source_clk = UART_SCLK_DEFAULT.  If a port is ever
  // given a different source_clk this needs to become a per-port cache.

  // Guards the register replay below.  The task already runs at
  // configMAX_PRIORITIES - 1, so no other task can preempt it; interrupts are
  // the only remaining source of delay, and a critical section is the only
  // thing that masks those.
  portMUX_TYPE baud_mux = portMUX_INITIALIZER_UNLOCKED;

  // Resolve the UART source-clock frequency.  Called once from begin(), when
  // nothing is time-critical.
  void cache_baud_clock();

  // Switch the primary UART between the two ECP line rates by replaying a
  // cached register image: a pair of stores, short enough to sit inside a
  // critical section so no interrupt can widen the window.
  //
  // Both images are captured from a live, correctly configured UART, so the
  // clock-source selection they carry is by construction the one already in
  // use and only the divider fields differ between them.  Snapshotting whole
  // registers rather than recomputing the divider keeps this free of any
  // assumption about field layout that an IDF bump could invalidate.
  inline void set_baud_fast(uart_port_t port, bool standard) {
    if (!baud_fast_valid) {
      // Clock never resolved.  Correctness first: fall back to the driver.
      uart_set_baudrate(port, standard ? K_ECP_BAUD_STANDARD : K_ECP_BAUD_LEGACY);
      return;
    }

    const uint32_t baud = standard ? K_ECP_BAUD_STANDARD : K_ECP_BAUD_LEGACY;

    portENTER_CRITICAL(&baud_mux);
    // On parts whose UART clock divider sits in a clock controller shared
    // with other peripherals (SOC_PERIPH_CLK_CTRL_SHARED: only the ESP32-P4
    // as of IDF 6.1), the write must hold the RCC lock.  Elsewhere it needs
    // none.  This is what IDF 5.x's HP_UART_SRC_CLK_ATOMIC() expanded to;
    // IDF 6 removed that macro and its header, so it is spelled out here.
    // Nesting the RCC lock inside baud_mux is safe: nothing else ever takes
    // baud_mux, so there is no lock-ordering pair to invert.
#if SOC_PERIPH_CLK_CTRL_SHARED
    PERIPH_RCC_ATOMIC() { uart_ll_set_baudrate(UART_LL_GET_HW(port), baud, baud_sclk_freq); }
#else
    uart_ll_set_baudrate(UART_LL_GET_HW(port), baud, baud_sclk_freq);
#endif
    portEXIT_CRITICAL(&baud_mux);
  }

  // Convenience overload for the primary keypad UART, which is what almost
  // every call site means.
  inline void set_baud_fast(bool standard) { set_baud_fast(uart_num, standard); }

  bool LRRemulation;  // True when an LRR module is being emulated.
  bool EXPemulation;  // True when at least one zone-expander is being emulated.
  bool RFRemulation;  // True when an RF receiver is being emulated.

  // Represents a single emulated zone-expander module.
  // zone_status_bits – per-zone open/closed status; bit set = zone open (faulted),
  //                    bit cleared = zone closed (secure).  Sent as the first data
  //                    byte of the F7 poll response.
  // supervision_bits – per-zone supervision (EOL resistor) status; bit cleared during
  //                    enrollment via add_emulated_expander() to signal "supervised /
  //                    EOL OK"; sent as the second data byte of the F7 poll response.
  struct EmulatedExpander {
    uint8_t address{0};
    char zone_status_bits{0};
    char supervision_bits{0xFF};
  };

  std::vector<EmulatedExpander> emulated_expanders{};

  // Look up an emulated expander by its keybus address; returns nullptr if
  // no expander with that address has been registered.
  EmulatedExpander *get_expander(uint8_t address);

  EmulatedRFReceiver emulated_rf_receiver;

 private:
// Owning handle to the active ECP protocol handler (Vista20P or VistaSE),
// which decodes/encodes all panel wire-format packets.  Destroyed automatically
// with the VistaBus; ~VistaBus() is defined in vista_bus.cpp where the concrete
// type is complete, so the unique_ptr can be deleted there.
#ifndef LEGACY_SE_PROTOCOL
  std::unique_ptr<Vista20P> vprotocol_;
#else
  std::unique_ptr<VistaSE> vprotocol_;
#endif

  static constexpr const char *TAG = "vista-bus";
  gpio_num_t tx_pin_;          // Primary UART TX gpio.
  gpio_num_t monitor_pin_;     // RX-only gpio for the expansion-bus monitor UART.
  bool invert_rx_{true};       // See set_line_inversion().
  bool invert_monitor_{true};  // See set_line_inversion().
  // Written by rx_tx_task, read by other tasks and the main loop.
  std::atomic<bool> panel_connected_{false};  // Becomes false if no data arrives for 30 s.
  // Set by stop() on the caller's task; the bus tasks exit their loops on it.
  std::atomic<bool> stop_requested_{false};

  // Static trampoline functions required by xTaskCreate (which takes a plain
  // function pointer).  Each casts the void* arg back to VistaBus* and
  // delegates to the corresponding member function.
  static void rx_tx_task_start(void *args);
  static void monitor_rx_task_start(void *args);

  // Primary task: processes UART events, dispatches received panel frames,
  // and sends queued keypad commands.  Runs at the highest FreeRTOS priority.
  void rx_tx_task_(void *args);

  // Secondary task: reads expansion-bus traffic from the monitor UART and
  // dispatches it for RF / expander decoding.
  void monitor_rx_task_(void *args);

  // Build a type-2 (pulse-only) SendPacket for the given keybus address and
  // push it onto sendQueue.  Used to solicit an F1 response from a device.
  void request_f1_(uint8_t address);

  int64_t last_data_received_ = 0;  // esp_timer timestamp of last received byte.
  int64_t request_f1_time_ = 0;     // Timestamp of last F1 poll request; rate-limits polls.

  // Debug helper (compiled only when DEBUG_PULSE is defined): uses the RMT
  // peripheral to capture and log the raw pulse widths on rx_pin.
  void capture_pulse_pattern_(gpio_num_t rx_pin);

  // Configure an ESP-IDF UART driver for ECP-bus operation: 4800 baud, 8E2,
  // RX inverted when invert_rx is set, TX always inverted if a tx_pin is
  // provided.  When tx_pin == -1 the port is installed in RX-only mode (no
  // event queue).
  void init_uart_(uart_port_t u_n, gpio_num_t rx_pin, gpio_num_t tx_pin, bool invert_rx);
};
