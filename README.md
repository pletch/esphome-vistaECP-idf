# Honeywell / Resideo Vista Alarm Panel — ESPHome IDF External Component

An [ESPHome](https://esphome.io) external component that interfaces directly with a Honeywell / Resideo / Ademco Vista alarm panel via the ECP keypad bus, enabling full monitoring and control through Home Assistant.

> [!WARNING]
> This is a hobby project, **not a UL-listed or certified alarm device**. You use it at your own risk: see the [Disclaimer](#disclaimer).

## Supported Panels

| Panel | Protocol |
|---|---|
| Vista 15P / 20P / Ademco 4140XMPT2 | Standard (default) |
| Vista 15SE / 20SE | Legacy (`legacy_protocol: true`) |

> Other Vista-series panels that use the ECP keypad bus may work but have not been tested.

## Key Features

- Monitor zone open/close status (hardwired and RF wireless zones)
- Arm, disarm, and send keypad commands from Home Assistant
- Virtual keypad LCD display (line1/line2 text sensors)
- Zone expansion emulation via expander board emulation
- RF receiver emulation (5881ENH compatible) supporting both virtual software-defined RF zones and physical Honeywell 5800-series 345 MHz wireless sensors when combined with an inexpensive CC1101 sub-GHz transceiver; includes a direct fast-path that publishes RF sensor state to Home Assistant immediately on packet receipt, eliminating the 50–500 ms delay introduced by the panel's ECP polling cycle
- Long Range Radio (LRR) monitoring emulation
- Zone status taken from the best source the panel offers: the RIS (Total Connect) status table (F8) where the panel sends it, then the AUI interface, then the keypad display — see [How zone and alarm state is determined](#how-zone-and-alarm-state-is-determined)
- AUI interface for faster hardwired zone closure reporting and automatic panel clock sync
- Multi-partition support (up to 8 partitions)
- System status: armed state, ready, trouble, alarm, fire, AC power, battery

## Related Project: a Wall Touchscreen

[esphome-vistaTS](https://github.com/pletch/esphome-vistaTS) is a wall touchscreen for the Vista-20P that grew out of this project. It runs on an ESP32-P4 display, joins the keypad bus as a touchscreen keypad does, and keeps working when Wi-Fi or Home Assistant is down. The two can share a panel, each at its own AUI address, but neither needs the other. Both use the same bus code, [honeywell-ecp-bus](https://github.com/pletch/honeywell-ecp-bus).

## Why This Fork?

This is a highly modified fork of [Dilbert66/esphome-vistaECP](https://github.com/Dilbert66/esphome-vistaECP). Key differences:

- Uses one or two hardware UARTs on the ESP32 instead of software GPIO bit-banging. This provides more reliable, timing-accurate communication with the panel.
- Complete Arduino dependency removed — targets ESP-IDF v5.4+ natively, the recommended ESPHome framework.
- FreeRTOS tasks and queues used for all UART communication and inter-task signaling, including complete fidelity of 2400 baud preamble byte response handling.
- Relay board emulation removed; expander emulation retained.
- Targeted exclusively at the ESPHome API — standalone MQTT removed.
- Additional Config validation added.
- Unified code base supports both Vista SE and Vista 20P protocol via configuration.
- RMT-based pulse capture for hardware-level bus diagnostics.
- ESP8266 not supported.

---

## Prerequisites

- **Hardware**: ESP32 (any variant with at least 2 hardware UARTs). ESP8266 is not supported.
- **ESPHome**: 2026.11 or later. It is currently developed and tested on 2026.12; releases before 2026.11 are untested.
- **Home Assistant**: Any recent version with the ESPHome integration.
- **Panel programming access**: You will need to enter your panel's installer programming mode to assign a virtual keypad address.

---

## Hardware Wiring

The ESP32 connects to the alarm panel's ECP keypad bus (the four-wire bus that also runs to your physical keypads).

### Bus Wiring Overview

The ECP bus provides four connections:
- **Red** — 12V power (can power the ESP32 via regulator, or use separate 5V supply)
- **Black** — Ground
- **Yellow** — Data from panel to keypad (RX)
- **Green** — Data from keypad to panel (TX)

### Interface Circuit Options

You need a small interface circuit between the 12V ECP bus logic levels and the 3.3V ESP32 GPIOs. Use one of these three boards:

| Recommended board | Isolated | ESP32 powered from | Use it for |
|---|---|---|---|
| [**Simple board**](interface_boards/simple/README.md) | No | Its own supply, such as USB | A Wi-Fi ESP32. The fewest parts |
| [**Simple board, bus-powered**](interface_boards/simple_powered/README.md) | No | The keypad bus, through a 5 V regulator | A Wi-Fi ESP32 with no outlet nearby. Also runs from the panel's battery in a power cut |
| [**Isolated board for the T-ETH-Lite S3**](interface_boards/isolated/README.md) | Yes | A 12 V supply, the keypad bus or USB-C | The LILYGO T-ETH-Lite ESP32-S3 only, which plugs into it. Wired Ethernet, or anything else that is grounded. Optional CC1101 |

All three have surge protection on the bus lines and a monitor pin connection. Each board's page has its schematic, perf board layout, parts list and bring-up steps, plus an interactive HTML build guide to download.

> **Important:** These boards invert the receive and monitor lines, so they need `invert_rx: false` and `invert_monitor: false`. The [example YAML](vista-ecp-idf.yaml) sets both. If they are left out, both default to `true`, which suits the archived circuits.

**Simple board:**

<a href="interface_boards/simple/README.md"><img src="interface_boards/simple/layout.svg" width="70%"></a>

**Simple board, bus-powered:**

<a href="interface_boards/simple_powered/README.md"><img src="interface_boards/simple_powered/layout.svg" width="70%"></a>

**Isolated board, for the LILYGO T-ETH-Lite ESP32-S3:**

<a href="interface_boards/isolated/README.md"><img src="interface_boards/isolated/layout.svg" width="90%"></a>

#### Why choose the isolated board?

The isolated board is designed specifically for the LILYGO T-ETH-Lite ESP32-S3. Its sockets, pin assignments and power connections match that module, so other ESP32 boards won't plug in. The simple boards work with any supported ESP32, through a pin header.

For an ESP32 that only uses Wi-Fi, a simple board is usually all you need. The isolated board has many more parts and takes longer to build, because it needs a digital isolator and an isolated power converter. What you get for that is no electrical connection between the panel and the ESP32:

- **Surges stop at the board.** Alarm wiring runs all through a building and can pick up surges from nearby lightning. The simple boards clamp them, but the ESP32 still shares the panel's ground, so what remains can travel on into anything wired to the ESP32. With isolation, it has no direct path to your network switch or computer.
- **No ground loops.** A panel and a network switch or computer are often grounded at different points. Joining those grounds lets current flow between them through the keypad bus's Black wire, which can add noise to the bus.
- **Faults stay on one side.** A wiring mistake or failed part on the ESP32 side is much less likely to disturb the panel and its keypads.

Choose it if the ESP32 uses wired Ethernet, stays connected to a computer by USB, or is wired to other grounded equipment. It is a hobby design, not a certified safety barrier.

The earlier optocoupler and divider circuits, including the isolated one contributed by [aselle](https://github.com/aselle/esphome-vistaECP), are now in the [archive](interface_boards/archive/README.md). They still work, with `invert_rx` and `invert_monitor` left at their default of `true`. If you start from the example YAML, change both to `true`.

**Connecting ESP32 to Panel example:**

Other items such as keypads or expansion devices will also be wired to the ECP bus terminals 4 - 7.

<img src="readme_material/panel_esp32_illustration.png" width="40%">

### Monitor Pin (Optional)

A second UART input (`monitor_pin`) can be connected to passively monitor traffic from other bus devices such as an RF receiver or zone expanders. This improves zone closure detection accuracy and eliminates the need for the TTL timeout.

### CC1101 Hardware RF Receiver (Optional)

A CC1101 sub-GHz transceiver module can be wired to the ESP32 to receive OOK signals directly from physical Honeywell 5800-series 345 MHz wireless sensors. When enabled alongside `rf_receiver_emulation: true`, the ESP32 emulates the 5881ENH receiver on the ECP bus and delivers both hardware-received sensor events and virtual software-emulated RF zone events to the panel.

Capabilities with the CC1101:
- Real-time reception from physical Honeywell 5800-series devices (door/window contacts, PIR motion detectors, smoke detectors, etc.)
- Virtual (software-emulated) RF zones continue to work alongside hardware-received zones
- Sensor supervision heartbeats are forwarded to the panel to maintain enrollment status
- **Direct fast-path to Home Assistant** (see below)

#### Dual-path RF event delivery

When the CC1101 receives a valid sensor packet, it is delivered over two independent paths simultaneously:

**ECP path** (always active): The packet is forwarded to the Vista panel via the emulated RF receiver. The panel processes the F1 poll → FA/FB exchange on its own polling schedule (typically every 100–500 ms). The panel's FB response is decoded by the monitor task and routed through the packet dispatcher to update zone state. This path keeps the panel's zone state authoritative and ensures the panel's own alarm logic operates correctly.

**Direct path** (CC1101 only): Simultaneously, a dedicated FreeRTOS task (`rf_direct`) decodes the zone state directly from the raw packet and publishes it to Home Assistant without waiting for the panel's polling cycle. This reduces the HA sensor update latency from 50–500 ms down to under 5 ms, making door/window/motion sensor events appear in Home Assistant nearly instantaneously.

To prevent the ECP path's later publish from causing spurious state flapping in HA (e.g. open → closed → open → closed on a fast door), the ECP path checks a per-zone timestamp: if the direct path published within the last 3 seconds, the ECP-path publish is suppressed. The zone state in the ESP32 is still updated by the ECP path for consistency with the panel's view, but the redundant HA notification is discarded.

#### Direct path for emulated zones

The same direct-publish behavior applies to **emulated zones** (both hardwired expander zones and virtual RF zones) driven by the `set_zone_fault` Home Assistant service. When `set_zone_fault` is called, the zone state is published to Home Assistant immediately — before the fault is forwarded to the panel over the ECP bus. The ECP echo that arrives later (FA expander packet for hardwired zones, FB RF packet for virtual RF zones) is suppressed by the same 3-second timestamp guard, preventing duplicate transitions in HA.

The CC1101 module connects to the ESP32 via SPI. All five pins must be configured together:

| CC1101 Pin | Description |
|---|---|
| VCC | 3.3V supply only — do not connect to 5V |
| GND | Ground |
| MOSI (`cc1101_mosi_pin`) | SPI data: ESP32 → CC1101 |
| MISO (`cc1101_miso_pin`) | SPI data: CC1101 → ESP32 |
| SCK (`cc1101_sck_pin`) | SPI clock |
| CSN (`cc1101_csn_pin`) | SPI chip select (active low) |
| GDO0 (`cc1101_gdo0_pin`) | Raw demodulated OOK output — must be an RMT-capable GPIO |

> **Note:** `debug_pulsing` and the CC1101 receiver both use the ESP32 RMT peripheral and cannot operate simultaneously. When `debug_pulsing: true` is set, CC1101 support is automatically suppressed at build time with a warning in the ESPHome build log.

> **Note:** On ESP32 variants whose RMT peripheral supports DMA (such as the ESP32-S3), the CC1101 receiver automatically uses a 512-symbol DMA-backed capture buffer. On all other variants (original ESP32, ESP32-C3, etc.) a 128-symbol on-chip SRAM buffer is used instead. Both are sufficient for a full Honeywell 5800-series packet burst; no configuration is required.

> **Note:** The CC1101 uses **SPI2** by default (`cc1101_spi_bus: 2`). If another component on your board occupies SPI2 — for example, an onboard SD card — set `cc1101_spi_bus: 3` to use SPI3 instead. On boards that also use SPI-based Ethernet (e.g. LilyGO T-ETH Lite S3 with W5500), note that ESPHome's W5500 driver defaults to SPI3, so SPI2 is free for the CC1101 and no change is needed.

> **Note:** Do not enable `rf_receiver_emulation` (or attach a CC1101) if a physical RF receiver such as a 5881ENH is already enrolled in the panel — only one RF receiver is supported per system.

#### Receiver health sensors

When the CC1101 is enabled, these diagnostic sensors are created automatically and published to Home Assistant every 60 seconds. No YAML is needed. The counters restart from zero when the device reboots.

| Sensor | Meaning |
|--------|---------|
| RF Time Since Valid Packet | Seconds since any packet last passed its CRC, including heartbeats and duplicates. Worked out on the main loop, so it keeps climbing even if the receive task stops. The best one to alert on: sensors send a heartbeat about every 55 to 75 minutes (measured: motion sensors 56, door contacts and glass break 73), so anything well past 75 minutes means the receiver is not hearing them. |
| RF Sensors Overdue | How many enrolled physical RF sensors have gone 75 minutes unheard. A steady 1 usually means one sensor has a problem, such as its battery. Two or more with nothing heard points at the receiver, which triggers a radio re-init. |
| RF Capture Restarts | Times the RMT capture channel was restarted. Usually 0. An occasional restart on the ESP32-S3 is harmless: in rare cases the IDF driver in DMA mode misses the end of a capture and would otherwise stop receiving for good, so the receiver restarts the channel. That costs about a quarter second of reception and logs an `RMT capture stalled` warning. Several a day is not normal. |
| RF Radio Re-inits | Full CC1101 re-initializations by the receiver watchdog, after missed heartbeats or a lost register configuration. Normally 0. |

An hourly `Health:` line in the log also gives the capture, RSSI-gate and forwarding counters.

### Bus health sensors

These two diagnostic sensors are always created and need no YAML. Both restart from zero when the device reboots, and leave out the first 60 seconds after a boot. On a healthy bus they stay at or near 0.

| Sensor | Meaning |
|--------|---------|
| ECP Bus Checksum Failures | Messages that arrived with a wrong checksum. |
| ECP Bus Unrecognized Messages | Bursts of bytes from the panel that match no known message, each burst counted once. A rising count points at a poor bus connection or a missed poll. Each one is logged as a warning, as `(PANEL-->EXT)` and its bytes. |

---

## Installation

1. **Copy the example YAML** from this repo ([vista-ecp-idf.yaml](vista-ecp-idf.yaml)) into your ESPHome config directory and rename it as desired.

2. **Add secrets** to your `secrets.yaml`:
   ```yaml
   access_code: "1234"
   wifi_ssid: "YourNetwork"
   wifi_password: "YourPassword"
   ```

3. **Program a virtual keypad address** into your alarm panel:
   - Vista 15P/20P: Enter installer programming and use fields `*190`–`*196` to assign an unused keypad address (e.g. 20) to each partition you want to monitor.
   - Vista 15SE/20SE: Use address 31.
   - The chosen address must not conflict with any physical keypads already on the bus.

4. **Set the external component source** in the YAML. The default points to this GitHub repo and branch:
   ```yaml
   external_components:
     - source: github://pletch/esphome-vistaECP-idf@idf
       components: [vista_alarm_panel]
       refresh: 10min
   ```
   Alternatively, clone the repo and use a local path:
   ```yaml
   external_components:
     - source: components
       components: [vista_alarm_panel]
   ```

   The bus code is in a separate repo, [honeywell-ecp-bus](https://github.com/pletch/honeywell-ecp-bus), which ESPHome downloads when it builds. There is nothing to install.

5. **Edit the `vista_alarm_panel:` section** of the YAML to match your panel, interface board (`invert_rx` and `invert_monitor`), pin assignments, and desired partitions.

6. **Flash the ESP32** using `esphome run your-config.yaml`.

7. **Add to Home Assistant** via the ESPHome integration — it will auto-discover the device.

---

## Home Assistant Lovelace Card

A custom alarm keypad card is included in the [`ha_cards/`](ha_cards/) folder:
- `alarm-keypad-card.js` — custom card providing a keypad UI
- `lovelace.yaml` — example dashboard configuration

Install the JS file as a local resource in Home Assistant (Dashboards → Resources), then use the example YAML to add the card to your dashboard. Edit the device and sensor names to match those associated with the esphome device.

<img src="readme_material/virtual_panel.png" width="30%">

<img src="readme_material/virtual_panel_configuration.png" width="30%">

---

## How zone and alarm state is determined

The panel reports zone and alarm state in up to three ways. The component uses all that are present, trusting the most direct one:

1. **RIS status table (F8)** — the panel's Remote Interactive Services (Total Connect 2.0) status records, sent to address 25 on the keypad bus. No configuration is needed: the component reads them whenever the panel sends them.
   - **Zone faults:** record `03` is a bitmap of every faulted zone, pushed whenever a zone opens or closes. Once it has been seen, zone open/close comes straight from it; nothing has to be inferred from the display, and a zone stays open until the panel reports it closed, however long that takes (no `ttl` expiry), whether or not the system is armed.
   - **Alarm reset:** a partition status record reports each partition's arming and alarm state, sent on every change. When it shows no alarm (arming bits aside), it ends the component's alarm hold (below) as soon as the panel resets the alarm.
   - **Which panels send it:** VISTA-20P revision 10 and later always send it. On revisions 9.12 and 9.18 it is turned on by the second entry of field `*91` (`2` = on, `0` = off). Earlier revisions do not support RIS. It does not need a Total Connect subscription or communicator.
2. **AUI (touchscreen) traffic** — with `aui_addr` set, the component queries the panel for faulted zones as an AUI device and reads the panel's zone broadcasts to touchscreens. The panel's "all zones clear" broadcast is honored whenever it is seen, even with `aui_addr: 0`, as long as some AUI device is enabled in `*189` (with none enabled the panel sends no broadcasts). Speeds up zone closure for hardwired zones when F8 is absent.
3. **Keypad display messages (F7)** — the fallback every panel supports. Zone faults come from the rotating `FAULT nn` / `ALARM nn` / `FIRE nn` messages, including zones 100 and above (taken from the message text). `CHECK nn` (a trouble, such as a sensor's case tamper) marks the zone `T` on its text sensor and `CK` in the zone status, but does not turn its binary sensor on. A zone stays open while its message keeps reappearing and closes when the panel reports Ready or after `ttl` without it. With no AUI address and no F8, a zone shown in an `ALARM` message also counts as open, so alarms on zones such as flood sensors reach Home Assistant.

RF sensors heard by the CC1101 receiver or a monitored RF receiver are also published directly from the radio packet, ahead of any of the above. A zone heard by the CC1101, or an emulated zone set from Home Assistant, stays open until it is reported closed (no `ttl` expiry). If the CC1101 misses a close, the zone stays open until the sensor's next open or close message. Only a panel with its own RF receiver can correct it sooner, through its fault map or AUI fault list; with `rf_receiver_emulation` the panel hears the sensors through this component and misses the same close.

### Alarm hold

While an alarm is in memory the keypad rotates its alarm message with others (for example `FIRE 16` / `LOBAT 13`), so the alarm flag in the display frames turns on and off every few seconds. The component holds the partition's `alarm` sensor (and the zone's `A` status) on from the first alarm frame until the first of:

- the RIS partition status record reports no alarm on the partition (when F8 is present) — acted on as soon as the record arrives, without waiting for the next display frame;
- the display goes round without the alarm message — a message comes back after a different one was shown in between, or a single message fills three frames in a row over at least 8 seconds;
- `ttl` seconds pass with no alarm frame.

In testing on a VISTA-20P, flood, fire and burglary alarms cleared within half a second of the panel resetting them where F8 is present, and 7–15 seconds after the last alarm message from the display alone, against 30 seconds with the TTL alone.

### Running without a virtual keypad

With `keys_from_aui: true` a single-partition system needs no virtual keypad address: the component signs on at `aui_addr` as a 6270 touchscreen does, then sends its commands from there and reads the partition's display there.

```yaml
vista_alarm_panel:
  aui_addr: 1            # enabled in *189 with this partition as its home partition
  keys_from_aui: true    # and no keypad_addr_#
  default_partition: 1   # must match the home partition
```

- **One partition only**, the `default_partition`. Systems with more keep their `keypad_addr_#` settings.
- **Everything depends on the sign-on.** Until it succeeds the partition has no display and takes no commands; a command waits up to 15 seconds for it and is then dropped with an error in the log. A failed sign-on is repeated every minute, and so is one the panel has forgotten.
- **Experimental:** developed on one panel, a VISTA-20P with firmware 10.23. Entering installer programming and leaving it with `*99` works from an AUI address, and the component signs on again afterward. Changing settings there, and fire and panic commands, have not been tested. Keep the old keypad address assigned in `*190`–`*196` until arming and disarming have been checked on your panel.

---

## YAML Configuration Reference

### `vista_alarm_panel:` component

```yaml
vista_alarm_panel:
  keypad_addr_1: 20
  rx_pin: 21
  tx_pin: 23
  uart_1: 1
```

To enable the CC1101 hardware receiver alongside virtual RF zones, add `rf_receiver_emulation: true` and the five SPI pin assignments:

```yaml
vista_alarm_panel:
  keypad_addr_1: 20
  rx_pin: 21
  tx_pin: 23
  uart_1: 1
  rf_receiver_emulation: true
  rf_receiver_addr: 0
  cc1101_mosi_pin: 13
  cc1101_miso_pin: 12
  cc1101_sck_pin: 14
  cc1101_csn_pin: 15
  cc1101_gdo0_pin: 27
```

| Parameter | Required | Type | Default | Description |
|---|---|---|---|---|
| `keypad_addr_1` … `keypad_addr_8` | At least one required, unless `keys_from_aui` is on | int | 0 | Virtual keypad address for partitions 1–8. Must be assigned in panel programming (`*190`–`*196` on Vista 20P). Valid addresses are 16–23, or 31 (used on SE panels); each partition needs a different one. Set to 0 or omit to disable. Must not conflict with physical keypads. |
| `rx_pin` | Required | PIN | — | GPIO pin for UART data receive (yellow wire from panel). GPIO 0–48. |
| `tx_pin` | Required | PIN | — | GPIO pin for UART data transmit (green wire to panel). GPIO 0–48. |
| `uart_1` | Required | int | — | Hardware UART number (1 or 2) for main ECP bus TX/RX. Validation accepts 0–2; UART 0 is normally the logger. On the ESP32-C6, UART 2 is a low-power UART that is not supported: use `uart_1: 0` and `uart_2: 1`, or `uart_1: 1` without a monitor pin. |
| `access_code` | Optional | string | `""` | Alarm code used when a command is sent without one. Disarming without a code also needs `require_disarm_code: false`. Typically defined in `secrets.yaml`. |
| `quickarm` | Optional | boolean | false | When true, arm commands are sent as `#N` (quick-arm) without an access code prefix. Disarm always requires a code regardless of this setting. |
| `require_disarm_code` | Optional | boolean | true | When true, a disarm sent without a code is refused. That includes the keypad card's `D` button and a single `D` keypress. Set to false to use `access_code` for those instead; anyone who can press the button can then disarm. A code that is not 4 digits is always refused. |
| `default_partition` | Optional | int | 1 | Main partition number. |
| `aui_addr` | Optional | int | 0 | AUI address from panel field `*189`. Enables faster zone closure reporting for hardwired zones and panel clock sync. Panels that send the RIS status table (F8) report zones more directly still; see [How zone and alarm state is determined](#how-zone-and-alarm-state-is-determined). Valid values: 1, 2, 5, 6 (0 = disabled). Must not conflict with physical touchpads or Total Connect 2.0 (address 2). The component signs on at this address as a 6270 touchscreen does, so the panel also lists it among the partition's keypads. Older Vista 20 firmware only supports addresses 1 and 2; newer firmware supports 1, 2, 5, 6. |
| `keys_from_aui` | Optional | boolean | false | Send commands from `aui_addr` and follow the display there, instead of from a virtual keypad, so no `keypad_addr_#` is needed. See [Running without a virtual keypad](#running-without-a-virtual-keypad). |
| `aui_auto_clock_sync` | Optional | boolean | false | Automatically sync panel clock from ESPHome time. Requires `aui_addr` to be set. Initial sync occurs 2 minutes after boot, then every 6 hours. |
| `time_id` | Optional | ID | — | The `time:` component the panel clock follows, for `aui_auto_clock_sync` and the `set_panel_time` service. Not needed when exactly one `time:` component is configured; it is used automatically. Clock sync requires a time source: with none, or with several and no `time_id`, config validation rejects it. |
| `monitor_pin` | Optional | PIN | -1 | GPIO pin for passively monitoring bus traffic from RF receivers or expanders. GPIO 0–48; set to -1 or omit to disable. |
| `uart_2` | Optional | int | -1 | Hardware UART number (0–2) for monitor pin. Must differ from `uart_1`, and cannot be 2 on the ESP32-C6. Disabled if `monitor_pin` is -1. |
| `invert_rx` | Optional | boolean | true | Invert the receive (yellow) line in software. Leave `true` for interfaces whose receive path follows the wire, such as the [archived optocoupler and divider circuits](interface_boards/archive/README.md). Set `false` when the path inverts, as on the three recommended [interface boards](#interface-circuit-options). This also sets which edges the address-pulse and baud-switch timing waits for. |
| `invert_monitor` | Optional | boolean | true | The same for the monitor (green) line on `monitor_pin`. The transmit line is always inverted, which keeps the green-line driver off while idle. |
| `ttl` | Optional | int | 30 | Time-to-live in seconds for hardwired zone and fire status taken from keypad display messages before expiring, and the longest the partition alarm is held after the last alarm message (see [Alarm hold](#alarm-hold)). Valid range: 1–3600. |
| `lrr_supervisor` | Optional | boolean | false | Enable Long Range Radio emulation for decoding monitoring status updates. Do not enable if a physical LRR is present in the system. |
| `rf_receiver_emulation` | Optional | boolean | false | Enable RF receiver (5881ENH) emulation. Required for both virtual software-defined RF zones and for CC1101 hardware reception from physical Honeywell 5800-series sensors. Do not enable if a physical RF receiver is already present — the panel supports only one RF receiver. Provides more virtual zone capacity on older SE panels than expander board emulation. RF receiver support must be enabled in older SE panels via *22 panel configuration option. |
| `rf_receiver_addr` | Optional | int | 0 | Address for emulated RF receiver (0–7). Only valid address on Vista 15/20 is 0. Must not be an address an emulated expander needs (address 7 is the expander for zones 9–16). |
| `cc1101_mosi_pin` | Optional | GPIO | — | SPI MOSI pin connected to the CC1101 module. All five `cc1101_*` pins must be specified together, each GPIO 0–48. Requires `rf_receiver_emulation: true`. Automatically disabled if `debug_pulsing: true`. |
| `cc1101_miso_pin` | Optional | GPIO | — | SPI MISO pin connected to the CC1101 module. |
| `cc1101_sck_pin` | Optional | GPIO | — | SPI clock pin connected to the CC1101 module. |
| `cc1101_csn_pin` | Optional | GPIO | — | SPI chip select (CSN) pin connected to the CC1101 module. |
| `cc1101_gdo0_pin` | Optional | GPIO | — | CC1101 GDO0 pin — raw demodulated OOK output, sampled by the ESP32 RMT peripheral. Must be an RMT-capable GPIO. |
| `cc1101_spi_bus` | Optional | int | 2 | SPI host to use for the CC1101 module: `2` for SPI2 or `3` for SPI3. Change to `3` if SPI2 is already claimed by another component (e.g. an onboard SD card). |
| `cc1101_rssi_threshold` | Optional | int (dBm) | -87 | Minimum signal strength (in dBm) required for a received RF packet to be processed. Any packet received below this threshold is discarded as noise. Useful for suppressing capture of weak signals — for example, transmissions from a neighbor's wireless sensors that may share the 345 MHz band. Raise the value (e.g. `-80`) to ignore more distant transmitters; lower it (e.g. `-92`) if your own sensors are far from the receiver and being filtered out. A receiver or antenna with more gain lifts noise as well as signal, so it may need the threshold raised by about the same number of dB. In the hourly `Health:` log line, `gated_valid` counts valid messages lost to this threshold and should stay 0; each one also logs a warning with the sensor's serial number. Valid range: `-95` to `-65`. |
| `rf_heartbeat_external` | Optional | boolean | false | Controls how supervision heartbeats are sent for virtual (emulated) RF zones. When `false` (default), the component automatically emits a heartbeat for each virtual RF zone every 70–90 minutes so the panel retains the zone's enrollment. When `true`, internal heartbeat emission is suppressed and heartbeats must be driven externally by calling the `set_rf_zone_heartbeat` Home Assistant service from an automation. Use external mode when you want an HA automation to control exactly when heartbeats fire — for example, to integrate with a watchdog or to couple heartbeat timing to real-world sensor liveness. The `set_rf_zone_heartbeat` service is available regardless of this setting. |
| `legacy_protocol` | Optional | boolean | false | Enable older protocol for Vista 15SE / 20SE panels. |
| `debug_logging` | Optional | boolean | false | Enable verbose ECP packet logging. Requires ESPHome logger level `DEBUG` or higher. Also decodes touchscreen (AUI) traffic into readable lines; their routine polls and status answers (about 12 lines a minute with two touchscreens) log under the tag `vista-aui-poll`, which `logs: vista-aui-poll: INFO` silences on its own. **The log then shows user codes:** the raw keypad lines (`KPA-->PANEL`, or `KPDL-->PANEL` on SE panels) print every key byte, codes included; with the option off, the keys print as `**`. Codes inside touchscreen commands are masked, but keep debug logs private and turn the option off when you are done. |
| `debug_rf_inject` | Optional | boolean | false | Register the `debug_send_rf_message` Home Assistant service, which sends the panel an arbitrary RF message through the emulated receiver (see [`debug_send_rf_message`](#debug_send_rf_message)). Requires `rf_receiver_emulation: true`; config validation rejects it otherwise. **For testing only** — the panel treats injected messages as real. |
| `debug_pulsing` | Optional | boolean | false | Use ESP32 RMT peripheral to capture raw bus pulse timings to the log. Output begins 60 seconds after startup. Automatically disables CC1101 support. **Do not enable for normal use.** |

#### Configuration checks

`esphome config` and `esphome compile` reject settings that would build but misbehave on the device:

- a keypad address outside 16–23 and 31, or the same address on two partitions;
- `keys_from_aui: true` without an `aui_addr`, together with any `keypad_addr_#`, or with `legacy_protocol: true`;
- the same GPIO used for more than one of `rx_pin`, `tx_pin`, `monitor_pin` and the `cc1101_*` pins, or `uart_2` equal to `uart_1` while `monitor_pin` is in use;
- UART 2 on the ESP32-C6, for either `uart_1` or `uart_2`;
- pins, UARTs, `ttl` or `rf_receiver_addr` outside the ranges in the table above;
- a zone sensor without `partition:`;
- an emulated hardwired zone outside 9–48 (10–17 with `legacy_protocol`), or one whose expander address is the same as `rf_receiver_addr`;
- an emulated RF zone without `rf_receiver_emulation: true`;
- a partition status indicator for a partition with no keypad.
- `aui_auto_clock_sync: true` with no `time:` component, or with several and no `time_id`.

A zone on a partition with no keypad is accepted with a warning, since a directly received RF zone still updates without one.

---

### `binary_sensor:` — Zone Sensors

Monitor open/closed state of hardwired and RF zones.

```yaml
binary_sensor:
  # Hardwired zone
  - platform: vista_alarm_panel
    id: z8
    name: "Flood Sensor"
    partition: 1
    zone: 8
    device_class: moisture

  # Physical Honeywell 5800-series RF zone (received via CC1101 hardware, or via monitor_pin
  # from a physical 5881ENH receiver). rf_serial matches the 20-bit serial printed on the device,
  # with or without the leading zero shown on the label.
  - platform: vista_alarm_panel
    id: z9
    name: "Front Door"
    partition: 1
    zone: 9
    rf_serial: 0231357
    rf_loop: 2
    device_class: door

  # Emulated hardwired zone (via expander emulation)
  - platform: vista_alarm_panel
    id: z33
    name: "Garage Door"
    partition: 1
    zone: 33
    emulated: true
    device_class: garage_door

  # Emulated RF zone (requires rf_receiver_emulation: true; no physical sensor — state
  # is driven by set_zone_fault() from HA automations or emulated HA inputs)
  - platform: vista_alarm_panel
    id: z34
    name: "Office Motion"
    partition: 1
    zone: 34
    rf_serial: 123456
    rf_loop: 1
    emulated: true
    device_class: motion
```

| Parameter | Required | Description |
|---|---|---|
| `zone` | Required (for zone sensors) | Panel zone number (1–128). |
| `partition` | Required (for zone sensors) | Partition number the zone belongs to (1–8). The zone's open, bypass and alarm flags are reconciled against this partition's keypad lights only, so it should have a `keypad_addr_#` (or be the `keys_from_aui` partition); config validation warns if it does not. |
| `rf_serial` | Optional | 20-bit RF device serial number (1–1048575), printed on the sensor label. Honeywell labels show a leading zero (e.g. `0231357`); write it either way — `0231357` and `231357` are equivalent. Required with `rf_loop` for both physical and emulated RF zones. |
| `rf_loop` | Optional | RF device loop number (1–4). Required with `rf_serial`. Most devices use loop 1 (e.g. 5800PIR); 5816 uses loop 2. See the [5800 device list](https://advancedsecurityllc.com/wp-content/uploads/5800%20Wireless%20Device%20List.pdf). |
| `emulated` | Optional | Enable zone emulation. Without RF options: emulates a hardwired zone via automatic expander board emulation (zones 9–48, or 10–17 with `legacy_protocol`; see the table below). With RF options: emulates a software-only RF zone driven by `set_zone_fault()`, which requires `rf_receiver_emulation: true`. Omit `emulated` for zones backed by a physical Honeywell sensor received via CC1101 or a monitored 5881ENH. |

**Emulated hardwired zone → expander address mapping:**

| Zone range | Expander address (20P) | Expander address (SE legacy) |
|---|---|---|
| 9–16 | 7 | — |
| 10–17 | — | 1 |
| 17–24 | 8 | — |
| 25–32 | 9 | — |
| 33–40 | 10 | — |
| 41–48 | 11 | — |

Ensure emulated zone numbers do not conflict with zones already used by physical expander boards in your system.  On older SE panel, expander support must be enabled via *25 panel configuration option.

**Attaching a Home Assistant entity to an emulated zone:**

```yaml
  - platform: homeassistant
    name: "HA Binary Sensor"
    entity_id: binary_sensor.example
    on_press:
      - lambda: id(VistaAlarm).set_zone_fault(33, true);
    on_release:
      - lambda: id(VistaAlarm).set_zone_fault(33, false);
```

For an emulated RF zone with an `interval:` heartbeat (useful when `rf_heartbeat_external: true`):

```yaml
  - platform: homeassistant
    id: ha_motion
    entity_id: binary_sensor.office_motion
    on_press:
      - lambda: id(VistaAlarm).set_zone_fault(34, true);
    on_release:
      - lambda: id(VistaAlarm).set_zone_fault(34, false);

interval:
  - interval: 60min
    then:
      - lambda: id(VistaAlarm).set_rf_zone_heartbeat(34, id(ha_motion).state);
```

---

### `binary_sensor:` — Status Indicators

Monitor system and partition states using `status_indicator:` instead of `zone:`.

```yaml
binary_sensor:
  - platform: vista_alarm_panel
    id: rdy_1
    name: "Ready"
    partition: 1
    status_indicator: "ready"

  - platform: vista_alarm_panel
    id: ac
    name: "Power Status"
    status_indicator: "ac_power"
    device_class: plug
```

A partition indicator must name a partition that has a `keypad_addr_#`, or be the `keys_from_aui` partition; it is updated only from that keypad's traffic, and config validation rejects it otherwise.

| `status_indicator` value | Partition required | Description |
|---|---|---|
| `ready` | Yes | Partition ready to arm |
| `trouble` | Yes | Trouble condition on partition |
| `bypass` | Yes | Zone bypass active on partition |
| `armed` | Yes | Partition armed (any mode) |
| `armed_away` | Yes | Armed away mode |
| `armed_stay` | Yes | Armed stay mode |
| `armed_instant` | Yes | Armed instant mode |
| `armed_night` | Yes | Armed night mode |
| `chime` | Yes | Chime mode active |
| `alarm` | Yes | Alarm triggered |
| `fire` | Yes | Fire alarm active |
| `ac_power` | No | AC power present (panel-wide) |
| `battery` | No | Battery status (panel-wide) |

---

### `text_sensor:` — Text Status

```yaml
text_sensor:
  # Keypad LCD display lines
  - platform: vista_alarm_panel
    name: "Line1"
    id: ln1_1
    partition: 1
    type: "line1"

  - platform: vista_alarm_panel
    name: "Line2"
    id: ln2_1
    partition: 1
    type: "line2"

  # System status string for HA alarm panel card
  - platform: vista_alarm_panel
    id: ss_1
    name: "System Status"
    icon: "mdi:shield"
    type: "system_status"
    partition: 1

  # Zone open/bypass/trouble/alarm status string
  - platform: vista_alarm_panel
    name: "Kitchen Motion Txt"
    id: z13_txt
    type: "zone"
    zone: 13
    partition: 1
```

| `type` value | Partition required | Description |
|---|---|---|
| `line1` | Yes | Keypad LCD line 1 text |
| `line2` | Yes | Keypad LCD line 2 text |
| `system_status` | Yes | System status string (e.g. `disarmed`, `armed_away`, `not_ready`). Useful for the HA alarm panel card. |
| `beeps` | Yes | Keypad beep count |
| `zone` | Yes (+ `zone:`) | Per-zone status string. Values: `O`=open, `B`=bypass, `T`=trouble/check, `A`=alarm |
| `zone_status` | No | Combined status string for all zones with active states |
| `lrr_messages` | No | Long Range Radio status messages (requires `lrr_supervisor: true`) |
| `rf_messages` | No | RF device messages (requires `rf_receiver_emulation: true`, a CC1101 hardware receiver, or a physical RF receiver monitored via `monitor_pin`). Format: `<serial>:0x<status>` — e.g. `"231357:0x80"` where the status byte encodes loop bits [7,6,5,4], heartbeat [2], and low battery [0]. When using the CC1101 hardware receiver, RSSI is appended: `<serial>:0x<status>:<rssi>dBm` — e.g. `"231357:0x80:-65dBm"`. |

---

## Home Assistant Services

The component registers the following services in Home Assistant under the ESPHome device. Service names are prefixed with the device name (e.g. `esphome.vista_alarm_<service_name>`).

| Service | Parameters | Description |
|---|---|---|
| `alarm_keypress` | `keys` (string) | Send keypad key presses to the default partition. |
| `alarm_keypress_partition` | `keys` (string), `partition` (int) | Send keypad key presses to a specific partition. |
| `alarm_disarm` | `code` (string), `partition` (int) | Disarm the specified partition using the given 4-digit access code. An empty code is refused unless `require_disarm_code: false` is set. |
| `alarm_arm_home` | `partition` (int) | Arm the partition in Stay mode. |
| `alarm_arm_night` | `partition` (int) | Arm the partition in Night mode. |
| `alarm_arm_away` | `partition` (int) | Arm the partition in Away mode. |
| `alarm_trigger_panic` | `code` (string), `partition` (int) | Trigger a panic alarm. |
| `alarm_trigger_fire` | `code` (string), `partition` (int) | Trigger a fire alarm. |
| `set_panel_time` | _(none)_ | Sync the panel clock from ESPHome time (requires `aui_addr`). |
| `set_zone_fault` | `zone` (int), `fault` (bool) | Set or clear the fault state for an emulated zone; other zones are refused. Publishes to HA immediately via the direct fast-path and forwards the fault to the panel over the ECP bus. |
| `set_rf_zone_heartbeat` | `zone` (int), `fault` (bool) | Send an RF supervision heartbeat for a virtual RF zone. See below. |
| `debug_send_rf_message` | `serial` (int), `status` (int) | Debug only, registered when `debug_rf_inject: true`. Send the panel one RF message for any transmitter serial. See below. |

### `set_rf_zone_heartbeat`

Virtual (emulated) RF zones must send periodic supervision heartbeats to the panel to maintain their enrollment. By default the component handles this automatically, emitting a heartbeat for each virtual RF zone every 70–90 minutes.

`set_rf_zone_heartbeat` lets you send a heartbeat on demand from an HA automation. It sends a fully-formed Honeywell 345 MHz status byte to the panel that combines the supervision flag (`0x04`) with the zone's current loop-fault bit, so the panel simultaneously confirms the sensor is alive and updates its view of the zone's open/closed state.

**Parameters:**
- `zone` — zone number matching the emulated RF zone's `zone:` in the YAML
- `fault` — current open/fault state of the zone (`true` = open/faulted, `false` = closed/secure)

**`rf_heartbeat_external: true` mode:**

When `rf_heartbeat_external: true` is set in the component config, internal automatic heartbeat emission is suppressed entirely. All heartbeats must be driven by HA automations calling `set_rf_zone_heartbeat`. This is useful when you want to couple heartbeat delivery to real-world sensor liveness — for example, calling the service only when the upstream sensor reports in, so a missed heartbeat causes the panel to generate a supervision failure trouble just as it would with a real wireless sensor that stopped transmitting.

Example automation sending a heartbeat every 60 minutes for zone 34:

```yaml
automation:
  - alias: "Virtual RF Zone 34 Heartbeat"
    trigger:
      - platform: time_pattern
        minutes: "/60"
    action:
      - service: esphome.vista_alarm_set_rf_zone_heartbeat
        data:
          zone: 34
          fault: false
```

> **Note:** `set_rf_zone_heartbeat` also resets the internal timer regardless of `rf_heartbeat_external` mode, so switching back to internal mode will not cause an immediate spurious heartbeat fire.

### `debug_send_rf_message`

Registered only when `debug_rf_inject: true` is set (which requires `rf_receiver_emulation: true`). It hands the panel one RF message — a transmitter serial and a raw status byte — through the emulated receiver, exactly as a packet heard by the CC1101 would be relayed. Use it to check how the panel handles a condition that is hard to produce with a real sensor, such as a low battery or a supervision check-in.

**Parameters:**
- `serial` — the transmitter serial number as enrolled in the panel (decimal, 1–1048575)
- `status` — the status byte (decimal, 0–255), built from these bits:

| Bit | Value | Meaning |
|---|---|---|
| 7 | `0x80` (128) | Loop 1 open |
| 5 | `0x20` (32) | Loop 2 open |
| 4 | `0x10` (16) | Loop 3 open |
| 6 | `0x40` (64) | Loop 4 open |
| 2 | `0x04` (4) | Supervision check-in |
| 0 | `0x01` (1) | Low battery |

For example `5` (`0x05`) is an idle check-in reporting low battery: on a VISTA-20P it makes the keypad show `LOBAT nn`. `4` is a normal idle check-in. Include the loop bit of the zone's enrolled loop to report it open — `5` on a loop 1 sensor that is actually open would close the zone at the panel.

> **Warning:** the panel treats injected messages as genuine. They can fault or restore zones (and trigger an alarm when armed), and a check-in resets the panel's supervision timer for that transmitter. Home Assistant is not updated directly; zones follow when the panel reacts. Turn `debug_rf_inject` off when you are done.

---

## Example Log Output

### Working Vista 20P installation (standard protocol)

```
[13:04:52.169][D][vista-alarm:554][pRQtask]: (PANEL-->KPD) [13:04:51.73] F7 00 00 FB 10 08 00 1C 08 02 00 00 2A 2A ...
[13:04:52.172][I][vista-alarm:063][pRQtask]: Partition: 1
[13:04:52.174][I][vista-alarm:064][pRQtask]: Prompt: ****DISARMED****
[13:04:52.177][I][vista-alarm:065][pRQtask]: Prompt:   Ready to Arm
[13:04:52.179][I][vista-alarm:066][pRQtask]: Beeps: 0
[13:05:13.196][D][vista-alarm:554][pRQtask]: (PANEL-->RFR) [13:05:12.75] FB 02 25 81 5D
[13:05:13.215][D][vista-alarm:554][pRQtask]: (RFR-->PANEL) [13:05:12.77] 00 21 00 DF
[13:05:22.196][D][vista-alarm:554][pRQtask]: (PANEL-->EXP) [13:05:21.75] FA 01 04 25 F7 E5
[13:05:22.216][D][vista-alarm:554][pRQtask]: (EXP-->PANEL) [13:05:21.78] F0 31 00 00 DF
```

### Working Vista 20SE installation (legacy protocol)

```
[20:17:27.643][D][vista-alarm:386]: Writing keys: 12 to partition 1
[20:17:27.994][D][vista-alarm:537][pRQtask]: (KPDL-->PANEL) [20:17:27.353] 01 01 01
[20:17:28.338][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:27.701] 00 00 5C 08 00
[20:17:28.575][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:27.931] FE 53 59 53 54
[20:17:28.815][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:28.167] FF 45 4D 20 4C
[20:17:29.040][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:28.403] FF 4F 20 42 41
[20:17:29.275][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:28.638] FF 54 20 20 20
[20:17:29.531][D][vista-alarm:537][pRQtask]: (KPDL-->PANEL) [20:17:28.894] 02
[20:17:29.555][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:28.918] FE 03 20 20 20
[20:17:29.632][D][vista-alarm:537][pRQtask]: (KPDL-->PANEL) [20:17:28.990] 02 02 02
[20:17:29.793][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:29.156] FE 03 20 20 20
[20:17:30.029][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:29.392] FF 20 20 20 20
[20:17:30.265][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:29.627] FF 20 20 20 20
[20:17:32.222][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:31.585] 00 00 5C 08 00
[20:17:32.453][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:31.815] FE 2A 2A 2A 2A
[20:17:32.690][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:32.051] FF 44 49 53 41
[20:17:32.924][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:32.286] FF 52 4D 45 44
[20:17:33.159][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:32.522] FF 2A 2A 2A 2A
[20:17:33.442][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:32.805] FF 20 20 52 45
[20:17:33.685][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:33.040] FF 41 44 59 20
[20:17:33.915][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:33.276] FF 54 4F 20 41
[20:17:34.151][D][vista-alarm:537][pRQtask]: (PANEL-->KPDL) [20:17:33.511] FF 52 4D 20 20
[20:17:34.152][D][text_sensor:120][pRQtask]: 'Line1' >> '****DISARMED****'
[20:17:34.152][D][text_sensor:120][pRQtask]: 'Line2' >> '  READY TO ARM  '
[20:17:34.152][I][vista-alarm:113][pRQtask]: Partition: 1
[20:17:34.156][I][vista-alarm:115][pRQtask]: Prompt: ****DISARMED****
[20:17:34.156][I][vista-alarm:116][pRQtask]: Prompt:   READY TO ARM
[20:17:34.160][I][vista-alarm:117][pRQtask]: Beeps: 0
```

### `debug_pulsing` output (1 minute after startup, Vista 20P)

```
[10:06:37][E][vistabus:388][uart_rx_tx_task]: Collecting pulse pattern at 61412112
[10:06:37][I][vistabus:161][uart_rx_tx_task]: Received 4 symbols
[10:06:37][I][vistabus:167][uart_rx_tx_task]: Low Duration(us): 13037  High Duration(us) 02007
[10:06:37][I][vistabus:167][uart_rx_tx_task]: Low Duration(us): 01019  High Duration(us) 02007
[10:06:37][I][vistabus:167][uart_rx_tx_task]: Low Duration(us): 01019  High Duration(us) 02006
[10:06:37][I][vistabus:167][uart_rx_tx_task]: Low Duration(us): 01020  High Duration(us) 00000
[10:06:37][D][esp-idf:000][uart_rx_tx_task]: I (62010) gpio: GPIO[22]| InputEn: 0| OutputEn: 0| OpenDrain: 0| Pullup: 1| Pulldown: 0| Intr:0
[10:06:37]
[10:06:37][E][vistabus:388][uart_rx_tx_task]: Collecting pulse pattern at 61742110
[10:06:37][D][esp-idf:000][uart_rx_tx_task]: I (62021) gpio: GPIO[22]| InputEn: 1| OutputEn: 0| OpenDrain: 0| Pullup: 1| Pulldown: 0| Intr:0
[10:06:37]
[10:06:37][I][vistabus:161][uart_rx_tx_task]: Received 18 symbols
[10:06:37][I][vistabus:167][uart_rx_tx_task]: Low Duration(us): 06051  High Duration(us) 06036
[10:06:37][I][vistabus:167][uart_rx_tx_task]: Low Duration(us): 01016  High Duration(us) 00847
```

---

## Disclaimer

- **Not certified.** Neither this software nor the hardware described here has been tested, listed or approved by UL or any other safety or certification body, for burglary, fire, carbon monoxide or any other use. Adding it to an alarm system may affect that system's own certification, and may matter to your insurer, your monitoring company or local codes. Check with them if it does.
- **Don't rely on it for safety.** It can fail, show the wrong state, or fail to send a command or report a zone. It must not be your only way to arm, disarm, or learn of an alarm, and it doesn't replace listed keypads, zone expanders, receivers or communicators, smoke or carbon monoxide detectors, or professional monitoring.
- **Your responsibility.** You connect it to your alarm system at your own risk. To the extent the law allows, the author accepts no responsibility for any effect on your alarm system or its monitoring, including missed or false alarms, emergency responses and their fees, lost panel programming, damaged equipment, injury, or loss.
- **No warranty.** It is provided as is, without warranty of any kind. The license (`COPYING.LESSER`) has the full terms.
- **Not affiliated with Honeywell or Resideo.** Their names appear only to say which panels this works with.
