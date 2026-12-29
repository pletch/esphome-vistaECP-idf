// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "vista_bus.h"
#include <cinttypes>
#include "constants.h"
#include "expander_map.h"

// Select the matching ECP protocol implementation.
#ifndef LEGACY_SE_PROTOCOL
#include "ecp_prot_vista20P.h"
#else
#include "ecp_prot_vistaSE.h"
#endif

// RMT capture is only compiled in when pulse-width debugging is requested.
#ifdef DEBUG_PULSE
#include "driver/rmt_rx.h"
#endif

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

VistaBus::VistaBus() {
  // Instantiate the correct protocol handler for this build.
  // The protocol object is given a back-reference to this VistaBus so it
  // can access the queues and GPIO information it needs.
#ifndef LEGACY_SE_PROTOCOL
  vprotocol_ = std::make_unique<Vista20P>(*this);
#else
  vprotocol_ = std::make_unique<VistaSE>(*this);
#endif

  // Pre-allocate the inter-task queues so they are ready before begin() is
  // called.  Queue depths are chosen to hold a small burst without blocking
  // the real-time UART task.
  this->receiveQueue = xQueueCreate(K_RECEIVE_QUEUE_DEPTH, sizeof(ReceivedPacket));    // app reads decoded frames here
  this->sendQueue = xQueueCreate(K_SEND_QUEUE_DEPTH, sizeof(SendPacket));              // app posts commands here
  this->deviceMsgQueue = xQueueCreate(K_DEVICE_MSG_QUEUE_DEPTH, sizeof(DeviceMsg));    // expander/RF notifications
  this->rf_direct_queue = xQueueCreate(K_RF_DIRECT_QUEUE_DEPTH, sizeof(RfDirectMsg));  // fast direct-to-HA RF path

  this->rx_tx_task_Handle = nullptr;
  this->monitor_rx_task_Handle = nullptr;
  this->uartevtQueue = nullptr;
  this->panel_connected_ = false;
  this->stop_requested_ = false;
  this->LRRemulation = false;
  this->EXPemulation = false;
  this->RFRemulation = false;
}

VistaBus::~VistaBus() {
  // If the UART task is still running, request a clean shutdown first so
  // the UART driver is not deleted while the task is using it.
  if (this->rx_tx_task_Handle != nullptr)
    stop();

  vQueueDelete(this->receiveQueue);
  vQueueDelete(this->sendQueue);
  vQueueDelete(this->deviceMsgQueue);
  if (this->rf_direct_queue != nullptr)
    vQueueDelete(this->rf_direct_queue);

  // vprotocol_ is a unique_ptr: it is destroyed automatically after this body
  // returns.  stop() above has already shut down the task that uses it, so the
  // handler is still valid throughout this destructor.
}

// ---------------------------------------------------------------------------
// begin() / stop()
// ---------------------------------------------------------------------------

void VistaBus::begin(int uartnum, int rxpin, int txpin, int extuartnum, int monitorpin) {
  this->uart_num = static_cast<uart_port_t>(uartnum);
  this->rx_pin = static_cast<gpio_num_t>(rxpin);
  this->tx_pin_ = static_cast<gpio_num_t>(txpin);
  this->ext_uart_num = static_cast<uart_port_t>(extuartnum);
  this->monitor_pin_ = static_cast<gpio_num_t>(monitorpin);

  // Abort early if queue memory was not allocated (e.g. heap exhaustion).
  if (this->receiveQueue == nullptr || this->sendQueue == nullptr || this->deviceMsgQueue == nullptr ||
      this->rf_direct_queue == nullptr) {
    ESP_LOGE(TAG, "Memory for task queues was not allocated. Aborting!");
    return;
  }

  // Initialize the primary UART for bidirectional ECP keypad traffic.
  init_uart_(this->uart_num, this->rx_pin, this->tx_pin_, this->invert_rx_);

  // The primary RX/TX task runs at the highest possible FreeRTOS priority so
  // it can respond to panel poll cycles without being pre-empted.
  //
  // Deliberately NOT pinned.  Pinning it to core 1 was tried and made frame
  // corruption dramatically worse: the UART driver's interrupt is installed by
  // init_uart() above, which runs on the caller's core (core 0), so pinning the
  // consumer to core 1 put a cross-core wakeup on the path of every single UART
  // event.  Leaving the task unpinned lets the scheduler keep it with its
  // interrupt.  Do not "optimize" this without measuring frame failure rate.
  // Capture the register image of each ECP line rate now, while nothing is
  // time-critical, so the preamble handler can switch rates with two stores.
  cache_baud_clock();

  xTaskCreate(rx_tx_task_start, "uart_rx_tx_task", K_UART_RX_TX_TASK_STACK_SIZE, (void *) this,
              configMAX_PRIORITIES - 1, &this->rx_tx_task_Handle);

  // The optional monitor UART listens on the expansion bus (TX / green wire)
  // to capture RF receiver and wireless sensor data.  It runs at a lower
  // priority because it is receive-only and not timing-critical.
  if (this->monitor_pin_ != -1) {
    // tx_pin == -1 tells init_uart to install in RX-only mode.
    init_uart_(this->ext_uart_num, this->monitor_pin_, static_cast<gpio_num_t>(-1), this->invert_monitor_);
    xTaskCreate(monitor_rx_task_start, "uart_monitor_rx_task", K_UART_MONITOR_TASK_STACK_SIZE, (void *) this,
                configMAX_PRIORITIES - 10, &this->monitor_rx_task_Handle);
  }
}

bool VistaBus::stop() {
  this->stop_requested_ = true;

  // Wake monitor_rx_task so it can observe stop_requested.  Where it is parked
  // depends on the protocol: the SE handler blocks on a task notification, and
  // the Vista20P handler now does the same, while both fall back to a read on
  // ext_uart_num.  Notify it directly and also write a byte on uart_num -- the
  // ECP bus wires tx_pin (uart_num's output) and monitor_pin (ext_uart_num's
  // input) to the same shared green wire, so the write unblocks a parked read.
  // Either path is enough on its own; sending both keeps this independent of
  // which protocol handler is compiled in.
  char tmp[1] = {static_cast<char>(0xFF)};
  while (monitor_rx_task_Handle != nullptr) {
    TaskHandle_t mon = monitor_rx_task_Handle;
    if (mon != nullptr)
      xTaskNotify(mon, 0, eSetValueWithOverwrite);
    uart_write_bytes(this->uart_num, tmp, 1);
    vTaskDelay(pdMS_TO_TICKS(500));
  }

  // Wait for the primary task to exit its loop and clear its handle.
  while (rx_tx_task_Handle != nullptr)
    vTaskDelay(pdMS_TO_TICKS(20));

  uart_driver_delete(this->uart_num);
  if (this->monitor_pin_ != -1)
    uart_driver_delete(this->ext_uart_num);

  // Post a sentinel packet (type == -1) so any caller blocked in
  // read_packet(with_delay=true) unblocks and can detect the shutdown.
  ReceivedPacket sentinel{};
  sentinel.type = -1;
  xQueueSend(this->receiveQueue, &sentinel, pdMS_TO_TICKS(100));

  return true;
}

// ---------------------------------------------------------------------------
// Application-facing write helpers
// ---------------------------------------------------------------------------

// Queue a keypad command for the rx_tx_task to transmit.
// type == 1 → the protocol layer will encode the payload before sending.
bool VistaBus::write(const char *data_to_write, int size, int keypadaddress, int sequence) {
  SendPacket sendpkt;
  if (size > 24)
    size = 24;
  memcpy(sendpkt.payload, data_to_write, static_cast<size_t>(size));
  sendpkt.keypadaddress = keypadaddress;
  sendpkt.type = 1;
  sendpkt.size = size;
  sendpkt.sequence = static_cast<char>(sequence);
  return xQueueSend(sendQueue, &sendpkt, 0) == pdPASS;
}

// Queue a pre-encoded (hex) payload for direct transmission.
// type == 0 → bypasses the protocol encoding step.
bool VistaBus::writedirect(const char *hex_data_to_write, int size, int keypadaddress, int sequence) {
  SendPacket sendpkt;
  if (size > 24)
    return false;
  memcpy(sendpkt.payload, hex_data_to_write, static_cast<size_t>(size));
  sendpkt.keypadaddress = keypadaddress;
  sendpkt.type = 0;
  sendpkt.size = size;
  sendpkt.sequence = static_cast<char>(sequence);
  return xQueueSend(sendQueue, &sendpkt, 0) == pdPASS;
}

void VistaBus::wake_receiver() {
  ReceivedPacket sentinel{};
  sentinel.type = -1;
  // A full queue needs no sentinel: the receiver has packets to wake for.
  xQueueSend(this->receiveQueue, &sentinel, 0);
}

bool VistaBus::send_pending() const {
  return uxQueueMessagesWaiting(sendQueue) > 0 || (vprotocol_ != nullptr && vprotocol_->req_to_send);
}

bool VistaBus::connected() const { return this->panel_connected_; }

void VistaBus::emulate_lrr(bool enabled) { LRRemulation = enabled; }

// ---------------------------------------------------------------------------
// DEBUG_PULSE helper — captures raw keybus pulse timings via the RMT peripheral
// ---------------------------------------------------------------------------

#ifdef DEBUG_PULSE
// ISR callback: fires when the RMT receiver has finished capturing a symbol
// sequence.  Posts the event data to receive_queue so the task can log it.
static bool rmt_rx_done_callback(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *edata, void *user_data) {
  BaseType_t high_task_wakeup = pdFALSE;
  QueueHandle_t receive_queue = (QueueHandle_t) user_data;
  xQueueSendFromISR(receive_queue, edata, &high_task_wakeup);
  return high_task_wakeup == pdTRUE;
}

// Capture one burst of RMT symbols on rx_pin and log the low/high durations
// in microseconds.  Resolution is 1 MHz (1 µs per tick).  The input is
// inverted to match the UART's RX inversion (see set_line_inversion()).
void VistaBus::capture_pulse_pattern_(gpio_num_t rx_pin) {
  rmt_channel_handle_t rx_chan = nullptr;
  rmt_rx_channel_config_t rx_chan_config = {.gpio_num = rx_pin,
                                            .clk_src = RMT_CLK_SRC_DEFAULT,
                                            .resolution_hz = 1 * 1000 * 1000,
                                            .mem_block_symbols = 64,
                                            .intr_priority = 0,
                                            .flags = {
                                                .invert_in = this->invert_rx_,
                                                .with_dma = false,
                                            }};
  ESP_ERROR_CHECK(rmt_new_rx_channel(&rx_chan_config, &rx_chan));

  QueueHandle_t receive_queue = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
  ESP_ERROR_CHECK(rmt_enable(rx_chan));

  rmt_rx_event_callbacks_t cbs = {.on_recv_done = rmt_rx_done_callback};
  ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(rx_chan, &cbs, receive_queue));

  rmt_receive_config_t receive_config = {.signal_range_min_ns = 2000,      // ignore glitches < 2 µs
                                         .signal_range_max_ns = 20000000,  // end-of-packet idle > 20 ms
                                         .flags = {.en_partial_rx = false}};

  rmt_symbol_word_t raw_symbols[64];
  ESP_ERROR_CHECK(rmt_receive(rx_chan, raw_symbols, sizeof(raw_symbols), &receive_config));

  rmt_rx_done_event_data_t rx_data;
  xQueueReceive(receive_queue, &rx_data, portMAX_DELAY);
  ESP_LOGI(TAG, "Received %d symbols", rx_data.num_symbols);
  for (int i = 0; i < rx_data.num_symbols; i++) {
    ESP_LOGI(TAG, "Low(us): %05d  High(us): %05d", rx_data.received_symbols[i].duration0,
             rx_data.received_symbols[i].duration1);
  }

  ESP_ERROR_CHECK(rmt_disable(rx_chan));
  ESP_ERROR_CHECK(rmt_del_channel(rx_chan));
  vQueueDelete(receive_queue);
}
#endif

// ---------------------------------------------------------------------------
// read_packet — application-facing receive
// ---------------------------------------------------------------------------

// Dequeue one decoded panel packet and unpack it into the caller's buffers.
// Returns false if no packet was available (non-blocking) or if the queue
// receive failed (blocking path should not return false unless reset).
bool VistaBus::read_packet(char *data, int &len, int &type, int &src, bool with_delay) {
  ReceivedPacket pkt{};
  const bool result = with_delay ? xQueueReceive(this->receiveQueue, &pkt, portMAX_DELAY) == pdPASS
                                 : xQueueReceive(this->receiveQueue, &pkt, 0) == pdPASS;

  if (result) {
    // Clamp defensively: pkt.size is an int written by a dozen dispatch
    // handlers, and a negative or oversized value here would become an
    // unbounded write into the caller's buffer.  Callers pass a buffer at
    // least as large as ReceivedPacket::payload.
    int n = pkt.size;
    if (n < 0)
      n = 0;
    if (n > static_cast<int>(sizeof(pkt.payload)))
      n = static_cast<int>(sizeof(pkt.payload));

    memcpy(data, pkt.payload, static_cast<size_t>(n));
    len = n;
    type = pkt.type;
    src = pkt.source;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// init_uart — hardware UART configuration for ECP-bus operation
// ---------------------------------------------------------------------------

// The Ademco ECP keybus runs at 4800 baud, 8 data bits, even parity, 2 stop
// bits.  The bus wires carry the UART signal inverted, so an interface whose
// receive path follows the wire needs RX inverted in the UART peripheral
// (invert_rx); one whose receive path already inverts does not.  TX is always
// inverted, which keeps the line driver off while the UART idles.
// When tx_pin == -1 the port is RX-only (no event queue, no TX inversion).
void VistaBus::init_uart_(uart_port_t u_n, gpio_num_t rx_pin, gpio_num_t tx_pin, bool invert_rx) {
  const uart_config_t uart_config = {.baud_rate = static_cast<int>(K_ECP_BAUD_STANDARD),
                                     .data_bits = UART_DATA_8_BITS,
                                     .parity = UART_PARITY_EVEN,
                                     .stop_bits = UART_STOP_BITS_2,
                                     .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                                     .rx_flow_ctrl_thresh = 0,
                                     .source_clk = UART_SCLK_DEFAULT,
                                     .flags = {}};

  // ESP_INTR_FLAG_IRAM keeps the UART ISR resident in IRAM so it still runs
  // while the flash cache is disabled by an SPI flash write.  Without it the
  // handler is masked for the whole of an NVS commit -- tens of milliseconds,
  // or better than ten byte times at 4800 baud -- during which no UART events
  // are posted and an in-progress frame read times out and returns short.
  //
  // Requires CONFIG_UART_ISR_IN_IRAM; uart_driver_install() returns
  // ESP_ERR_INVALID_ARG otherwise.  The component's __init__.py sets that
  // sdkconfig option, so the two cannot drift apart.
  const int intr_alloc_flags = ESP_INTR_FLAG_IRAM;

  // RX-only mode: install without a TX buffer or event queue.
  // Full duplex mode: install with an event queue so the task can react to
  // UART_DATA and UART_BREAK events from the ISR.
  if (static_cast<int>(tx_pin) == -1) {
    ESP_ERROR_CHECK(uart_driver_install(u_n, K_RX_BUF_SIZE + 8, 0, 0, nullptr, intr_alloc_flags));
  } else {
    ESP_ERROR_CHECK(
        uart_driver_install(u_n, K_RX_BUF_SIZE + 8, 0, K_UART_EVENT_QUEUE_DEPTH, &uartevtQueue, intr_alloc_flags));
  }

  ESP_ERROR_CHECK(uart_param_config(u_n, &uart_config));
  ESP_ERROR_CHECK(uart_set_pin(u_n, tx_pin, rx_pin, -1, -1));

  // Trigger a UART_DATA event after 2 symbol-times of silence — this provides
  // the inter-byte gap detection used to delimit ECP frames.
  ESP_ERROR_CHECK(uart_set_rx_timeout(u_n, 2));

  // Fire the TX-empty interrupt as soon as the FIFO has one byte of headroom,
  // giving the protocol handler the earliest possible notification that the
  // bus is free to transmit again.
  ESP_ERROR_CHECK(uart_set_tx_empty_threshold(u_n, 1));
  ESP_ERROR_CHECK(uart_enable_rx_intr(u_n));

  if (static_cast<int>(tx_pin) == -1) {
    // Monitor-only port: single-byte RX threshold, RX inversion as configured.
    ESP_ERROR_CHECK(uart_set_rx_full_threshold(u_n, 1));
    ESP_ERROR_CHECK(uart_set_line_inverse(u_n, invert_rx ? UART_SIGNAL_RXD_INV : UART_SIGNAL_INV_DISABLE));
  } else {
    // Full-duplex port: TX always inverted, RX inversion as configured.
    ESP_ERROR_CHECK(uart_set_rx_full_threshold(u_n, 1));
    ESP_ERROR_CHECK(
        uart_set_line_inverse(u_n, UART_SIGNAL_TXD_INV | (invert_rx ? UART_SIGNAL_RXD_INV : UART_SIGNAL_INV_DISABLE)));
    ESP_ERROR_CHECK(uart_enable_tx_intr(u_n, 1, 0));
  }
}

// Resolve the UART source-clock frequency once, so set_baud_fast() does not have
// to on every switch.
//
// That lookup -- esp_clk_tree_src_get_freq_hz() -- is the expensive part of
// uart_set_baudrate(); the register writes never were.  With the frequency
// cached, uart_ll_set_baudrate() does the rest, which keeps every per-target
// detail (where the prescaler lives, whether the divider needs a sync handshake)
// inside the HAL rather than in this component.
//
// Each rate is probed through the driver first: that proves it is achievable on
// this clock and leaves the port at K_ECP_BAUD_STANDARD, where init_uart() put it
// and where the bus rests between FA/FB preambles.
//
// CAUTION: the cached frequency is only valid for the UART source clock in
// effect when it was resolved.  This is safe today because the build fixes the
// CPU at 240 MHz with CONFIG_PM_ENABLE off, so the source clock never moves.  If
// dynamic frequency scaling is ever enabled, re-run this after any clock change
// or the 2400-baud preamble will be sampled at the wrong rate.
void VistaBus::cache_baud_clock() {
  if (uart_set_baudrate(this->uart_num, K_ECP_BAUD_LEGACY) != ESP_OK) {
    ESP_LOGW(TAG, "could not set %u baud; fast rate switching disabled", static_cast<unsigned>(K_ECP_BAUD_LEGACY));
    uart_set_baudrate(this->uart_num, K_ECP_BAUD_STANDARD);
    return;
  }
  if (uart_set_baudrate(this->uart_num, K_ECP_BAUD_STANDARD) != ESP_OK) {
    ESP_LOGW(TAG, "could not restore %u baud; fast rate switching disabled",
             static_cast<unsigned>(K_ECP_BAUD_STANDARD));
    return;
  }

  uint32_t sclk_freq = 0;
  if (esp_clk_tree_src_get_freq_hz(static_cast<soc_module_clk_t>(UART_SCLK_DEFAULT),
                                   ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &sclk_freq) != ESP_OK ||
      sclk_freq == 0) {
    ESP_LOGW(TAG, "could not resolve UART source clock; fast rate switching disabled");
    return;
  }

  this->baud_sclk_freq = sclk_freq;
  this->baud_fast_valid = true;
  ESP_LOGD(TAG, "ECP baud switching armed: sclk=%lu Hz", static_cast<unsigned long>(sclk_freq));
}

// See the declaration in vista_bus.h.
void VistaBus::set_baud_fast(uart_port_t port, bool standard) {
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

// ---------------------------------------------------------------------------
// rx_tx_task — primary FreeRTOS task
// ---------------------------------------------------------------------------

// This is the heart of the bus driver.  It runs at the highest FreeRTOS
// priority and handles the ECP panel's rigid polling schedule:
//
//  1. Device messages: if the deviceMsgQueue holds a pending expander or RF
//     notification and no transmission is already in progress, a type-2
//     "pulse" (F1 poll) is sent to the target device to open a reply window.
//     Messages older than K_DEVICE_MSG_MAX_WAIT_US (20 s) are discarded.
//
//  2. Stop detection: once the monitor task has also exited the loop can
//     safely break and the task deletes itself.
//
//  3. Connection watchdog: if no data is received for 30 s the panel is
//     marked disconnected.
//
//  4. Protocol dispatch: check_send_Q arms the next outgoing packet if one
//     is queued, then handle_UART_events blocks briefly on the UART event
//     queue and returns any byte received during that window.  The received
//     byte is used to route to the appropriate dispatchFx() handler.
void VistaBus::rx_tx_task_(void *args) {
  // Configure the RX GPIO for any-edge interrupts.  The protocol layer uses
  // this to detect the start-of-frame pulse that precedes each panel packet.
  gpio_config_t io_conf = {
      .pin_bit_mask = static_cast<uint64_t>(1ULL << this->rx_pin),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_ANYEDGE,
  };

  gpio_config(&io_conf);
  (void) gpio_install_isr_service(0);  // no-op if already installed

  SendPacket pkt_to_send;
  while (true) {
    // --- Device message / F1 poll handling ---
    // If there is a pending device message (expander fault or RF sensor
    // event) and the bus is idle, send an F1 poll to the target device.
    // Rate-limit to one poll per K_PULSE_CYCLE_PERIOD ms to avoid bus
    // collisions with back-to-back polls.
    if (uxQueueMessagesWaiting(deviceMsgQueue) && !vprotocol_->req_to_send &&
        (esp_timer_get_time() - request_f1_time_ > K_PULSE_CYCLE_PERIOD * 1000)) {
      DeviceMsg q_msg;
      xQueuePeek(deviceMsgQueue, &q_msg, pdMS_TO_TICKS(0));
      if (esp_timer_get_time() - q_msg.time < K_DEVICE_MSG_MAX_WAIT_US) {
        request_f1_(q_msg.address);
        request_f1_time_ = esp_timer_get_time();
      } else {
        // Message has waited K_DEVICE_MSG_MAX_WAIT_US with no F1 window — drop it.
        xQueueReceive(deviceMsgQueue, &q_msg, pdMS_TO_TICKS(0));
        ESP_LOGE(TAG,
                 "Dropping msg for device at address %d — no F1 window in %llu s. "
                 "The panel now holds a stale state for this device until it "
                 "next reports.",
                 q_msg.address, static_cast<unsigned long long>(K_DEVICE_MSG_MAX_WAIT_US / 1000000));
      }
    }

    // --- Stop check ---
    // Only exit after the monitor task has already shut down; this ensures
    // the monitor task can still unblock via the sentinel byte written by stop().
    if (this->stop_requested_ && monitor_rx_task_Handle == nullptr) {
      this->panel_connected_ = false;
      break;
    }

    // --- Connection watchdog ---
    // The panel sends data every ~250 ms.  If 30 s elapse with nothing
    // received, assume the panel is powered off or disconnected.
    const int64_t now = esp_timer_get_time();
    if (now - last_data_received_ > 30LL * 1000 * 1000)
      this->panel_connected_ = false;

#ifdef DEBUG_PULSE
    // Capture a single burst of RMT pulse data after 60 s of operation
    // to allow the bus to stabilize before sampling.
    if (now > 60LL * 1000 * 1000) {
      ESP_LOGE(TAG, "Collecting pulse pattern at %lld", now);
      capture_pulse_pattern_(this->rx_pin);
      vTaskDelay(10);
      continue;
    }
#endif

    // --- Protocol handling ---
    // check_send_Q: if a SendPacket is ready and the bus timing allows,
    // move it into pkt_to_send so handle_UART_events can transmit it.
    vprotocol_->check_send_q(pkt_to_send);

    // handle_UART_events: processes one UART event (data / break / timeout)
    // and returns the number of bytes received (always 0 or 1 for ECP).
    // Also manages the TX state machine, sending pkt_to_send when the bus
    // grants a transmission window.
    uint8_t buf[1];
    const int rx_bytes = vprotocol_->handle_uart_events(pkt_to_send, buf);

    if (rx_bytes) {
      this->panel_connected_ = true;
      last_data_received_ = esp_timer_get_time();

      // A type-2 send is a pulse-only marker (no data bytes).  Once the
      // bus has been marked, consider the send complete immediately —
      // there is no ACK to wait for.
      if (vprotocol_->req_to_send && vprotocol_->pulse_marked && pkt_to_send.type == 2)
        vprotocol_->req_to_send = false;

      // Route the received command byte to the appropriate handler.
      // Each 0xFx value corresponds to a specific panel message type
      // defined by the Ademco ECP protocol.
      if (buf[0] == 0xF2) {
        vprotocol_->dispatch_f2();  // keypad poll
      } else if (buf[0] == 0xF6) {
        vprotocol_->dispatch_f6(pkt_to_send);  // status / command packet
      } else if (buf[0] == 0xF7) {
        vprotocol_->dispatch_f7();  // long-range radio message
      } else if (buf[0] == 0xF8) {
        vprotocol_->dispatch_f8();  // zone-expander poll
      } else if (buf[0] == 0xF9) {
        vprotocol_->dispatch_f9();  // RF receiver poll
      } else if (buf[0] == 0xFA && vprotocol_->is_2400) {
        vprotocol_->dispatch_fa();  // 2400-series extended status
      } else if (buf[0] == 0xFB && vprotocol_->is_2400) {
        vprotocol_->dispatch_fb();  // 2400-series extended data
      } else if (vprotocol_->legacy_protocol && vprotocol_->is_2400) {
        vprotocol_->dispatch_legacy_status_packet(buf[0]);  // SE-series status
      } else if (buf[0] == 0) {
        // Single zero byte — discard silently.
      } else {
#ifdef DEBUG_LOG
        vprotocol_->dispatch_debug(buf[0], 0);
#endif
      }
    }

    // Track consecutive failed send attempts and log / back-off as needed.
    vprotocol_->track_write_attempts();
  }

  ESP_LOGI(TAG, "Stopping rx_tx_task");
  this->rx_tx_task_Handle = nullptr;
  vTaskDelete(nullptr);  // FreeRTOS requires a task to delete itself this way
}

// ---------------------------------------------------------------------------
// monitor_rx_task — secondary (expansion-bus) receive task
// ---------------------------------------------------------------------------

// This task reads the TX (green) wire of the keybus via a separate UART
// configured in RX-only mode.  Expansion modules and RF receivers transmit
// their responses on this wire.  Data arrives as 1–3 byte sequences; the
// first byte(s) identify the message type and the final byte carries the
// payload.
//
// 'val' is NOT a shift register over received bytes, despite how the header
// tests below read.  It is the context word rx_tx_task hands over by task
// notification when it dispatches a yellow-wire poll -- 0xF6 << 8 | address,
// 0xFB << 16 | address << 8 | type, and so on.  buf[0] carries the green-wire
// byte, separately.  The tests match on val's upper bytes to decide which
// dispatcher owns the reply; each dispatcher then drains the rest of that
// message from ext_uart_num itself, which is why one byte per notification is
// enough to keep pace.
void VistaBus::monitor_rx_task_(void *args) {
  uint8_t buf[1];
  uint32_t val = 0;  // shift register accumulating up to 3 header bytes

  while (true) {
    if (this->stop_requested_)
      break;

    // monitor_task_sync blocks until a byte is available on the extension
    // UART, then returns it in buf[0] and accumulates it into val.
    const int rx_bytes = vprotocol_->monitor_task_sync(buf, val);
    if (rx_bytes) {
      // Identify message type from the upper bytes of the shift register.
      // Once a known header is matched, dispatch and reset val so the
      // next message starts fresh.
      if (static_cast<uint8_t>(val >> 8) == 0xF6) {
        vprotocol_->dispatch_ext_f6(val, buf[0]);  // expander status
        val = 0;
      } else if (static_cast<uint8_t>(val >> 8) == 0xF8) {
        vprotocol_->dispatch_ext_f8(val, buf[0]);  // zone-expander response
        val = 0;
      } else if (static_cast<uint8_t>(val >> 16) == 0xF9) {
        vprotocol_->dispatch_ext_f9(val, buf[0]);  // RF receiver response
        val = 0;
      } else if (static_cast<uint8_t>(val >> 16) == 0xFA) {
        vprotocol_->dispatch_ext_fa(val, buf[0], vprotocol_->legacy_protocol);
        val = 0;
      } else if (static_cast<uint8_t>(val >> 16) == 0xFB) {
        vprotocol_->dispatch_ext_fb(val, buf[0]);
        val = 0;
      } else {
#ifdef DEBUG_LOG
        vprotocol_->dispatch_debug(buf[0], 1);
#endif
      }
    }
  }

  ESP_LOGI(TAG, "Stopping monitor_rx_task");
  this->monitor_rx_task_Handle = nullptr;
  vTaskDelete(nullptr);
}

// ---------------------------------------------------------------------------
// Zone-expander helpers
// ---------------------------------------------------------------------------

// Compute the bit mask for a zone within its expander's status/supervision byte.
//
// V20P:   see expander_zone_bit() in expander_map.h.
// SE:     zones 10–17 on the single fixed expander, zone 10 at bit 7, zone 17
//         at bit 0 (linear left-to-right by zone number).
static uint8_t get_zone_bit(uint8_t zone, bool legacy_protocol) {
  if (legacy_protocol) {
    const uint8_t offset = static_cast<uint8_t>((zone - 10) & 0x07);
    return static_cast<uint8_t>(1u << (7 - offset));
  }
  return esphome::alarm_panel::expander_zone_bit(zone);
}

// Expander address for a zone under the active protocol, or 0 if the zone is
// outside what an emulated expander can carry (9–48 on V20P, 10–17 on the
// legacy SE single expander).  Address 0 is the default RF receiver address,
// so it must never be used for an expander.
static uint8_t expander_address_for(uint8_t zone, bool legacy_protocol) {
  if (legacy_protocol)
    return (zone >= 10 && zone <= 17) ? 1 : 0;
  return esphome::alarm_panel::expander_address_for_zone(zone);
}

// Linear search through the emulated_expanders vector for the given address.
// Returns a raw pointer into the vector element (safe as long as the vector
// is not reallocated while the pointer is in use).
VistaBus::EmulatedExpander *VistaBus::get_expander(uint8_t address) {
  for (auto &it : emulated_expanders) {
    if (it.address == address)
      return &it;
  }
  return nullptr;
}

// Build and queue an F1 poll packet (type == 2, payload size == 0) for the
// given keybus address.  The rx_tx_task will send the pulse on the next
// available bus window; the target device responds with its state.
void VistaBus::request_f1_(uint8_t address) {
  SendPacket pkt{};
  pkt.type = 2;
  pkt.keypadaddress = address;
  pkt.payload[0] = 0;
  pkt.size = 0;
  pkt.sequence = 0;  // type-2 pulse carries no sequence; set it explicitly

  // To the front, ahead of anything optional already queued.  This nudge is the
  // first step in relaying a zone state the panel cannot learn any other way,
  // and it is discarded after K_DEVICE_MSG_MAX_WAIT_US without an F1 window.  An AUI
  // query or a clock sync queued in front of it holds the outgoing slot for a
  // whole poll cycle -- 1.7 to 2.6 s measured -- and two or three of those in a
  // row are enough to lose the relay.
  //
  // Device message order is unaffected.  This packet carries only an address;
  // the message itself stays in deviceMsgQueue, which is untouched and strictly
  // FIFO, and quick_decodeFA/quick_decodeFB take its head on the grant.  Nor can
  // two nudges reorder against each other: rx_tx_task issues one only when
  // req_to_send is clear and at most one per K_PULSE_CYCLE_PERIOD.
  xQueueSendToFront(sendQueue, &pkt, 0);
}

// Update the open/closed status bit for a zone on its expander and enqueue a
// DeviceMsg so the rx_tx_task will request an F1 poll slot.
void VistaBus::set_zone_status_bit(uint8_t zone, bool open) {
  const uint8_t address = expander_address_for(zone, vprotocol_->legacy_protocol);
  if (address == 0)
    return;  // not an expander zone; add_emulated_expander already warned

  EmulatedExpander *expander = get_expander(address);
  if (expander != nullptr) {
    const uint8_t bit = get_zone_bit(zone, vprotocol_->legacy_protocol);

    // Set or clear the status bit while leaving all other zone bits unchanged.
    expander->zone_status_bits = static_cast<char>(open ? (static_cast<uint8_t>(expander->zone_status_bits) | bit)
                                                        : (static_cast<uint8_t>(expander->zone_status_bits) & ~bit));

    // Notify the rx_tx_task that this expander needs an F1 poll.
    DeviceMsg exp_msg;
    exp_msg.address = address;
    exp_msg.source = zone;
    exp_msg.msg = static_cast<uint8_t>(open);
    exp_msg.time = esp_timer_get_time();

    // Less serious than the RF case: quick_decodeFA() answers the panel's F7
    // supervision poll from expander->zone_status_bits, which was already
    // updated above, so expander state re-asserts within a poll cycle even if
    // this notification is lost.  Still worth knowing about.
    if (xQueueSend(deviceMsgQueue, &exp_msg, 0) != pdPASS)
      ESP_LOGW(TAG, "Device message queue full; dropped expander notify for zone %d.", zone);
  }
}

// Forward an RF sensor event to the panel.  Packages the sensor serial number
// and message byte into a DeviceMsg addressed to the emulated RF receiver so
// the rx_tx_task can deliver it on the next F1 poll cycle.
void VistaBus::send_rf_msg(uint32_t serial, uint8_t msg) {
  DeviceMsg rf_msg;
  rf_msg.address = emulated_rf_receiver.address;
  rf_msg.source = serial;
  rf_msg.msg = msg;
  rf_msg.time = esp_timer_get_time();

  // A full queue loses the message with no other trace, and an RF state is not
  // something that gets re-sent until the sensor next transmits.  Say so.
  if (xQueueSend(deviceMsgQueue, &rf_msg, 0) != pdPASS)
    ESP_LOGE(TAG, "Device message queue full; dropped RF state for serial %" PRIu32 " (msg 0x%02X).", serial, msg);
}

// Register a zone with an emulated expander.  If no expander for that zone's
// address exists yet, a new EmulatedExpander is created and added to the
// vector.  The supervision bit for this zone is cleared (EOL OK / supervised)
// in either case, marking the zone as enrolled.
void VistaBus::add_emulated_expander(uint8_t zone) {
  const uint8_t address = expander_address_for(zone, vprotocol_->legacy_protocol);
  if (address == 0) {
    ESP_LOGE(TAG, "Zone %d cannot be an emulated expander zone (%s); not emulating it.", zone,
             vprotocol_->legacy_protocol ? "SE expander carries zones 10-17" : "expanders carry zones 9-48");
    return;
  }

  const uint8_t bit = get_zone_bit(zone, vprotocol_->legacy_protocol);

  EmulatedExpander *expander = get_expander(address);
  if (expander == nullptr) {
    // First zone for this expander address — create the expander entry.
    EmulatedExpander new_expander;
    new_expander.address = address;
    new_expander.supervision_bits = static_cast<char>(static_cast<uint8_t>(new_expander.supervision_bits) & ~bit);
    this->emulated_expanders.push_back(new_expander);
    ESP_LOGI(TAG, "Adding emulated expander address:%d for zone:%d", address, zone);
    EXPemulation = true;
  } else {
    // Expander already exists — just enroll this additional zone.
    expander->supervision_bits = static_cast<char>(static_cast<uint8_t>(expander->supervision_bits) & ~bit);
    ESP_LOGI(TAG, "Existing emulated expander address:%d handling zone:%d", address, zone);
  }
}

// Enable RF receiver emulation at the specified keybus address.
void VistaBus::emulate_rfr(uint8_t address) {
  RFRemulation = true;
  emulated_rf_receiver.address = address;
}

// ---------------------------------------------------------------------------
// Static trampolines — required by xTaskCreate which takes a plain function pointer
// ---------------------------------------------------------------------------

void VistaBus::rx_tx_task_start(void *args) {
  VistaBus *tsk = static_cast<VistaBus *>(args);
  tsk->rx_tx_task_(args);
}

void VistaBus::monitor_rx_task_start(void *args) {
  VistaBus *tsk = static_cast<VistaBus *>(args);
  tsk->monitor_rx_task_(args);
}
