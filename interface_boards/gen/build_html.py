#!/usr/bin/env python3
"""Write the interactive build guides of the two simple boards, from layout.py and each bom.csv.

python3 interface_boards/gen/build_html.py
"""

import csv
from html import escape
import json
import re
import sys

import layout as L

KEYS = {"simple": "ecp-simple-board", "simple_powered": "ecp-simple-powered-board"}

NET_INFO = {
    "YEL": "Yellow: data from the panel, 0 / 12 V.",
    "RED": "Red: panel +12 V (11 to 14.5 V). Feeds Q1's emitter and R10.",
    "GND": "Black: panel ground, shared with the ESP32.",
    "GRN": "Green: data to the panel. Q1 drives it through R12; Q2 watches it through R5.",
    "V33": "3.3 V from the ESP32: the pull-ups R8 and R9.",
    "RX": "Yellow, inverted, 0 / 3.3 V: Q4's collector to rx_pin.",
    "MON": "Green, inverted, 0 / 3.3 V: Q2's collector to monitor_pin.",
    "TX": "tx_pin into R3. R13 holds it low while the ESP32 boots.",
    "Q4B": "Q4 base (Yellow divider R4 / R6).",
    "Q2B": "Q2 base (Green divider R5 / R7).",
    "Q3B": "Q3 base (R3 / R11).",
    "Q3C": "Q3 collector: pulls Q1's base down through R1.",
    "Q1B": "Q1 base (R1 / R10).",
    "Q1C": "Q1 collector, into R12.",
    "V12F": "Red after L1: U1's filtered 12 V input.",
    "V5": "U1's 5 V output, before SW1.",
    "V5S": "5 V after SW1, into D4. Off when SW1 is off.",
    "V5O": "About 4.7 V after D4, to the ESP32 board's 5V pin.",
}

BUILD = [
    ("Cut the board", ("Cut a pad-per-hole board to 24 × 12 holes (about 61 × 31 mm). Don't use stripboard: its strips "
     "would short the layout.")),
    ("Bare wires", ("Solder the runs on the underside from the wiring list below, using the underside view. Adjacent runs are "
     "0.1 in apart, so check each one for bridges as you go.")),
    ("Horizontal resistors", ("R1, R4, R5, R8 and R9 lie flat. R12 (1 W) also lies flat, about 2 mm off the board so it can "
     "cool.")),
    ("Upright resistors", "R3, R6, R7, R10, R11 and R13 stand with the body over the circled pad."),
    ("Transistors", ("The thick black bar marks the flat face. Facing it with the legs down, a 2N3904 or 2N3906 reads E-B-C "
     "from left to right: check your parts' datasheets. Q1 is the 2N3906. Q1 and Q3 face the opposite way to Q2 and Q4.")),
    ("TVS diodes", ("D1, D2 and D3 stand on the banded (cathode) end, on the Yellow, Red or Green pad. The long lead goes to "
     "the Black run in row 3. Sleeve D3's lead, which passes over other parts' pads.")),
    ("Connectors", "J1 with its wire entries facing off the left edge, then J2."),
]  # fmt: skip

BUILD_POWERED = [
    ("Cut the board", "Cut a pad-per-hole board to 24 × 15 holes (about 61 × 38 mm). Don't use stripboard: its strips would short the layout."),
    ("Bare wires", "Solder the runs on the underside from the wiring list below, using the underside view. Use 22 AWG or heavier for RED, V12F, V5, V5S, V5O and GND. Adjacent runs are 0.1 in apart, so check each one for bridges as you go."),
    ("C3", "Solder this 1206 capacitor on the underside, across U1's pin 1 and 2 pads (17,11 and 18,11). Leave the holes open for U1's pins."),
    *BUILD[2:5],
    ("Diodes", "D1, D2 and D3 stand on the banded (cathode) end, on the Yellow, Red or Green pad. The long lead goes to the Black run in row 3. Sleeve D3's lead, which passes over other parts' pads. D4 stands on its banded end at 22,9, and its long lead goes to 20,9."),
    ("U1", "Its marked face goes towards row 14, so that pin 1 is on the J1 side. Turned round, the 12 V input and the 5 V output swap, so check pin 1 against the marking before soldering."),
    ("L1, C1 and C2", "L1 goes in either way round. C1's + lead goes in column 13 and C2's in column 16: the stripe on the case marks the - lead."),
    ("SW1", "Its three pins go in row 7, columns 18 to 20, either way round. Slid towards J1 it is on. Mark ON and OFF beside it. Without a switch, fit a 2-pin header at 18,7 and 19,7: jumper on is ON."),
    BUILD[-1],
]  # fmt: skip

TEST = [
    ("No shorts", "With nothing connected, neither RED nor 3V3 should read as a short to GND."),
    ("Logic side", "With nothing on J1, connect only 3V3 and GND on J2. RX and MON should read about 3.3 V, and TX 0 V."),
    ("Red and Black only", "Check their polarity with a meter, then connect them. Green should stay at 0 V."),
    ("Transmit and monitor", ("With the panel's Green not connected, touch TX to 3V3. Green should rise to nearly 12 V, and "
     "MON should drop to about 0.1 V.")),
    ("Receive", "With the panel's Yellow not connected, touch J1 YEL to RED. RX should drop to about 0.1 V."),
    ("On the bus", "Power off, connect everything, and check that keypad messages appear in the log."),
    ("Restart", "Restart the ESP32 while it is on the bus, and check that the panel's other keypads are undisturbed."),
]  # fmt: skip

TEST_POWERED = [
    ("No shorts", "With nothing connected, none of RED, 3V3 and 5V should read as a short to GND."),
    ("5 V supply", "With nothing on J2, check the polarity of Red and Black with a meter, then connect them. With SW1 on, J2 5V should read about 4.7 to 5.0 V, and Green should stay at 0 V. Don't go on until this is right."),
    ("SW1", "Slide it to OFF. J2 5V should fall to about 0 V. If ON and OFF are the other way round, mark them to match."),
    ("Logic side", "Disconnect Red, connect only 5V, GND and 3V3 to the ESP32 board, slide SW1 to ON, then reconnect Red. The ESP32 should start. RX and MON should read about 3.3 V, and TX 0 V."),
    *TEST[3:],
]  # fmt: skip

# title, top and height of its part of the schematic, explanation
SHEETS = [
    ("Yellow receive (Q4)", 22, 265,
     ("<p>R4 and R6 divide Yellow down onto Q4's base. When Yellow is high, Q4 turns on and pulls RX low, so this stage "
     "<b>inverts</b>. It switches somewhere between 2.5 and 4.5 V, depending on the parts, and takes about 50 µA from "
     "Yellow.</p><p>The ESP32's input only ever sees the 3.3 V pull-up or ground, never a divided-down bus voltage. "
     "D1 clamps surges on Yellow.</p>")),
    ("Green monitor (Q2), optional", 302, 265,
     ("<p>The same circuit watches Green, so the firmware can see other devices' replies. It also <b>inverts</b>. Its "
     "divider is the same as Yellow's, so it also switches between 2.5 and 4.5 V and takes about 50 µA.</p><p>If you don't use <code>monitor_pin</code>, leave out Q2, "
     "R5, R7 and R9.</p>")),
    ("Green transmit (Q3 and Q1)", 600, 330,
     ("<p>TX high turns on Q3, which pulls Q1's base down through R1, and Q1 drives Green high from Red through R12. "
     "The two inversions cancel, so this path is <b>non-inverting</b>.</p><p>R13, R11 and R10 keep it off while "
     "the ESP32 boots or is unpowered.</p><p>R12 limits the current into a shorted Green to about 45 mA. It "
     "then dissipates up to 0.65 W, so it is a 1 W part.</p>")),
]  # fmt: skip

SHEET_POWER = (
    "Power (U1)", 985, 190,
    (
        "<p>U1 is a switching step-down regulator that makes 5 V from Red. It is over 90% efficient, so it needs no heatsink.</p>"
        "<p>L1, C1 and C3 keep its switching current off the keypad bus. C2 helps with the ESP32's Wi-Fi current peaks.</p>"
        "<p>SW1 cuts the 5 V to the ESP32, so that a USB cable can be connected safely. It is drawn open (off).</p>"
        "<p>D4 stops USB power on the ESP32 board from feeding back through U1 into the panel's Red. It drops the output to "
        "about 4.7 V, which suits the 5V pin of a board with its own 3.3 V regulator.</p>"
    ),
)  # fmt: skip

CSS = """
:root{color-scheme:light dark;--bg:light-dark(#fff,#0f1217);--ink:light-dark(#10131a,#e6e8ee);
--mute:light-dark(#5a6070,#9aa1b0);--line:light-dark(#d9dce3,#2a303b);--sig:light-dark(#0b4f8a,#6aaee8);
--red:light-dark(#c1121f,#ff5a63);--fill:light-dark(#f6f7f9,#161a21);--warn:light-dark(#b45309,#f59e0b)}
*{box-sizing:border-box;min-width:0}
body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.55 Arial,Helvetica,sans-serif;overflow-x:clip}
main{max-width:1280px;margin:0 auto;padding:28px 16px 64px}
h1{font-size:clamp(28px,3.6vw,42px);line-height:1.08;margin:0 0 10px}
h2{font-size:25px;margin:48px 0 12px;scroll-margin-top:60px}h3{font-size:19px;margin:28px 0 8px}
p{max-width:76ch}.lede,.mute{color:var(--mute)}
nav.toc{position:sticky;top:0;z-index:5;background:var(--bg);border-bottom:1px solid var(--line);padding:8px 0;
display:flex;gap:6px 16px;flex-wrap:wrap;font-size:14px}
a{color:var(--sig)}nav.toc a{text-decoration:none}
.key,.warn{border-left:4px solid var(--red);padding:4px 0 4px 16px;margin:18px 0;max-width:90ch}
.warn{border-color:var(--warn)}
figure{margin:0 0 24px}figcaption{color:var(--mute);font-size:14.5px;margin-top:8px;max-width:84ch}
.scroll{overflow-x:auto}svg{display:block;height:auto;width:100%;border-radius:6px}svg.board{min-width:820px}
table{border-collapse:collapse;width:100%;font-size:14.5px}
th,td{text-align:left;padding:7px 9px;border-bottom:1px solid var(--line);vertical-align:top}
code{font-size:13px}pre{background:var(--fill);padding:12px;overflow-x:auto}
ul{padding-left:22px;max-width:84ch}li{margin:0 0 9px}
.steps{list-style:none;padding-left:0;max-width:84ch}.steps li{display:grid;grid-template-columns:28px 1fr;gap:2px}
.steps input{margin-top:4px;width:18px;height:18px}
.stage{display:grid;gap:8px 28px;grid-template-columns:minmax(0,1.4fr) minmax(0,1fr);align-items:start}
@media(max-width:900px){.stage{grid-template-columns:1fr}}
.toolbar,.chips{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:8px 0}
button{font:inherit;font-size:13.5px;border:1px solid var(--line);background:var(--fill);color:var(--ink);
border-radius:6px;padding:4px 10px;cursor:pointer}
button[aria-pressed=true]{background:var(--sig);color:var(--bg);border-color:var(--sig)}
.chip span{display:inline-block;width:10px;height:10px;border-radius:2px;margin-right:6px}
.chip.on{outline:2px solid var(--sig)}
#netinfo{min-height:4.2em;font-size:14.5px;background:var(--fill);border:1px solid var(--line);border-radius:6px;
padding:8px 12px;margin:8px 0}
#wires tbody tr{cursor:pointer}tr.hl td{background:light-dark(#fff4c4,#3a3410)}
svg.board [data-net]{cursor:pointer}svg.board.hlon [data-net]:not(.on){opacity:.12}
svg.board.hlon .wire.on{stroke-width:9;opacity:1}
@media print{nav.toc,.toolbar,.chips,#netinfo{display:none}#v-under{display:block!important}svg.board{min-width:0}}
"""

JS = r"""
const NET=__NET__,KEY='__KEY__',$=s=>[...document.querySelectorAll(s)],id=s=>document.getElementById(s);
let locked=null;
function show(n){
  for(const b of $('svg.board')){b.classList.toggle('hlon',!!n);
    for(const e of b.querySelectorAll('[data-net]'))e.classList.toggle('on',e.dataset.net===n)}
  for(const c of $('.chip'))c.classList.toggle('on',c.dataset.net===n);
  for(const r of $('#wires tr[data-net]'))r.classList.toggle('hl',r.dataset.net===n);
  id('netinfo').innerHTML=n?'<b>'+n+'</b> '+NET[n].info+'<br><span class=mute>Pins: '+NET[n].pins.join(', ')+'</span>':
    'Hover over or tap a wire, pad or net name to highlight that net on both views. Tap again to clear.'}
function lock(n){locked=locked===n?null:n;show(locked)}
for(const b of $('svg.board')){
  b.addEventListener('mouseover',e=>{const t=e.target.closest('[data-net]');if(!locked)show(t?t.dataset.net:null)});
  b.addEventListener('mouseleave',()=>{if(!locked)show(null)});
  b.addEventListener('click',e=>{const t=e.target.closest('[data-net]');lock(t?t.dataset.net:null)})}
for(const c of $('.chip'))c.addEventListener('click',()=>lock(c.dataset.net));
for(const r of $('#wires tr[data-net]'))r.addEventListener('click',e=>{if(e.target.tagName!=='INPUT')lock(r.dataset.net)});
for(const b of $('[data-view]'))b.addEventListener('click',()=>{
  for(const o of $('[data-view]'))o.setAttribute('aria-pressed',o===b);
  id('v-comp').hidden=b.dataset.view!=='comp';id('v-under').hidden=b.dataset.view!=='under'});
let st={};try{st=JSON.parse(localStorage.getItem(KEY)||'{}')}catch(e){}
const save=()=>{try{localStorage.setItem(KEY,JSON.stringify(st))}catch(e){}};
function count(){const a=$('#wires input');id('wcount').textContent=a.filter(c=>c.checked).length+' of '+a.length+' done'}
for(const c of $('input[data-k]')){c.checked=!!st[c.dataset.k];
  c.addEventListener('change',()=>{st[c.dataset.k]=c.checked;save();count()})}
id('reset').addEventListener('click',()=>{if(confirm('Clear every tick on this page?')){st={};save();
  for(const c of $('input[data-k]'))c.checked=false;count()}});
show(null);count();
"""


def inline(svg, cls, box=None):
    """An SVG from layout.py for use inside the page: its styles go in the page's own CSS."""
    svg = svg.replace(L.STYLE, "")
    size = f'viewBox="{box}"' if box else re.search(r'viewBox="[^"]*"', svg).group()
    return re.sub(
        r'viewBox="[^"]*" width="\d+" height="\d+"',
        f'class="{cls}" {size}',
        svg,
        count=1,
    )


def steps(prefix, items):
    return "".join(
        f'<li><input type=checkbox data-k="{prefix}{i}" aria-label="done"><div><b>{escape(t)}.</b> {escape(d)}</div></li>'
        for i, (t, d) in enumerate(items)
    )


def wire_rows(b):
    pad_at = {
        (c, r): f"{ref}.{name}"
        for ref, (kind, _, pads) in b.parts.items()
        if kind != "smd"
        for c, r, _, name in pads
    }
    runs = [(net, poly) for net, polys in b.wires.items() for poly in polys]
    out = []
    for i, (net, poly) in enumerate(runs):
        ends = [
            pad_at.get(p, f"{net} run at {p[0]},{p[1]}") for p in (poly[0], poly[-1])
        ]
        route = " → ".join(f"{c},{r}" for c, r in poly)
        out.append(
            f'<tr data-net="{net}"><td><input type=checkbox data-k="w{i}" aria-label="done"></td><td>{net}</td>'
            f"<td>{ends[0]}</td><td>{ends[1]}</td><td><code>{route}</code></td></tr>"
        )
    return len(out), "\n".join(out)


def part_rows(b):
    out = []
    for r in csv.DictReader((b.dir / "bom.csv").open(newline="")):
        part = escape(r["Manufacturer Part Number"])
        for key, prefix in (("Manufacturer", ""), ("Mouser Part Number", "Mouser ")):
            if r[key] and r[key] != "(any)":
                part += f"<br><span class=mute>{prefix}{escape(r[key])}</span>"
        cells = (
            escape(r["Ref"]),
            part,
            escape(r["Description"]),
            r["Qty"],
            escape(r["Notes"]),
        )
        out.append("<tr>" + "".join(f"<td>{c}</td>" for c in cells) + "</tr>")
    return "\n".join(out)


def page(b):
    sheets = [*SHEETS, SHEET_POWER] if b.powered else SHEETS
    # the page has its own headings for the three parts
    schematic = re.sub(r'<text class="sh".*?</text>', "", L.schematic(b))
    circuit = "".join(
        f'<h3>{t}</h3><div class="stage"><div>{inline(schematic, "sch", f"0 {top} 760 {h}")}</div><div>{txt}</div></div>'
        for t, top, h, txt in sheets
    )
    chips = "".join(
        f'<button class="chip" data-net="{n}"><span style="background:{L.COLOR.get(n, "#777")}"></span>{n}</button>'
        for n in b.netlist
    )
    nets = {n: {"info": NET_INFO[n], "pins": sorted(p)} for n, p in b.netlist.items()}
    n_wires, wires = wire_rows(b)
    drawing_css = L.STYLE.removeprefix("<style>").removesuffix("</style>")
    if b.powered:
        heading = "Bus-powered simple ECP interface board (not isolated)"
        lede = """The <a href="../simple/simple_board.html">simple board</a> with a 5 V regulator added, so the panel's keypad bus
powers the ESP32 and no other supply is needed. It carries Yellow (receive), Green (transmit) and, optionally, the Green monitor."""
        warn = """<div class="warn"><b>Turn SW1 off before connecting USB,</b> and unplug USB before turning it back on. Otherwise this
board's 5 V can reach the computer's USB port. The receive, transmit and monitor circuits still work with SW1 off. USB also joins the
panel's ground to the computer's; a laptop running on its battery avoids that. <a href="#usb">More about USB</a>.</div>"""
        protection = """<li><b>D2</b> also protects U1, whose input is rated to 36 V.</li>
<li><b>SW1</b> keeps this board's 5 V out of the computer's USB port.</li>
<li><b>D4 (1N5819)</b> keeps USB power out of the panel's Red, even if SW1 is left on.</li>"""
        size = "61 × 38 mm"
        usb = """<h3 id="usb">Connecting USB</h3>
<ol><li>Slide SW1 to OFF. The ESP32 stops.</li><li>Plug in USB. The ESP32 restarts on USB power, and can stay on the bus.</li>
<li>When finished, unplug USB, then slide SW1 to ON.</li></ol>
<p><b>USB also joins the panel's ground to the computer's</b>, and SW1 doesn't change that:</p>
<ul><li>A laptop running on its battery, with nothing else grounded plugged into it, is the safest choice.</li>
<li>Before using a grounded computer, measure AC and DC volts between the panel's Black and the metal shell of the computer's USB
connector. If either is more than about 1 V, use a laptop on battery instead.</li>
<li>Don't leave USB connected permanently, or during a thunderstorm. For a permanent USB connection, use the
<a href="../isolated/isolated_board.html">isolated board</a>.</li>
<li>Updating over Wi-Fi avoids all of this.</li></ul>
<p>If your ESP32 board has a diode between its USB port and its 5V pin, as Espressif's DevKitC boards do, SW1 can stay on. To check,
disconnect everything from the ESP32 board and set a multimeter to diode mode. Put the red probe on the USB connector's 5 V (VBUS)
contact and the black probe on the 5V pin, then swap them. About 0.2 to 0.4 V one way and open the other means there is a diode. Near zero
both ways means there isn't. If the result isn't clear, use SW1.</p>"""
        build, test = BUILD_POWERED, TEST_POWERED
        pin5 = """<tr><td>J2 5V</td><td>The ESP32 board's <b>5V</b> (VIN) pin. Never its 3V3 pin</td></tr>"""
        supply = """<li><b>Check the panel's auxiliary current budget.</b> With Wi-Fi, expect very roughly 50 to 80 mA from Red on average
and brief peaks of about 250 mA. Measure yours, and add it to the keypads and other devices on the bus. It also runs from the
panel's backup battery in a power cut, which keeps the ESP32 up but shortens the standby time.</li>"""
    else:
        heading = "Simple ECP interface board (not isolated)"
        lede = """Four transistors, three surge-protection diodes and a handful of resistors between a Vista panel's keypad bus
and an ESP32. It carries Yellow (receive), Green (transmit) and, optionally, the Green monitor."""
        warn = protection = pin5 = usb = ""
        size = "61 × 31 mm"
        build, test = BUILD, TEST
        supply = """<li><b>Red only powers the Green driver.</b> The ESP32 needs its own supply, such as USB. To run it from Red, build the
<a href="../simple_powered/simple_powered_board.html">bus-powered board</a> instead.</li>"""
    return f"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{heading}: build guide</title>
<style>{CSS}{drawing_css}</style></head><body>
<main>
<h1>{heading}</h1>
<p class="lede">{lede}</p>
<nav class="toc"><a href="#circuit">Circuit</a><a href="#protection">Protection</a><a href="#board">Board</a>
<a href="#parts">Parts</a><a href="#build">Build order</a><a href="#wiring">Wiring list</a><a href="#pins">Connections</a>
<a href="#bringup">Bring-up</a><a href="#firmware">Firmware</a></nav>

<div class="key"><b>Set <code>invert_rx: false</code> and <code>invert_monitor: false</code></b> for this board. Q4 and Q2
already invert Yellow and Green. TX needs no setting.</div>
<div class="warn"><b>This board joins the ESP32's ground to the panel's.</b> If the ESP32 has wired Ethernet, or connects to
anything else that is grounded, use the <a href="../isolated/isolated_board.html">isolated board</a> instead.</div>
{warn}

<h2 id="circuit">Circuit</h2>
{circuit}

<h2 id="protection">Protection</h2>
<ul>
<li><b>D1, D2, D3 (SA15A)</b> clamp surges on Yellow, Red and Green to about 24 V, below the transistors' 40 V rating. The 15 V
standoff is above the 14.5 V Red can reach while the panel charges its battery. They are unidirectional, so they also clamp
negative surges to about a volt.</li>
<li><b>R4 and R5</b> limit what reaches the bases of Q4 and Q2 to microamps.</li>
{protection}
<li><b>There is no reverse-polarity protection.</b> With Red and Black swapped, D2 conducts and shorts the panel's keypad
supply, so check the wiring with a meter first.</li>
</ul>

<h2 id="board">Board layout</h2>
<p>{b.cols} × {b.rows} holes, about {size}. The colored lines are bare tinned wire on the underside; there are no insulated
wires. Upright parts have their body over the circled pad. The white bar on a diode is its cathode band, and the black bar on a
transistor is its flat face.</p>
<div class="toolbar"><button data-view="comp" aria-pressed="true">Component side</button>
<button data-view="under" aria-pressed="false">Underside (mirrored)</button></div>
<div id="netinfo"></div>
<figure id="v-comp"><div class="scroll">{inline(L.perfboard(b), "board")}</div>
<figcaption>Component side.</figcaption></figure>
<figure id="v-under" hidden><div class="scroll">{inline(L.perfboard(b, under=True), "board")}</div>
<figcaption>Underside, mirrored left to right to match the board turned over: J1 is now on the right.</figcaption></figure>
<div class="chips">{chips}</div>

<h2 id="parts">Parts</h2>
<p>The same list is in <code>bom.csv</code>.</p>
<div class="scroll"><table><thead><tr><th>Ref</th><th>Part</th><th>Description</th><th>Qty</th><th>Notes</th></tr></thead>
<tbody>{part_rows(b)}</tbody></table></div>

<h2 id="build">Build order</h2>
<ol class="steps">{steps("b", build)}</ol>

<h2 id="wiring">Wiring list</h2>
<p>{n_wires} bare runs, grouped by net. Coordinates are column,row on the component side, and the route lists the corners. Tap a
row to highlight that net on the board. <span id="wcount" class="mute"></span> <button id="reset">Clear all ticks</button></p>
<div class="scroll"><table id="wires"><thead><tr><th></th><th>Net</th><th>From</th><th>To</th><th>Route</th></tr></thead>
<tbody>{wires}</tbody></table></div>

<h2 id="pins">Connections</h2>
<div class="scroll"><table><thead><tr><th>Terminal</th><th>Goes to</th></tr></thead><tbody>
<tr><td>J1 YEL</td><td>Panel Yellow (data from the panel)</td></tr>
<tr><td>J1 BLK</td><td>Panel Black (ground)</td></tr>
<tr><td>J1 RED</td><td>Panel Red (+12 V)</td></tr>
<tr><td>J1 GRN</td><td>Panel Green (data to the panel)</td></tr>
<tr><td>J2 3V3</td><td>The ESP32 board's 3.3 V <b>output</b></td></tr>
<tr><td>J2 RX</td><td><code>rx_pin</code></td></tr>
<tr><td>J2 GND</td><td>Ground</td></tr>
<tr><td>J2 TX</td><td><code>tx_pin</code></td></tr>
<tr><td>J2 MON</td><td><code>monitor_pin</code></td></tr>
{pin5}
</tbody></table></div>
<ul>
{supply}
<li>Don't use GPIOs that are strapping pins on your ESP32 variant: the pull-ups on RX and MON and the pull-down on TX would
affect how it boots.</li>
</ul>

{usb}

<h2 id="bringup">Bring-up</h2>
<ol class="steps">{steps("t", test)}</ol>

<h2 id="firmware">Firmware</h2>
<pre><code>vista_alarm_panel:
  invert_rx: false       # Q4 already inverts Yellow
  invert_monitor: false  # Q2 already inverts Green</code></pre>
<p>Both default to <code>true</code>, which won't work with this board.</p>
</main>
<script>{JS.replace("__NET__", json.dumps(nets)).replace("__KEY__", KEYS[b.name])}</script>
</body></html>
"""


for board in L.BOARDS:
    if errors := L.check(board):
        sys.exit("\n".join(errors))
    out = board.dir / f"{board.name}_board.html"
    out.write_text(page(board))
    print("wrote", out.relative_to(L.ROOT))
