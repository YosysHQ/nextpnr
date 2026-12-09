#!/usr/bin/env python3
import argparse
import json
import re
import sys
from os import path

sys.path.append(path.join(path.dirname(__file__), "../../.."))
from himbaechel_dbgen.chip import *

parser = argparse.ArgumentParser(description="import MachXO2 routing and bels from Project Trellis")
parser.add_argument("--device", type=str, help="target device")
parser.add_argument("--bba", type=str, required=True, help="output bba file")
parser.add_argument("-L", "--libdir", type=str, action="append", help="extra Python library path")
args = parser.parse_args()

sys.path += args.libdir
import pytrellis
import database
import timing_dbs
import pip_classes

def package_shortname(long_name, family):
    if long_name.startswith("CABGA"):
        if (family == "MachXO"):
            return "B" + long_name[5:]
        else:
            return "BG" + long_name[5:]
    elif long_name.startswith("CSBGA"):
        if (family == "MachXO"):
            return "M" + long_name[5:]
        else:
            return "MG" + long_name[5:]
    elif long_name.startswith("CSFBGA"):
        return "MG" + long_name[6:]
    elif long_name.startswith("UCBGA"):
        return "UMG" + long_name[5:]
    elif long_name.startswith("FPBGA"):
        return "FG" + long_name[5:]
    elif long_name.startswith("FTBGA"):
        if (family == "MachXO"):
            return "FT" + long_name[5:]
        else:
            return "FTG" + long_name[5:]
    elif long_name.startswith("WLCSP"):
        if (family == "MachXO3D"):
            return "UTG" + long_name[5:]
        else:
            return "UWG" + long_name[5:]
    elif long_name.startswith("TQFP"):
        if (family == "MachXO"):
            return "T" + long_name[4:]
        else:
            return "TG" + long_name[4:]
    elif long_name.startswith("QFN"):
        if (family == "MachXO3D"):
            return "SG" + long_name[3:]
        else:
            if long_name[3]=="8":
                return "QN" + long_name[3:]
            else:
                return "SG" + long_name[3:]
    else:
        print("unknown package name " + long_name, file=sys.stderr)
        sys.exit(1)

def get_bel_index(rg, loc, name):
    tile = rg.tiles[loc]
    idx = 0
    for bel in tile.bels:
        if rg.to_str(bel.name) == name:
            return idx
        idx += 1
    # FIXME: I/O pins can be missing in various rows. Is there a nice way to
    # assert on each device size?
    return None

variants = {}

def process_devices_db(family, device):
    devicefile = path.join(database.get_db_root(), "devices.json")
    with open(devicefile, 'r') as f:
        devicedb = json.load(f)
        for varname, vardata in sorted(devicedb["families"][family]["devices"][device]["variants"].items()):
            variants[varname] = vardata

def process_pio_db(ch, rg, family, device):
    piofile = path.join(database.get_db_root(), family, device, "iodb.json")
    with open(piofile, 'r') as f:
        piodb = json.load(f)
        pio_metadata = {}
        for metaitem in piodb["pio_metadata"]:
            pio_metadata[(metaitem["col"], metaitem["row"], metaitem["pio"])] = metaitem
        missing = []
        for pkgname, pkgdata in sorted(piodb["packages"].items()):
            pkg = ch.create_package(pkgname)
            for name, pinloc in sorted(pkgdata.items()):
                x = pinloc["col"]
                y = pinloc["row"]
                loc = pytrellis.Location(x, y)
                pio = "PIO" + pinloc["pio"]
                if get_bel_index(rg, loc, pio) is None:
                    missing.append(f"{pkgname} pin {name} -> X{x}Y{y}/{pio}")
                    continue
                metaitem = pio_metadata[(x, y, pinloc["pio"])]
                pinfunc = metaitem.get("function", "")
                # TODO: check if this is needed
                if pinfunc == "WRITEN":
                    pinfunc = ""
                pkg.create_pad(name, f"X{x}Y{y}", pio, pinfunc, metaitem["bank"])
        if missing:
            print(f"ERROR: PIO bels are missing for {device}", file=sys.stderr)
            for m in missing:
                print(f"  {m}", file=sys.stderr)
            sys.exit(1)


speed_grade_names = { 
    "MachXO2": ["1", "2", "3", "4", "5", "6"],
    "MachXO3": ["5", "6"],
    "MachXO3D": ["2", "3", "5", "6"]
}

timing_port_xform = {
    "RAD0": "A0",
    "RAD1": "B0",
    "RAD2": "C0",
    "RAD3": "D0",
}

def timing_cell_name(cell):
    if cell == "SLICE":
        return "TRELLIS_SLICE"
    return cell.replace(":", "_").replace("=", "_").replace(",", "_")

# Convert from Lattice-style grouped SLICE to new nextpnr split style SLICE
def postprocess_timing_data(delay_db):
    def delay_diff(x, y):
        return (x[0] - y[0], x[1] - y[1])

    split_cells = {}
    comb_delays = {}
    comb_delays[("A", "F")] = delay_db["SLICE"][("A0", "F0")]
    comb_delays[("B", "F")] = delay_db["SLICE"][("B0", "F0")]
    comb_delays[("C", "F")] = delay_db["SLICE"][("C0", "F0")]
    comb_delays[("D", "F")] = delay_db["SLICE"][("D0", "F0")]
    comb_delays[("A", "OFX")] = delay_db["SLICE"][("A0", "OFX0")]
    comb_delays[("B", "OFX")] = delay_db["SLICE"][("B0", "OFX0")]
    comb_delays[("C", "OFX")] = delay_db["SLICE"][("C0", "OFX0")]
    comb_delays[("D", "OFX")] = delay_db["SLICE"][("D0", "OFX0")]
    comb_delays[("M", "OFX")] = delay_db["SLICE"][("M0", "OFX0")] # worst case
    comb_delays[("F1", "OFX")] = delay_diff(delay_db["SLICE"][("A1", "OFX0")],
                                            delay_db["SLICE"][("A1", "F1")])
    comb_delays[("FXA", "OFX")] = delay_db["SLICE"][("FXA", "OFX1")]
    comb_delays[("FXB", "OFX")] = delay_db["SLICE"][("FXB", "OFX1")]
    split_cells["TRELLIS_COMB"] = comb_delays

    carry0_delays = {}
    carry0_delays[("A", "F")] = delay_db["SLICE"][("A0", "F0")]
    carry0_delays[("B", "F")] = delay_db["SLICE"][("B0", "F0")]
    carry0_delays[("C", "F")] = delay_db["SLICE"][("C0", "F0")]
    carry0_delays[("D", "F")] = delay_db["SLICE"][("D0", "F0")]
    carry0_delays[("A", "FCO")] = delay_db["SLICE"][("A0", "FCO")]
    carry0_delays[("B", "FCO")] = delay_db["SLICE"][("B0", "FCO")]
    carry0_delays[("C", "FCO")] = delay_db["SLICE"][("C0", "FCO")]
    carry0_delays[("D", "FCO")] = delay_db["SLICE"][("D0", "FCO")]
    carry0_delays[("FCI", "F")] = delay_db["SLICE"][("FCI", "F0")]
    carry0_delays[("FCI", "FCO")] = delay_db["SLICE"][("FCI", "FCO")]

    split_cells["TRELLIS_COMB_CARRY0"] = carry0_delays

    carry1_delays = {}
    carry1_delays[("A", "F")] = delay_db["SLICE"][("A1", "F1")]
    carry1_delays[("B", "F")] = delay_db["SLICE"][("B1", "F1")]
    carry1_delays[("C", "F")] = delay_db["SLICE"][("C1", "F1")]
    carry1_delays[("D", "F")] = delay_db["SLICE"][("D1", "F1")]
    carry1_delays[("A", "FCO")] = delay_db["SLICE"][("A1", "FCO")]
    carry1_delays[("B", "FCO")] = delay_db["SLICE"][("B1", "FCO")]
    carry1_delays[("C", "FCO")] = delay_db["SLICE"][("C1", "FCO")]
    carry1_delays[("D", "FCO")] = delay_db["SLICE"][("D1", "FCO")]
    carry1_delays[("FCI", "F")] = delay_diff(delay_db["SLICE"][("FCI", "F1")], delay_db["SLICE"][("FCI", "FCO")])
    carry1_delays[("FCI", "FCO")] = (0, 0)

    split_cells["TRELLIS_COMB_CARRY1"] = carry1_delays
    return split_cells

pip_class_names = ["default", "zero"]

def process_timing_data(ch, family):
    tmg = ch.timing
    for grade in speed_grade_names[family]:
        with open(timing_dbs.cells_db_path(family, grade)) as f:
            cell_data = json.load(f)
        delay_db = {}
        cells = {}
        for cell, cdata in sorted(cell_data.items()):
            delays = {}
            setupholds = {}
            delay_db[cell] = {}
            for entry in cdata:
                if entry["type"] == "Width":
                    continue
                elif entry["type"] == "IOPath":
                    from_pin = entry["from_pin"][1] if type(entry["from_pin"]) is list else entry["from_pin"]
                    if from_pin in timing_port_xform:
                        from_pin = timing_port_xform[from_pin]
                    to_pin = entry["to_pin"]
                    if to_pin in timing_port_xform:
                        to_pin = timing_port_xform[to_pin]
                    min_delay = min(entry["rising"][0], entry["falling"][0])
                    max_delay = min(entry["rising"][2], entry["falling"][2])
                    delay_db[cell][(from_pin, to_pin)] = (min_delay, max_delay)
                    delays.setdefault((from_pin, to_pin), (min_delay, max_delay))
                elif entry["type"] == "SetupHold":
                    if type(entry["pin"]) is list:
                        continue
                    # first entry for pin/clock is used, as on original lookup
                    setupholds.setdefault((entry["pin"], entry["clock"][1]),
                        (entry["setup"][0], entry["setup"][2], entry["hold"][0], entry["hold"][2]))
                else:
                    assert False, entry["type"]
            cells[timing_cell_name(cell)] = (delays, setupholds)
        for celltype, celldelays in postprocess_timing_data(delay_db).items():
            cells[celltype] = (celldelays, {})

        for celltype, (delays, setupholds) in sorted(cells.items()):
            ct = tmg.add_cell_variant(grade, celltype)
            for (from_pin, to_pin), (min_delay, max_delay) in sorted(delays.items()):
                ct.add_comb_arc(from_pin, to_pin, TimingValue(min_delay, max_delay))
            for (pin, clock), (min_setup, max_setup, min_hold, max_hold) in sorted(setupholds.items()):
                ct.add_setup_hold(clock, pin, ClockEdge.RISING, TimingValue(min_setup, max_setup),
                                  TimingValue(min_hold, max_hold))

        with open(timing_dbs.interconnect_db_path(family, grade)) as f:
            interconn_data = json.load(f)
        pip_class_delays = {"default": (50, 50, 0, 0), "zero": (0, 0, 0, 0)}
        for pipclass, pipdata in sorted(interconn_data.items()):
            min_delay = int(pipdata["delay"][0] * 1.1)
            max_delay = int(pipdata["delay"][2] * 1.1)
            min_fanout = pipdata["fanout"][0]
            max_fanout = pipdata["fanout"][2]
            if grade == speed_grade_names[family][0]:
                pip_class_names.append(pipclass)
            pip_class_delays[pipclass] = (min_delay, max_delay, min_fanout, max_fanout)
        for pipclass in pip_class_names:
            min_delay, max_delay, min_fanout, max_fanout = pip_class_delays.get(pipclass, (50, 50, 0, 0))
            tmg.set_pip_class(grade, pipclass, TimingValue(min_delay, max_delay),
                              in_cap=TimingValue(1000),
                              out_res=TimingValue(int(min_fanout * 1e6 / 1000),
                                                  int(max_fanout * 1e6 / 1000)))

def get_pip_class(wire_from, wire_to):
    if "FCO" in wire_from or "FCI" in wire_to:
        return "zero"
    if "F5" in wire_from or "FX" in wire_from or "FXA" in wire_to or "FXB" in wire_to:
        return "zero"
    if "JCLK" in wire_from:
        wire_from = wire_from.replace("JCLK","CLK")
    class_name = pip_classes.get_pip_class(wire_from, wire_to)
    if class_name is None or class_name not in pip_class_names:
        class_name = "default"
    return class_name

PIN_DIRS = {0: PinType.INPUT, 1: PinType.OUTPUT, 2: PinType.INOUT}
GLOBAL_WIRE = re.compile(r"^(G_|BRANCH_|[UDLR]_)")
# CIB_PIC_T_DUMMY and CIB_PIC_B_DUMMY tiles with bels of neighbouring tile placed in them
BEL_TILE_TYPES = {
    "LPLL": "CIB_PIC_T_DUMMY_LPLL",
    "RPLL": "CIB_PIC_T_DUMMY_RPLL",
    "TCLKDIV0": "CIB_PIC_T_DUMMY_CLKDIV",
    "TDQSDLL": "CIB_PIC_T_DUMMY_DQSDLL",
    "BCLKDIV0": "CIB_PIC_B_DUMMY_CLKDIV",
    "BDQSDLL": "CIB_PIC_B_DUMMY_DQSDLL",
}
PIP_FLAG_FIXED = 0x10000

@dataclass
class ChipExtraData(BBAStruct):
    family: str
    variants: dict
    spines: list

    def serialise_lists(self, context: str, bba: BBAWriter):
        for i, (name, v) in enumerate(self.variants.items()):
            bba.label(f"{context}_variant{i}_packages")
            for p in v["packages"]:
                bba.str(p)
                bba.str(package_shortname(p, self.family))
            bba.label(f"{context}_variant{i}_speeds")
            for s in v["speeds"]:
                bba.u16(s)
                bba.u16(speed_grade_names[self.family].index(str(s)))
            bba.label(f"{context}_variant{i}_suffixes")
            for suffix in v["suffixes"]:
                bba.str(suffix)

        bba.label(f"{context}_variants")
        for i, (name, v) in enumerate(self.variants.items()):
            bba.str(name)
            bba.slice(f"{context}_variant{i}_packages", len(v["packages"]))
            bba.slice(f"{context}_variant{i}_speeds", len(v["speeds"]))
            bba.slice(f"{context}_variant{i}_suffixes", len(v["suffixes"]))

        bba.label(f"{context}_spines")
        for row in self.spines:
            bba.u32(row)

    def serialise(self, context: str, bba: BBAWriter):
        bba.slice(f"{context}_variants", len(self.variants))
        bba.slice(f"{context}_spines", len(self.spines))

@dataclass
class TileExtraData(BBAStruct):
    tiles: list

    def serialise_lists(self, context: str, bba: BBAWriter):
        bba.label(f"{context}_tiles")
        for name, ttype in self.tiles:
            bba.u32(name.index)
            bba.u32(ttype.index)

    def serialise(self, context: str, bba: BBAWriter):
        bba.slice(f"{context}_tiles", len(self.tiles))

def main():
    pytrellis.load_database(database.get_db_root())
    chip = pytrellis.Chip(args.device)
    rg = pytrellis.make_optimized_chipdb(chip, include_lutperm_pips=True, split_slice_mode=True)
    width = chip.get_max_col() + 1
    height = chip.get_max_row() + 1

    ch = Chip("machxo2", args.device, width, height)
    ch.strs.read_constids(path.join(path.dirname(__file__), "..", "constids.inc"))
    ch.set_speed_grades(speed_grade_names[chip.info.family])
    process_timing_data(ch, chip.info.family)

    # Use Lattice naming conventions, so convert to 1-based col indexing.
    def get_wire_name(loc, idx):
        return "R{}C{}_{}".format(loc.y, loc.x + 1, rg.to_str(rg.tiles[loc].wires[idx].name))

    def get_tile_type_name(x, y):
        for bel in rg.tiles[pytrellis.Location(x, y)].bels:
            if rg.to_str(bel.name) in BEL_TILE_TYPES:
                return BEL_TILE_TYPES[rg.to_str(bel.name)]
        return "+".join(t.info.type for t in chip.get_tiles_by_position(y, x))

    # tile type is shared and wires are copied in tile when needed to
    # connect out of tile, nodes will keep these connected
    nodes = {}
    def get_local_wire(tt, x, y, wire):
        name = rg.to_str(rg.tiles[wire.rel].wires[wire.id].name)
        # NOTE: rel.x, rel.y are absolute coordinates
        if (wire.rel.x, wire.rel.y) != (x, y):
            node = nodes.setdefault((wire.rel.x, wire.rel.y, wire.id), {(wire.rel.x, wire.rel.y): name})
            if not GLOBAL_WIRE.match(name):
                name = f"X{wire.rel.x - x}Y{wire.rel.y - y}_{name}"
            node[(x, y)] = name
        if not tt.has_wire(name):
            tt.create_wire(name)
        return name

    tile_types = {}
    pips = set()
    for y in range(height):
        for x in range(width):
            tile = rg.tiles[pytrellis.Location(x, y)]
            tt_name = get_tile_type_name(x, y)
            is_new = tt_name not in tile_types
            if is_new:
                tile_types[tt_name] = ch.create_tile_type(tt_name)
            tt = tile_types[tt_name]
            for wire in tile.wires:
                if not tt.has_wire(rg.to_str(wire.name)):
                    tt.create_wire(rg.to_str(wire.name))
            if is_new:
                for bel in tile.bels:
                    bel_type = rg.to_str(bel.type)
                    if bel_type == "PIO":
                        bel_type = "TRELLIS_IO"
                    b = tt.create_bel(rg.to_str(bel.name), bel_type, bel.z)
                    if bel_type == "DCCA":
                        b.flags |= BEL_FLAG_GLOBAL
                    for pin in bel.wires:
                        tt.add_bel_pin(b, rg.to_str(pin.pin), rg.to_str(tile.wires[pin.wire.id].name), PIN_DIRS[pin.dir])
            assert len(tile.bels) == len(tt.bels), tt_name
            for arc in tile.arcs:
                src = get_local_wire(tt, x, y, arc.srcWire)
                dst = get_local_wire(tt, x, y, arc.sinkWire)
                if (tt_name, src, dst) in pips:
                    continue
                pips.add((tt_name, src, dst))
                pip = tt.create_pip(src, dst, get_pip_class(get_wire_name(arc.srcWire.rel, arc.srcWire.id),
                                                            get_wire_name(arc.sinkWire.rel, arc.sinkWire.id)))
                pip.pip_type = ch.strs.id(rg.to_str(arc.tiletype))
                pip.flags = arc.lutperm_flags & 0xFFFF
                if arc.cls != 0:
                    pip.flags |= PIP_FLAG_FIXED
            inst = ch.set_tile_type(x, y, tt_name)
            inst.extra_data = TileExtraData([(ch.strs.id(t.info.name), ch.strs.id(t.info.type))
                                             for t in chip.get_tiles_by_position(y, x)])

    for node in nodes.values():
        ch.add_node([NodeWire(x, y, name) for (x, y), name in node.items()])

    process_pio_db(ch, rg, chip.info.family, chip.info.name)
    process_devices_db(chip.info.family, chip.info.name)


    spines = [spine.row for spine in chip.global_data_machxo2.spines]
    ch.extra_data = ChipExtraData(chip.info.family, variants, spines)

    ch.write_bba(args.bba)

if __name__ == "__main__":
    main()
