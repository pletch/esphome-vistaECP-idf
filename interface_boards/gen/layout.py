#!/usr/bin/env python3
"""The two simple (non-isolated) ECP interface boards: perf board layouts, netlist check, drawings.

Each layout is data: parts with their pads, and the bare wires on the underside. Running the
script checks both against their netlists (every net joined, no two nets touching, no hole used
twice) and writes schematic.svg, layout.svg and layout_underside.svg into ../simple and
../simple_powered. build_html.py makes their HTML build guides from the same data.

    python3 interface_boards/gen/layout.py
"""

from dataclasses import dataclass
from html import escape
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent


@dataclass
class Board:
    name: str  # its folder
    title: str
    cols: int  # holes, 0.1 in pitch
    rows: int
    parts: dict
    wires: dict
    netlist: dict
    label: dict
    powered: bool = False

    @property
    def dir(self):
        return ROOT / self.name


# ref -> (kind, value, [(column, row, net, pin name)])
# Upright parts have their body over the first pad.
PARTS = {
    "J1": (
        "block",
        "ECP bus",
        [
            (0, 1, "YEL", "YEL"),
            (0, 3, "GND", "BLK"),
            (0, 5, "RED", "RED"),
            (0, 7, "GRN", "GRN"),
        ],
    ),
    "J2": (
        "header",
        "to ESP32",
        [
            (22, 1, "V33", "3V3"),
            (22, 2, "RX", "RX"),
            (22, 3, "GND", "GND"),
            (22, 4, "TX", "TX"),
            (22, 5, "MON", "MON"),
        ],
    ),
    # Surge protection. All three return to the Black run in row 3, close to J1.
    "D1": ("tvs", "SA15A", [(2, 1, "YEL", "K"), (2, 3, "GND", "A")]),
    "D2": ("tvs", "SA15A", [(3, 5, "RED", "K"), (3, 3, "GND", "A")]),
    "D3": ("tvs", "SA15A", [(2, 7, "GRN", "K"), (1, 3, "GND", "A")]),
    # Yellow receive
    "R4": ("res", "220k", [(3, 1, "YEL", "1"), (7, 1, "Q4B", "2")]),
    "R6": ("resv", "68k", [(8, 1, "Q4B", "1"), (8, 3, "GND", "2")]),
    "Q4": (
        "to92",
        "2N3904",
        [(9, 0, "RX", "C"), (9, 1, "Q4B", "B"), (9, 2, "GND", "E")],
    ),
    "R8": ("res", "10k", [(10, 0, "RX", "1"), (14, 0, "V33", "2")]),
    # Green transmit
    "Q1": (
        "to92",
        "2N3906",
        [(9, 5, "RED", "E"), (9, 6, "Q1B", "B"), (9, 7, "Q1C", "C")],
    ),
    "R12": ("res1w", "330R 1W", [(3, 7, "GRN", "1"), (8, 7, "Q1C", "2")]),
    "R10": ("resv", "22k", [(10, 6, "Q1B", "1"), (10, 5, "RED", "2")]),
    "R1": ("res", "10k", [(11, 6, "Q1B", "1"), (15, 6, "Q3C", "2")]),
    "R11": ("resv", "47k", [(15, 5, "Q3B", "1"), (15, 4, "GND", "2")]),
    "Q3": (
        "to92",
        "2N3904",
        [(16, 4, "GND", "E"), (16, 5, "Q3B", "B"), (16, 6, "Q3C", "C")],
    ),
    "R3": ("resv", "10k", [(17, 5, "Q3B", "1"), (17, 4, "TX", "2")]),
    "R13": ("resv", "10k", [(18, 4, "TX", "1"), (18, 3, "GND", "2")]),
    # Green monitor (optional: leave these four parts out if monitor_pin isn't used)
    "R5": ("res", "100k", [(3, 9, "GRN", "1"), (7, 9, "Q2B", "2")]),
    "R7": ("resv", "100k", [(8, 9, "Q2B", "1"), (8, 11, "GND", "2")]),
    "Q2": (
        "to92",
        "2N3904",
        [(9, 8, "MON", "C"), (9, 9, "Q2B", "B"), (9, 10, "GND", "E")],
    ),
    "R9": ("res", "10k", [(20, 1, "V33", "1"), (20, 5, "MON", "2")]),
}

# Bare tinned wires on the underside: net -> list of polylines.
WIRES = {
    "YEL": [[(0, 1), (3, 1)]],
    "GND": [
        [(0, 3), (23, 3), (23, 11), (8, 11)],
        [(9, 2), (9, 3)],
        [(16, 3), (16, 4)],
        [(15, 3), (15, 4)],
        [(9, 10), (9, 11)],
    ],
    "RED": [[(0, 5), (10, 5)]],
    "GRN": [[(0, 7), (3, 7)], [(2, 7), (2, 9), (3, 9)]],
    "Q4B": [[(7, 1), (9, 1)]],
    "RX": [[(9, 0), (10, 0), (10, 2), (22, 2)]],
    "V33": [[(14, 0), (20, 0), (20, 1), (22, 1)]],
    "Q1B": [[(9, 6), (11, 6)]],
    "Q1C": [[(8, 7), (9, 7)]],
    "Q3C": [[(15, 6), (16, 6)]],
    "Q3B": [[(15, 5), (17, 5)]],
    "TX": [[(17, 4), (22, 4)]],
    "Q2B": [[(7, 9), (9, 9)]],
    "MON": [[(9, 8), (20, 8), (20, 5), (22, 5)]],
}

# The netlist, written from the schematic independently of the layout above.
NETLIST = {
    "YEL": {"J1.YEL", "D1.K", "R4.1"},
    "RED": {"J1.RED", "D2.K", "Q1.E", "R10.2"},
    "GRN": {"J1.GRN", "D3.K", "R12.1", "R5.1"},
    "GND": {
        "J1.BLK", "J2.GND", "D1.A", "D2.A", "D3.A", "R6.2", "Q4.E",
        "R7.2", "Q2.E", "R11.2", "Q3.E", "R13.2",
    },
    "V33": {"J2.3V3", "R8.2", "R9.1"},
    "RX": {"J2.RX", "R8.1", "Q4.C"},
    "MON": {"J2.MON", "R9.2", "Q2.C"},
    "TX": {"J2.TX", "R13.1", "R3.2"},
    "Q4B": {"R4.2", "R6.1", "Q4.B"},
    "Q2B": {"R5.2", "R7.1", "Q2.B"},
    "Q3B": {"R3.1", "R11.1", "Q3.B"},
    "Q3C": {"Q3.C", "R1.2"},
    "Q1B": {"R1.1", "R10.1", "Q1.B"},
    "Q1C": {"Q1.C", "R12.2"},
}  # fmt: skip

# Label positions on the component side: (column, row, text-anchor).
LABEL = {
    "D1": (2.55, 2.2, "start"), "D2": (3.6, 4.4, "start"), "D3": (2.7, 6.3, "start"),
    "R4": (5, 1.12, "middle"), "R6": (7.7, 2.2, "end"), "Q4": (9, -0.75, "middle"),
    "R8": (12, 0.12, "middle"), "Q1": (8.3, 5.75, "end"), "R12": (5.5, 7.12, "middle"),
    "R10": (10.4, 5.25, "start"), "R1": (13, 6.12, "middle"), "R11": (14.6, 4.55, "end"),
    "Q3": (16.2, 7.0, "middle"), "R3": (17.45, 5.75, "start"), "R13": (17.6, 4.85, "start"),
    "R5": (5, 9.12, "middle"), "R7": (7.7, 10.7, "end"), "Q2": (9.95, 9.6, "start"),
    "R9": (19.45, 1.75, "end"),
}  # fmt: skip

SIMPLE = Board(
    "simple", "simple ECP interface board", 24, 12, PARTS, WIRES, NETLIST, LABEL
)

# ---- Bus-powered variant: the same board, three rows taller, with a 5 V regulator ---------------
# The Yellow, Green and monitor stages and J2's first five pins don't move. RED and GND come down
# columns 12 and 14 into the space between Q3 and the monitor run, which goes around the regulator.
POWERED = Board(
    "simple_powered",
    "bus-powered simple ECP interface board",
    24,
    15,
    PARTS
    | {
        "J2": ("header", "to ESP32", [*PARTS["J2"][2], (22, 6, "V5O", "5V")]),
        # L1 with C1 and C3 keeps U1's switching current off the bus's Red and Black.
        "L1": ("ind", "10 µH", [(12, 8, "RED", "1"), (13, 8, "V12F", "2")]),
        "C1": ("cap", "47 µF", [(13, 11, "V12F", "+"), (14, 11, "GND", "-")]),
        # Traco TSR 2-2450. Marked face towards row 14: the pins then read +Vin, GND, +Vout from the
        # left (datasheet, Oct 2026). Body 14.0 x 7.5 mm. No traces under it but its own.
        "U1": (
            "sip3",
            "TSR 2-2450",
            [
                (17, 11, "V12F", "VIN"),
                (18, 11, "GND", "GND"),
                (19, 11, "V5", "VOUT"),
            ],
        ),
        # 1206 on the underside, across U1's pins 1 and 2
        "C3": ("smd", "4.7 µF", [(17, 11, "V12F", "1"), (18, 11, "GND", "2")]),
        "C2": ("cap", "47 µF", [(16, 8, "V5", "+"), (15, 8, "GND", "-")]),
        # C&K TS01CQE, body 10.2 x 5.1 mm. Slid towards J1 it joins pins 1 and 2: 5 V on. Pins 2
        # and 3 are wired together, so the other position is off.
        "SW1": (
            "slide",
            "5V",
            [(18, 7, "V5", "1"), (19, 7, "V5S", "2"), (20, 7, "V5S", "3")],
        ),
        # Stops USB power on the ESP32 board from feeding back through U1 into the panel's Red.
        # Its upper lead crosses the monitor run in column 21.
        "D4": ("schottky", "1N5819", [(22, 9, "V5O", "K"), (20, 9, "V5S", "A")]),
    },
    WIRES
    | {
        "GND": [
            [(0, 3), (23, 3), (23, 14), (9, 14), (9, 10)],
            [(8, 11), (9, 11)],
            [(9, 2), (9, 3)],
            [(16, 3), (16, 4)],
            [(15, 3), (15, 4)],
            [(14, 3), (14, 11)],
            [(14, 9), (18, 9), (18, 11)],
            [(15, 8), (15, 9)],
        ],
        "RED": [[(0, 5), (12, 5), (12, 8)]],
        "V12F": [[(13, 8), (13, 12), (17, 12), (17, 11)]],
        "V5": [[(19, 11), (19, 8), (16, 8)], [(18, 8), (18, 7)]],
        "V5S": [[(19, 7), (20, 7), (20, 9)]],
        "V5O": [[(22, 6), (22, 9)]],
        "MON": [
            [(9, 8), (10, 8), (10, 13), (21, 13), (21, 5), (22, 5)],
            [(20, 5), (21, 5)],
        ],
    },
    NETLIST
    | {
        "RED": NETLIST["RED"] | {"L1.1"},
        "GND": NETLIST["GND"] | {"C1.-", "C2.-", "C3.2", "U1.GND"},
        "V12F": {"L1.2", "C1.+", "C3.1", "U1.VIN"},
        "V5": {"U1.VOUT", "C2.+", "SW1.1"},
        "V5S": {"SW1.2", "SW1.3", "D4.A"},
        "V5O": {"D4.K", "J2.5V"},
    },
    LABEL
    | {
        "L1": (11.2, 7.4, "end"),
        "C1": (12.1, 11.1, "end"),
        "C2": (15.5, 7.6, "middle"),
        "Q3": (17.05, 5.9, "start"),
        "SW1": (19, 6.55, "middle"),
        "C3": (17.5, 11.75, "middle"),
        "R3": (17.55, 5.4, "start"),
        "D4": (22.7, 9.9, "middle"),
        "U1": (18, 10.1, "middle"),
    },
    powered=True,
)
BOARDS = (SIMPLE, POWERED)

COLOR = {
    "V12F": "#e0559a", "V5": "#8a1a8a", "V5S": "#5b3fc4", "V5O": "#b0268c",
    "YEL": "#c99400", "RED": "#c1121f", "GRN": "#178a35", "GND": "#222222", "V33": "#d06a00",
    "RX": "#0b6fc2", "TX": "#7a3fb0", "MON": "#0f9aa8",
}  # fmt: skip

STYLE = """<style>
text{fill:#10131a;font-family:Arial,Helvetica,sans-serif}
.bg{fill:#fff}.pcb{fill:#e9d9a6;stroke:#5a6070}
.hole{fill:none;stroke:#c8973b;stroke-width:3;opacity:.6}.pad{fill:#10131a}
.wire{fill:none;stroke-width:6;stroke-linecap:round;stroke-linejoin:round;opacity:.65}
.lead{stroke:#5a6070;stroke-width:2}
.rbody{fill:#cfe0f5;stroke:#10131a;stroke-width:1.2}.r1w{fill:#f7c6cb;stroke:#10131a;stroke-width:1.2}
.tvs{fill:#444;stroke:#10131a}.band{stroke:#fff;stroke-width:3}
.to92{fill:#9aa0aa;fill-opacity:.6;stroke:#10131a;stroke-width:1.2}
.cap{fill:#3b4a6b;fill-opacity:.35;stroke:#10131a}.smd{fill:none;stroke:#10131a;stroke-width:1.6;stroke-dasharray:4 3}
.slide{fill:#c9ced8;fill-opacity:.8;stroke:#10131a}
.buck{fill:#1f6b3a;fill-opacity:.25;stroke:#10131a}
.blk{fill:#2f8a4c;stroke:#10131a}.hdr{fill:#222}.faint{opacity:.3}
.pl{font-size:12px}.pm{font-size:10.5px;fill:#5a6070}.pw{font-size:11px;fill:#fff;font-weight:600}
.sw{fill:none;stroke:#10131a;stroke-width:1.6;stroke-linejoin:round}
.rs{fill:#fff;stroke:#10131a;stroke-width:1.6}.sym{fill:#10131a}
.ring{fill:none;stroke:#5a6070}.term{fill:#fff;stroke:#10131a;stroke-width:1.8}
.sl{font-size:13px}.st{font-size:14px;font-weight:600}.sh{font-size:15px;font-weight:600;fill:#0b4f8a}
</style>"""


# ---- Check -------------------------------------------------------------------
def holes(poly):
    """Every hole a polyline passes over."""
    out = []
    for (c0, r0), (c1, r1) in zip(poly, poly[1:], strict=False):
        if c0 != c1 and r0 != r1:
            sys.exit(f"diagonal wire {poly}")
        n = max(abs(c1 - c0), abs(r1 - r0))
        dc, dr = (c1 > c0) - (c1 < c0), (r1 > r0) - (r1 < r0)
        out += [(c0 + dc * k, r0 + dr * k) for k in range(n + 1)]
    return out


def check(b):
    """Compare the layout with the netlist; return a list of errors."""
    errors, pad_at, pins, wire_at, parent = [], {}, {}, {}, {}

    def find(x):
        parent.setdefault(x, x)
        while parent[x] != x:
            x = parent[x]
        return x

    for ref, (kind, _, pads) in b.parts.items():
        for c, r, net, name in pads:
            if not (0 <= c < b.cols and 0 <= r < b.rows):
                errors.append(f"{ref} pad off the board at {(c, r)}")
            if kind == "smd":  # soldered onto other parts' pins
                if pad_at.get((c, r), ("", ""))[1] != net:
                    errors.append(f"{ref} has no {net} pin to solder to at {(c, r)}")
                pins.setdefault(net, set()).add(f"{ref}.{name}")
                continue
            if (c, r) in pad_at:
                errors.append(f"hole {(c, r)} used by {pad_at[(c, r)][0]} and {ref}")
            pad_at[(c, r)] = (ref, net)
            pins.setdefault(net, set()).add(f"{ref}.{name}")
    errors.extend(
        f"net {net}: layout {pins.get(net)} != schematic {b.netlist.get(net)}"
        for net in sorted(set(pins) | set(b.netlist))
        if pins.get(net) != b.netlist.get(net)
    )
    for net, polys in b.wires.items():
        for poly in polys:
            hs = holes(poly)
            for h in hs:
                if not (0 <= h[0] < b.cols and 0 <= h[1] < b.rows):
                    errors.append(f"{net} wire off the board at {h}")
                if pad_at.get(h, ("", net))[1] != net:
                    errors.append(f"{net} wire crosses {pad_at[h][0]}'s pad at {h}")
                if wire_at.setdefault(h, net) != net:
                    errors.append(f"hole {h} has wires of {wire_at[h]} and {net}")
            for h0, h1 in zip(hs, hs[1:], strict=False):
                parent[find(h0)] = find(h1)
    for net in b.netlist:
        pieces = {find(h) for h, (_, n) in pad_at.items() if n == net}
        if len(pieces) > 1:
            errors.append(f"net {net} is in {len(pieces)} pieces")
    return errors


# ---- Perf board drawing ------------------------------------------------------
P = 34  # pixels per hole


def text(x, y, s, cls="pl", anchor="middle"):
    return f'<text class="{cls}" x="{x:.0f}" y="{y:.0f}" text-anchor="{anchor}">{escape(s)}</text>'


def svg(w, h, label, body):
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" '
        f'role="img" aria-label="{escape(label)}">\n{STYLE}\n<rect class="bg" width="{w}" height="{h}"/>\n'
        + "\n".join(body)
        + "\n</svg>\n"
    )


def perfboard(b, under=False):
    """Component side, or the underside mirrored left to right."""
    w = 90 + (b.cols + 2) * P
    h = 70 + b.rows * P + 20

    def X(c):
        x = 90 + c * P
        return w - x if under else x

    def Y(r):
        return 60 + r * P

    def rect(cls, c0, r0, c1, r1, rx=3):
        x0, x1 = sorted((X(c0), X(c1)))
        return f'<rect class="{cls}" x="{x0:.1f}" y="{Y(r0):.1f}" width="{x1 - x0:.1f}" height="{Y(r1) - Y(r0):.1f}" rx="{rx}"/>'

    o = [rect("pcb", -0.5, -0.5, b.cols - 0.5, b.rows - 0.5, 6)]
    o += [text(X(c), Y(b.rows - 0.5) + 16, str(c), "pm") for c in range(0, b.cols, 5)]
    o += [text(X(b.cols + 1.3), Y(r) + 4, str(r), "pm") for r in range(0, b.rows, 5)]
    o += [
        f'<circle class="hole" cx="{X(c)}" cy="{Y(r)}" r="7"/>'
        for c in range(b.cols)
        for r in range(b.rows)
    ]
    wires = [
        f'<polyline class="wire" data-net="{net}" style="stroke:{COLOR.get(net, "#777")}" points="'
        + " ".join(f"{X(c)},{Y(r)}" for c, r in poly)
        + f'"><title>{net}</title></polyline>'
        for net, polys in b.wires.items()
        for poly in polys
    ]
    if not under:
        o += wires
    o.append('<g class="faint">' if under else "<g>")
    for ref, (kind, val, pads) in b.parts.items():
        (c0, r0, *_), (c1, r1, *_) = pads[0], pads[-1]
        o.append(f"<g><title>{ref} {val}</title>")
        if kind == "block":
            o.append(rect("blk", -1.9, 0.0, 0.45, 8.0))
        elif kind == "header":
            o.append(rect("hdr", c0 - 0.45, r0 - 0.45, c0 + 0.45, r1 + 0.45, 2))
        elif kind in ("res", "res1w"):
            o.append(
                f'<line class="lead" x1="{X(c0)}" y1="{Y(r0)}" x2="{X(c1)}" y2="{Y(r1)}"/>'
            )
            cls, half = ("r1w", 0.65) if kind == "res1w" else ("rbody", 0.47)
            if r0 == r1:
                m, ln = (c0 + c1) / 2, 1.77 if kind == "res1w" else 1.25
                o.append(rect(cls, m - ln, r0 - half, m + ln, r0 + half, 5))
            else:
                m = (r0 + r1) / 2
                o.append(rect(cls, c0 - half, m - 1.25, c0 + half, m + 1.25, 5))
        elif kind in ("resv", "tvs", "schottky"):
            o.append(
                f'<line class="lead" x1="{X(c0)}" y1="{Y(r0)}" x2="{X(c1)}" y2="{Y(r1)}"/>'
            )
            cls, rad = {
                "tvs": ("tvs", 0.71),
                "schottky": ("tvs", 0.53),
                "resv": ("rbody", 0.47),
            }[kind]
            o.append(
                f'<circle class="{cls}" cx="{X(c0)}" cy="{Y(r0)}" r="{rad * P:.1f}"/>'
            )
            if kind == "tvs":
                y = Y(r0) + (13 if r1 < r0 else -13)
                o.append(f'<path class="band" d="M{X(c0) - 19} {y}h38"/>')
            elif kind == "schottky":
                o.append(f'<path class="band" d="M{X(c0) - 14} {Y(r0) + 10}h28"/>')
        elif kind in ("cap", "ind"):
            rad = 3.15 if kind == "cap" else 3.0  # mm
            cx, cy = (X(c0) + X(c1)) / 2, (Y(r0) + Y(r1)) / 2
            o.append(
                f'<circle class="cap" cx="{cx}" cy="{cy}" r="{rad / 2.54 * P:.1f}"/>'
            )
            if kind == "cap":
                o.append(text(X(c0) + (X(c0) - X(c1)) * 0.36, cy - 8, "+"))
        elif kind == "smd":
            o.append(rect("smd", c0 - 0.15, r0 - 0.32, c1 + 0.15, r0 + 0.32, 2))
        elif kind == "slide":
            o.append(rect("slide", c0 - 1, r0 - 1, c1 + 1, r0 + 1, 2))
        elif kind == "sip3":
            # pin 1 is 4.4 mm from the end; the pins are 3.9 mm from one long side
            left = c0 - 4.42 / 2.54
            o.append(rect("buck", left, r0 - 1.5, left + 14 / 2.54, r0 + 1.5))
        elif kind == "to92":
            # Facing the flat with the legs down, the pins read E-B-C left to right. Seen from
            # above, that puts the flat on the left when E is the top pad, else on the right.
            flat = -1 if pads[0][3] == "E" else 1
            f = X(c0 + flat * 0.45)
            bulge = X(c0 - flat * 0.95)
            y0, y1 = Y(min(r0, r1) - 0.4), Y(max(r0, r1) + 0.4)
            o.append(
                f'<path class="to92" d="M{f} {y0}Q{bulge} {y0} {bulge} {(y0 + y1) / 2}T{f} {y1}z"/>'
            )
            o.append(
                f'<path class="lead" style="stroke:#10131a;stroke-width:3.5" d="M{f} {y0}V{y1}"/>'
            )
        o.append("</g>")
    o.append("</g>")
    if under:
        o += wires
    for ref, (kind, val, pads) in b.parts.items():
        for c, r, net, name in pads:
            o.append(
                f'<circle class="pad" data-net="{net}" cx="{X(c)}" cy="{Y(r)}" r="4.2">'
                f"<title>{ref}.{name} · {net}</title></circle>"
            )
            if kind == "block":
                o.append(text(X(-1.1), Y(r) + 4, name, "pw"))
            elif kind == "header":
                o.append(
                    text(
                        X(b.cols - 0.35),
                        Y(r) + 4,
                        name,
                        "pl",
                        "end" if under else "start",
                    )
                )
            elif kind == "sip3" and not under:
                o.append(
                    text(
                        X(c),
                        Y(r) - 9,
                        {"VIN": "1", "GND": "2", "VOUT": "3"}[name],
                        "pm",
                    )
                )
            elif kind == "to92" and not under:
                side = 0.62 if name and pads[0][3] == "C" else -0.62
                o.append(text(X(c + side), Y(r) - 9, name, "pm"))
        if under:
            (c0, r0, *_), (c1, r1, *_) = pads[0], pads[-1]
            if ref not in ("J1", "J2"):
                o.append(
                    text(
                        X((c0 + c1) / 2) + (0 if c0 != c1 else 10),
                        Y((r0 + r1) / 2) - 9,
                        ref,
                        "pm",
                    )
                )
        elif ref in b.label:
            c, r, anchor = b.label[ref]
            o.append(text(X(c), Y(r), f"{ref} {val}", "pl", anchor))
    if b.powered and not under:
        o.append(text(X(18), Y(12.35), "marked face this side", "pm"))
        o.append(text(X(17.5), Y(7.8), "ON", "pm"))
        o.append(text(X(20.5), Y(7.8), "OFF", "pm"))
    o.append(text(X(-0.8), Y(-0.45), "J1"))
    o.append(text(X(22), Y(-0.75), "J2 to ESP32"))
    side = "underside, mirrored" if under else "component side"
    return svg(w, h, f"Perf board layout, {b.cols} by {b.rows} holes, {side}", o)


# ---- Schematic ---------------------------------------------------------------
def schematic(b):
    s = []

    def wire(*pts):
        s.append(
            '<polyline class="sw" points="'
            + " ".join(f"{x},{y}" for x, y in pts)
            + '"/>'
        )

    def dot(x, y):
        s.append(f'<circle class="sym" cx="{x}" cy="{y}" r="3.5"/>')

    def gnd(x, y):
        s.append(
            f'<path class="sw" d="M{x} {y}v6M{x - 10} {y + 6}h20M{x - 6} {y + 11}h12M{x - 2} {y + 16}h4"/>'
        )

    def res_h(x0, x1, y, lab):
        wire((x0, y), (x1, y))
        s.append(
            f'<rect class="rs" x="{(x0 + x1) / 2 - 26}" y="{y - 8}" width="52" height="16" rx="2"/>'
        )
        s.append(text((x0 + x1) / 2, y - 14, lab, "sl"))

    def res_v(x, y0, y1, lab, left=False):
        wire((x, y0), (x, y1))
        s.append(
            f'<rect class="rs" x="{x - 8}" y="{(y0 + y1) / 2 - 22}" width="16" height="44" rx="2"/>'
        )
        s.append(
            text(
                x + (-14 if left else 14),
                (y0 + y1) / 2 + 4,
                lab,
                "sl",
                "end" if left else "start",
            )
        )

    def tvs(x, y0, lab):  # cathode at the top, anode to ground
        m = y0 + 40
        dot(x, y0)
        wire((x, y0), (x, y0 + 80))
        s.append(f'<path class="sym" d="M{x - 10} {m + 8}h20l-10 -16z"/>')
        s.append(f'<path class="sw" d="M{x - 15} {m - 12}l3 4h24l3 4"/>')
        s.append(text(x - 18, m + 4, lab, "sl", "end"))
        gnd(x, y0 + 80)

    def bjt(bx, by, lab, pnp=False, mirror=False):
        """Base at (bx, by). Returns the x of the legs, the collector y and the emitter y."""
        d = -1 if mirror else 1
        v = -1 if pnp else 1  # the emitter leaves downwards on an NPN, upwards on a PNP
        bar, leg = bx + 18 * d, bx + 36 * d
        s.append(f'<circle class="ring" cx="{bar + 8 * d}" cy="{by}" r="24"/>')
        wire((bx, by), (bar, by))
        s.append(f'<path class="sw" style="stroke-width:3" d="M{bar} {by - 14}v28"/>')
        wire((bar, by - 6 * v), (leg, by - 22 * v))
        wire((bar, by + 6 * v), (leg, by + 22 * v))
        if pnp:
            s.append(
                f'<path class="sym" d="M{bar + 4 * d} {by - 9}l{10 * d} -3l{-5 * d} -7z"/>'
            )
        else:
            s.append(
                f'<path class="sym" d="M{leg - d} {by + 21}l{-10 * d} -3l{5 * d} -7z"/>'
            )
        s.append(text(bar + 42 * d, by + 4, lab, "sl", "end" if mirror else "start"))
        return leg, by - 22 * v, by + 22 * v

    def term(x, y, lab, right=False):
        s.append(f'<circle class="term" cx="{x}" cy="{y}" r="6"/>')
        s.append(
            text(
                x + (12 if right else -12),
                y + 4,
                lab,
                "st",
                "start" if right else "end",
            )
        )

    def receiver(y0, title, wire_name, d, r_in, r_bias, q, r_pull, out):
        s.append(text(30, y0, title, "sh", "start"))
        y = y0 + 126
        wire((156, y), (330, y))
        term(150, y, f"J1 {wire_name}")
        if d:
            tvs(200, y, d)
        res_h(230, 310, y, r_in)
        dot(330, y)
        res_v(330, y, y + 80, r_bias, left=True)
        gnd(330, y + 80)
        leg, yc, ye = bjt(330, y, q)
        wire((leg, ye), (leg, y + 80))
        gnd(leg, y + 80)
        wire((leg, yc), (leg, y - 60), (634, y - 60))
        dot(500, y - 60)
        res_v(500, y - 60, y - 114, r_pull)
        s.append(text(500, y - 120, "3V3", "st"))
        term(640, y - 60, out, right=True)

    receiver(34, "Receive: Yellow to RX (inverting)", "Yellow", "D1 SA15A", "R4 220k", "R6 68k",
             "Q4 2N3904", "R8 10k", "J2 RX")  # fmt: skip
    receiver(314, "Monitor: Green to MON (inverting, optional)", "Green", None, "R5 100k", "R7 100k",
             "Q2 2N3904", "R9 10k", "J2 MON")  # fmt: skip

    s.append(text(30, 594, "Transmit: TX to Green (non-inverting)", "sh", "start"))
    y, top = 760, 640
    wire((634, y), (510, y))
    term(640, y, "J2 TX", right=True)
    dot(600, y)
    res_v(600, y, y + 80, "R13 10k")
    gnd(600, y + 80)
    res_h(520, 590, y, "R3 10k")
    dot(510, y)
    res_v(510, y, y + 80, "R11 47k")
    gnd(510, y + 80)
    leg, yc, ye = bjt(510, y, "Q3 2N3904", mirror=True)
    wire((leg, ye), (leg, y + 80))
    gnd(leg, y + 80)
    yb = y - 50
    wire((leg, yc), (leg, yb), (330, yb))
    res_h(350, 440, yb, "R1 10k")
    dot(330, yb)
    res_v(330, yb, top, "R10 22k")
    leg, yc, ye = bjt(330, yb, "", pnp=True, mirror=True)
    s.append(text(262, yb + 4, "Q1 2N3906", "sl", "end"))
    wire((leg, ye), (leg, top))
    dot(leg, top)
    wire((106, top), (330, top))
    term(100, top, "J1 Red")
    tvs(150, top, "D2 SA15A")
    yg = y + 60
    wire((leg, yc), (leg, yg), (106, yg))
    res_h(190, 280, yg, "R12 330 Ω 1 W")
    term(100, yg, "J1 Green")
    tvs(150, yg, "D3 SA15A")
    s.append(text(30, 954, "J1 Black and J2 GND are the common ground.", "sl", "start"))
    if not b.powered:
        return svg(760, 975, f"Schematic of the {b.title}", s)

    def cap(x, y0, lab, polar):
        dot(x, y0)
        wire((x, y0), (x, y0 + 34))
        s.append(f'<path class="sw" d="M{x - 12} {y0 + 34}h24M{x - 12} {y0 + 42}h24"/>')
        wire((x, y0 + 42), (x, y0 + 80))
        if polar:
            s.append(text(x - 9, y0 + 28, "+", "sl"))
        s.append(text(x + 10, y0 + 62, lab, "sl", "start"))
        gnd(x, y0 + 80)

    s.append(text(30, 1000, "Power: Red to 5 V for the ESP32", "sh", "start"))
    y = 1060
    wire((106, y), (340, y))
    term(100, y, "J1 Red")
    s.append(
        f'<path class="sw" style="fill:#fff" d="M130 {y}a10 10 0 0 1 20 0a10 10 0 0 1 20 0a10 10 0 0 1 20 0"/>'
    )
    s.append(text(160, y - 16, "L1 10 µH", "sl"))
    cap(205, y, "C1 47 µF", True)
    cap(282, y, "C3 4.7 µF", False)
    s.append(f'<rect class="rs" x="340" y="{y - 26}" width="110" height="52" rx="2"/>')
    s.append(text(395, y - 34, "U1 TSR 2-2450", "sl"))
    s.append(text(346, y + 4, "1 +Vin", "sl", "start"))
    s.append(text(444, y + 4, "+Vout 3", "sl", "end"))
    s.append(text(395, y + 21, "2 GND", "sl"))
    wire((395, y + 26), (395, y + 80))
    gnd(395, y + 80)
    wire((450, y), (500, y))
    cap(472, y, "C2 47 µF", True)
    # SW1, drawn open
    wire((504, y - 2), (533, y - 16))
    s.append(f'<circle class="term" cx="503" cy="{y}" r="3.5"/>')
    s.append(f'<circle class="term" cx="537" cy="{y}" r="3.5"/>')
    s.append(text(520, y - 24, "SW1", "sl"))
    s.append(text(503, y + 18, "1", "sl"))
    s.append(text(540, y + 18, "2, 3", "sl"))
    wire((541, y), (634, y))
    s.append(f'<path class="sym" d="M580 {y - 9}v18l16 -9z"/>')
    s.append(f'<path class="sw" d="M591 {y - 6}v-4h6v20h6v-4"/>')
    s.append(text(592, y - 18, "D4 1N5819", "sl"))
    term(640, y, "J2 5V", right=True)
    s.append(
        text(
            30,
            1190,
            "D2 (above) also protects U1. Q1 and R10 take Red ahead of L1.",
            "sl",
            "start",
        )
    )
    return svg(760, 1210, f"Schematic of the {b.title}", s)


def main():
    for b in BOARDS:
        if errors := check(b):
            sys.exit(f"{b.name}:\n" + "\n".join(errors))
        pins = sum(len(p[2]) for p in b.parts.values())
        print(f"{b.name}: {len(b.netlist)} nets, {pins} pins, all joined, no shorts")
        for name, body in (
            ("schematic.svg", schematic(b)),
            ("layout.svg", perfboard(b)),
            ("layout_underside.svg", perfboard(b, under=True)),
        ):
            (b.dir / name).write_text(body)


if __name__ == "__main__":
    main()
