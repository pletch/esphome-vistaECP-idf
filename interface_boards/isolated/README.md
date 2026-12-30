# Isolated ECP interface board (T-ETH-Lite S3)

**[`isolated_board.html`](isolated_board.html) is the interactive build guide.** Download it and open it in a browser: tap a wire to
highlight its net, flip between the two sides, and tick off each step as you go. GitHub only shows its source.

A perf board interface with no electrical connection between the panel's keypad bus and the ESP32. Transistors
handle the 12 V bus, a TI ISO7731F digital isolator carries the three signals across, and an isolated converter
carries the power. A LILYGO **T-ETH-Lite ESP32-S3** plugs in, for wired Ethernet, along with an optional CC1101 module for
345 MHz sensors.

> **Status: built and in service** on a Vista-20P since December 2026, with receive, transmit, monitor and
> CC1101. The bus side was also tested on a Vista-20SE.

The isolation keeps surges on the alarm wiring away from your network, and avoids ground loops through other equipment.
This is a hobby build, not a certified safety barrier. If the ESP32 only uses
Wi-Fi, the [simple board](../simple/README.md) or its [bus-powered version](../simple_powered/README.md) is much less work.

## Schematic

Three-line ground symbols are the bus side; hollow triangles are the isolated side (GND_ISO).

![Schematic](schematic.svg)

- **Receive (Q4) and monitor (Q2)** both **invert**. **Transmit (Q3, Q1)** doesn't.
- **U3 must be the F version (ISO7731F).** Its outputs go low when the other side has no power, so Green isn't driven
  while the ESP32 is off or restarting.
- **D1, D2, D3** clamp surges on Yellow, Red and Green to Black, and **D4** protects U1 against reversed polarity.
- **R12 is a 1 W part:** it dissipates up to 0.65 W if Green is shorted.
- **Power** comes from 12 V on J7, from USB-C, or both; D7 and D8 keep them from feeding each other.

### Powering it

- **From a separate 12 V supply:** connect it to J7. The isolated side takes about 110–150 mA from it.
- **From the bus:** jumper J1 RED to J7 +12V, and J1 BLK to J7 0V. The isolation is unaffected. If Red comes from the
  panel, that 110–150 mA counts against its auxiliary current budget.
- **From USB-C:** use J6 and leave J7 open. PS1, L1, L2, F2, D6, D7, C8, C9 and C10 can then be left out.

**Never connect GND_ISO to the bus's Black or to J7 0V**, and don't feed the 12 V supply's own 5 V into J6. Either one
bypasses the isolation. USB to a computer grounds the isolated side, which is fine.

## Layout

39 × 16 holes, about 100 × 41 mm. Solid colored lines are bare tinned wire on the underside; dashed lines are insulated
wire. The dashed yellow capacitors are 1206 parts on the underside. The orange lines are the inside
faces of a case, and can be ignored if you aren't making one.

![Component side](layout.svg)

Underside, mirrored to match the board turned over:

![Underside](layout_underside.svg)

- [`bom.csv`](bom.csv) is the parts list.
- [`wiring.md`](wiring.md) lists every wire.

## Building it

1. **Use pad-per-hole board, never stripboard**, which would bridge the isolation gap. If you can, cut slots between U3's
   pin rows (columns 12 to 15, rows 2 to 9) and between PS1 pins 3 and 6.
2. **Solder U3 to its adapter first**, and check for bridges with a magnifier. Go by the chip's pin 1 dot, not the
   adapter's printed numbers: on the DIP300 adapter they are on the other side, so they read mirrored.
3. **Fit the 1206 capacitors** on the underside while the pads are clear.
4. **Upright parts** have their body over the circled pad, and the black bar on a diode is its cathode band.
5. **Transistors and U1:** the thick bar is the flat face. Facing it with the legs down, 2N3904 and 2N3906 read
   E-B-C from left to right, and the 78L05 reads OUT-GND-IN. Check your parts' datasheets.
6. **USB-C breakout:** measure CC1 to GND. If it already reads about 5.1k, leave out R14 and R15. Check its pin order
   against the drawing, and support its connector end: only the header holds it.
7. **Leave the T-ETH's TF card slot empty.** It shares GPIO 5, 6 and 7 with the CC1101.

## Bring-up

1. **Isolation, with nothing connected:** J1 BLK to GND_ISO (J5 pin 2), and J7 0V to GND_ISO, must read open.
2. **Shorts:** Red to Black, J5 pin 1 to GND_ISO, and J4 pin 1 to GND_ISO must not read as shorts.
3. **Power, without the T-ETH or CC1101:** J5 pin 1 should read about 4.5–4.7 V from USB-C, and the same from 12 V on J7.
4. **T-ETH fitted and powered:** U3 pin 16 should read 3.3 V.
5. **Red and Black connected:** **U3 pin 1** should read 5.0 V, measured on the chip's own pin. Green should stay at 0 V.
6. **Yellow and Green connected:** keypad messages should appear in the log.

### Faults seen on the first build

| Symptom | Cause |
|---|---|
| Checksum failures, `PANEL-->EXT` resyncs, and the bus dropping out for 40 s at a time | Open solder joint at U3 pin 1. The chip still ran, at about 4.2 V, through its EN1 pin |
| No 5 V from PS1 | Solder bridge from D7's anode to GND_ISO, which put PS1 into short-circuit protection |
| Heavy noise on the CC1101 | Loose 12 V screw terminal at J1, which was also carrying PS1's current |

## Firmware

```yaml
vista_alarm_panel:
  rx_pin: 15
  tx_pin: 16
  monitor_pin: 17
  invert_rx: false       # Q4 already inverts Yellow
  invert_monitor: false  # Q2 already inverts Green
  # With the CC1101 module fitted:
  rf_receiver_emulation: true
  cc1101_mosi_pin: 4
  cc1101_miso_pin: 5
  cc1101_sck_pin: 6
  cc1101_csn_pin: 7
  cc1101_gdo0_pin: 21
```

These are only the settings the board affects; the [main README](../../README.md) covers the rest. With
`invert_rx` left at `true`, nothing works.
