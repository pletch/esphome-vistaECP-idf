# Archived interface circuits

These are the earlier circuits for connecting an ESP32 to the ECP bus. They are kept for reference and for anyone
who already has one. **For a new build, use the [simple board](../simple/README.md), its
[bus-powered version](../simple_powered/README.md) or the [isolated board](../isolated/README.md).**

If you already use one of these, nothing needs to change. They work with the default `invert_rx: true` and
`invert_monitor: true`. The new boards need both set to `false`, so change the settings if you switch.

None of these circuits has surge protection on the bus lines. The drawings show a WeMos D1 mini (ESP8266), which this
component doesn't support. Use the ESP32 pins listed on the drawing, or others that suit your board, and match them in
your YAML.

| Circuit | Isolated | Receive and monitor | Transmit |
|---|---|---|---|
| [Optocoupler transmit](#optocoupler-transmit) | No | Resistor dividers | Optocoupler |
| [Transistor transmit](#transistor-transmit) | No | Resistor dividers | Two transistors |
| [Isolated, by aselle](#isolated-by-aselle) | Yes | Transistor and optocoupler | Optocoupler |
| [Isolated, optocouplers only](#isolated-optocouplers-only) | Yes | Optocoupler | Optocoupler |

## Optocoupler transmit

Formerly the recommended circuit in the main README.

<img src="master_non_is_simple.png" width="60%">

There is also an [earlier drawing](ECPInterface.png) of this circuit, with a 4N26 and a 220 ohm resistor.

## Transistor transmit

<img src="master_noopto.png" width="60%">

## Isolated, by aselle

Contributed by [aselle](https://github.com/aselle/esphome-vistaECP). It works well in practice, but needs more parts
than the circuits above. The transistors ahead of the receive optocouplers keep the load on the bus lines low.

<img src="aselle_isolated_schematic.png" width="80%">

## Isolated, optocouplers only

Don't connect the panel ground to the ESP32 ground.

<img src="master_gnd_isolated.png" width="60%">
