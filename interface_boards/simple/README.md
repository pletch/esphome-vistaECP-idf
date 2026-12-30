# Simple ECP interface board (not isolated)

**[`simple_board.html`](simple_board.html) is the interactive build guide.** Download it and open it in a browser: tap a wire to
highlight its net, flip between the two sides, and tick off each step as you go. GitHub only shows its source.

Four transistors, three surge-protection diodes and a handful of resistors between the panel's keypad
bus and an ESP32. It carries Yellow (receive), Green (transmit) and, optionally, the Green monitor. It fits on
24 × 12 holes of perf board (about 61 × 31 mm).

The ESP32 needs its own supply, such as USB. To power it from the keypad bus instead, build the
[bus-powered version](../simple_powered/README.md).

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

### Protection

| Part | What it does |
|---|---|
| D1, D2, D3 (SA15A) | Clamp surges on Yellow, Red and Green to about 24 V, below the transistors' 40 V rating. The 15 V standoff is above the 14.5 V Red can reach while the panel charges its battery. They are unidirectional, so they also clamp negative surges to about a volt |
| R4, R5 | Limit what reaches Q4's and Q2's bases to microamps |
| Q4, Q2 | The ESP32's inputs only ever see the 3.3 V pull-up or ground, never a divided-down bus voltage |
| R12 (1 W) | Limits the current into a shorted Green to about 45 mA. It then dissipates up to 0.65 W, hence the 1 W part |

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

- **Red only powers the Green driver**, and supplies almost nothing when idle.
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

1. Check for solder bridges between neighboring runs, and that neither RED nor 3V3 is shorted to GND.
2. With nothing on J1, connect only 3V3 and GND on J2. RX and MON should read about 3.3 V, and TX 0 V.
3. Connect Red and Black, after checking their polarity with a meter. Green should stay at 0 V.
4. With Green still not connected to the panel, touch TX to 3V3. Green should rise to nearly 12 V, and MON should
   drop to about 0.1 V.
5. Touch J1 YEL to RED, with the panel's Yellow not connected. RX should drop to about 0.1 V.
6. Power off, connect everything, and check that keypad messages appear in the log.
7. Restart the ESP32 while it is on the bus, and check that the panel's other keypads are undisturbed.
