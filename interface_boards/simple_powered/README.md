# Bus-powered simple ECP interface board (not isolated)

**[`simple_powered_board.html`](simple_powered_board.html) is the interactive build guide.** Download it and open it in a browser: tap a wire to
highlight its net, flip between the two sides, and tick off each step as you go. GitHub only shows its source.

The [simple board](../simple/README.md) with a 5 V regulator added, so the panel's keypad bus powers the ESP32. The four
bus wires are the only connection it needs. The receive, transmit and monitor circuits are the same. It fits on 24 × 15
holes of perf board (about 61 × 38 mm).

**This board joins the ESP32's ground to the panel's.** Use the [isolated board](../isolated/README.md) instead if the
ESP32 has wired Ethernet, or connects to anything else that is grounded: otherwise a surge on the alarm wiring has a
path into that equipment.

## Schematic

![Schematic](schematic.svg)

- **Receive (Q4):** R4 and R6 divide Yellow down, so Q4 turns on somewhere between 2.5 and 4.5 V, depending on
  the parts. It pulls RX low when Yellow is high, so this stage **inverts**.
- **Monitor (Q2), optional:** the same for Green, switching at about 1.1 to 2.1 V. It also **inverts**. Leave out
  Q2, R5, R7 and R9 if you don't use `monitor_pin`.
- **Transmit (Q3, Q1):** TX high turns on Q3, then Q1, which drives Green from Red through R12. It
  does **not** invert. R13, R11 and R10 keep it off while the ESP32 boots or is unpowered.
- **Power (U1):** a Traco TSR 2-2450 step-down regulator makes 5 V from Red. L1, C1 and C3 keep its switching current
  off the keypad bus, and C2 helps with the ESP32's Wi-Fi current peaks. The output is about 4.7 V after D4, which suits
  the 5V pin of an ESP32 board with its own 3.3 V regulator.

### Protection

| Part | What it does |
|---|---|
| D1, D2, D3 (SA15A) | Clamp surges on Yellow, Red and Green to about 24 V, below the transistors' 40 V rating. The 15 V standoff is above the 14.5 V Red can reach while the panel charges its battery. They are unidirectional, so they also clamp negative surges to about a volt |
| R4, R5 | Limit what reaches Q4's and Q2's bases to microamps |
| Q4, Q2 | The ESP32's inputs only ever see the 3.3 V pull-up or ground, never a divided-down bus voltage |
| R12 (1 W) | Limits the current into a shorted Green to about 45 mA. It then dissipates up to 0.65 W, hence the 1 W part |
| D2 | Also protects U1, whose input is rated to 36 V |
| D4 (1N5819) | Stops USB power on the ESP32 board from feeding back through U1 into the panel's Red |

There is no reverse-polarity protection. With Red and Black swapped, D2 conducts and shorts the panel's
keypad supply, so check the wiring with a meter first.

## Layout

Component side. The colored lines are bare tinned wire on the underside; there are no insulated wires.
Upright parts have their body over the pad with the circle.

![Component side](layout.svg)

Underside, mirrored to match the board turned over:

![Underside](layout_underside.svg)

- **Use pad-per-hole board, not stripboard.**
- **D1, D2, D3:** stand them on the cathode (banded) end, on the Yellow, Red or Green pad. The long lead goes to the
  Black run. Sleeve D3's lead, which passes over other parts' pads.
- **Transistors:** the thick line is the flat face. Facing it with the legs down, a 2N3904 or 2N3906 reads E-B-C from
  left to right. Check your parts' datasheets. Q1 and Q3 face the opposite way to Q4 and Q2.
- **D4:** stand it on the banded end at column 22, row 8. Its long lead goes to column 20, over the monitor run.
- **U1:** its marked face goes towards row 14, so that pin 1 is on the J1 side. Turned round, the 12 V input and the 5 V
  output swap, so check pin 1 before soldering.
- **C3** (dashed) is a 1206 part on the underside, across U1's pins 1 and 2.
- **C1 and C2** are polarized: the stripe marks the - lead.
- **RED, V12F, V5, V5O and GND:** use 22 AWG wire or heavier.
- **R12:** mount it 2 mm off the board so it can cool.

The parts list is [`bom.csv`](bom.csv). The drawings come from [`layout.py`](../gen/layout.py), which also checks the
layout against the netlist.

## Wiring

| J1 | Panel | | J2 | ESP32 |
|---|---|---|---|---|
| YEL | Yellow (data from the panel) | | 3V3 | 3.3 V **output** |
| BLK | Black (ground) | | RX | `rx_pin` |
| RED | Red (+12 V) | | GND | Ground |
| GRN | Green (data to the panel) | | TX | `tx_pin` |
| | | | MON | `monitor_pin` |
| | | | 5V | **5V** (VIN) pin, never the 3V3 pin |

- **Check the panel's auxiliary current budget.** With Wi-Fi, expect very roughly 50 to 80 mA from Red on average, and brief
  peaks of about 250 mA. Measure yours, and add it to the keypads and other devices on the bus.
- **The panel's battery backs it up.** The ESP32 stays up in a power cut, but it shortens the panel's standby time.
- **Before connecting USB as well,** check that your ESP32 board has a diode between its USB port and its 5V pin, as
  Espressif's DevKitC boards do. D4 protects the panel, but without that diode this board's 5 V would reach the
  computer's USB port. If you aren't sure, disconnect Red first. A computer also joins the panel's ground to its own.
- Don't use GPIOs that are strapping pins on your ESP32 variant: the pull-ups on RX and MON and the pull-down on
  TX would affect how it boots.

## Firmware

```yaml
vista_alarm_panel:
  invert_rx: false       # Q4 already inverts Yellow
  invert_monitor: false  # Q2 already inverts Green
```

Both default to `true`, which won't work with this board. TX needs no setting.

## Bring-up

1. Check for solder bridges between neighboring runs, and that none of RED, 3V3 and 5V is shorted to GND.
2. With nothing on J2, connect Red and Black, after checking their polarity with a meter. J2 5V should read about 4.7 to
   5.0 V, and Green should stay at 0 V. Don't go on until this is right.
3. Disconnect Red, connect only 5V, GND and 3V3 to the ESP32 board, then reconnect Red. The ESP32 should start. RX and
   MON should read about 3.3 V, and TX 0 V.
4. With Green still not connected to the panel, touch TX to 3V3. Green should rise to nearly 12 V, and MON should
   drop to about 0.1 V.
5. Touch J1 YEL to RED, with the panel's Yellow not connected. RX should drop to about 0.1 V.
6. Power off, connect everything, and check that keypad messages appear in the log.
7. Restart the ESP32 while it is on the bus, and check that the panel's other keypads are undisturbed.
