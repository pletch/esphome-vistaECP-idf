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
  off the keypad bus, and C2 helps with the ESP32's Wi-Fi current peaks. SW1 cuts the 5 V to the ESP32. The output is about 4.7 V after D4, which suits
  the 5V pin of an ESP32 board with its own 3.3 V regulator.

### Protection

| Part | What it does |
|---|---|
| D1, D2, D3 (SA15A) | Clamp surges on Yellow, Red and Green to about 24 V, below the transistors' 40 V rating. The 15 V standoff is above the 14.5 V Red can reach while the panel charges its battery. They are unidirectional, so they also clamp negative surges to about a volt |
| R4, R5 | Limit what reaches Q4's and Q2's bases to microamps |
| Q4, Q2 | The ESP32's inputs only ever see the 3.3 V pull-up or ground, never a divided-down bus voltage |
| R12 (1 W) | Limits the current into a shorted Green to about 45 mA. It then dissipates up to 0.65 W, hence the 1 W part |
| D2 | Also protects U1, whose input is rated to 36 V |
| SW1 | Off, it keeps this board's 5 V out of the computer's USB port |
| D4 (1N5819) | Stops USB power on the ESP32 board from feeding back through U1 into the panel's Red, even if SW1 is left on |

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
- **D4:** stand it on the banded end at column 22, row 9. Its long lead goes to column 20, over the monitor run.
- **U1:** its marked face goes towards row 14, so that pin 1 is on the J1 side. Turned round, the 12 V input and the 5 V
  output swap, so check pin 1 before soldering.
- **SW1:** it fits either way round. Slid towards J1 it is on. Mark ON and OFF beside it. Without a switch, fit a 2-pin
  header at column 18 and 19, row 7: jumper on is ON.
- **C3** (dashed) is a 1206 part on the underside, across U1's pins 1 and 2.
- **C1 and C2** are polarized: the stripe marks the - lead.
- **RED, V12F, V5, V5S, V5O and GND:** use 22 AWG wire or heavier.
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
- **Turn SW1 off before connecting USB.** See [below](#connecting-usb).
- Don't use GPIOs that are strapping pins on your ESP32 variant: the pull-ups on RX and MON and the pull-down on
  TX would affect how it boots.

### Connecting USB

On many ESP32 boards the USB port and the 5V pin are joined, so this board's 5 V could reach the computer's USB port.

1. Slide SW1 to OFF. The ESP32 stops.
2. Plug in USB. The ESP32 restarts on USB power, and can stay on the bus.
3. When finished, unplug USB, then slide SW1 to ON.

**USB also joins the panel's ground to the computer's**, and SW1 doesn't change that:

- A laptop running on its battery, with nothing else grounded plugged into it, is the safest choice.
- Before using a grounded computer, measure AC and DC volts between the panel's Black and the metal shell of the
  computer's USB connector. If either is more than about 1 V, use a laptop on battery instead.
- Don't leave USB connected permanently, or during a thunderstorm. For a permanent USB connection, use the
  [isolated board](../isolated/README.md).
- Updating over Wi-Fi avoids all of this.

If your ESP32 board has a diode between its USB port and its 5V pin, as Espressif's DevKitC boards do, SW1 can stay on. To
check, disconnect everything from the ESP32 board and set a multimeter to diode mode. Put the red probe on the USB
connector's 5 V (VBUS) contact and the black probe on the 5V pin, then swap them. About 0.2 to 0.4 V one way and open the
other means there is a diode. Near zero both ways means there isn't. If the result isn't clear, use SW1.

## Firmware

```yaml
vista_alarm_panel:
  invert_rx: false       # Q4 already inverts Yellow
  invert_monitor: false  # Q2 already inverts Green
```

Both default to `true`, which won't work with this board. TX needs no setting.

## Bring-up

1. Check for solder bridges between neighboring runs, and that none of RED, 3V3 and 5V is shorted to GND.
2. With nothing on J2, connect Red and Black, after checking their polarity with a meter. With SW1 on, J2 5V should
   read about 4.7 to 5.0 V, and Green should stay at 0 V. Don't go on until this is right.
3. Slide SW1 to OFF. J2 5V should fall to about 0 V. If ON and OFF are the other way round, mark them to match.
4. Disconnect Red, connect only 5V, GND and 3V3 to the ESP32 board, slide SW1 to ON, then reconnect Red. The ESP32
   should start. RX and MON should read about 3.3 V, and TX 0 V.
5. With Green still not connected to the panel, touch TX to 3V3. Green should rise to nearly 12 V, and MON should
   drop to about 0.1 V.
6. Touch J1 YEL to RED, with the panel's Yellow not connected. RX should drop to about 0.1 V.
7. Power off, connect everything, and check that keypad messages appear in the log.
8. Restart the ESP32 while it is on the bus, and check that the panel's other keypads are undisturbed.
