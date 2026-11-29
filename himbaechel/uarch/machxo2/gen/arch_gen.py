#!/usr/bin/env python3
import argparse
import json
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
        print("unknown package name " + long_name)
        sys.exit(-1)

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
        for pkgname, pkgdata in sorted(piodb["packages"].items()):
            pkg = ch.create_package(pkgname)
            for name, pinloc in sorted(pkgdata.items()):
                x = pinloc["col"]
                y = pinloc["row"]
                loc = pytrellis.Location(x, y)
                pio = "PIO" + pinloc["pio"]
                if get_bel_index(rg, loc, pio) is None:
                    continue
                metaitem = pio_metadata[(x, y, pinloc["pio"])]
                pinfunc = metaitem.get("function", "")
                # TODO: check if this is needed
                if pinfunc == "WRITEN":
                    pinfunc = ""
                pkg.create_pad(name, f"X{x}Y{y}", pio, pinfunc, metaitem["bank"])


speed_grade_names = { 
    "MachXO2": ["1", "2", "3", "4", "5", "6"],
    "MachXO3": ["5", "6"],
    "MachXO3D": ["2", "3", "5", "6"]
}

PIN_DIRS = {0: PinType.INPUT, 1: PinType.OUTPUT, 2: PinType.INOUT}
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

    # Use Lattice naming conventions, so convert to 1-based col indexing.
    def get_wire_name(loc, idx):
        return "R{}C{}_{}".format(loc.y, loc.x + 1, rg.to_str(rg.tiles[loc].wires[idx].name))

    nodes = {}
    def get_local_wire(tt, x, y, wire):
        # NOTE: rel.x, rel.y are absolute coordinates
        if (wire.rel.x, wire.rel.y) == (x, y):
            return rg.to_str(rg.tiles[wire.rel].wires[wire.id].name)
        # Wire that is in another tile gets copy, and
        # we create node that connect all of them
        name = get_wire_name(wire.rel, wire.id)
        if not tt.has_wire(name):
            tt.create_wire(name)
            key = (wire.rel.x, wire.rel.y, wire.id)
            if key not in nodes:
                nodes[key] = [NodeWire(wire.rel.x, wire.rel.y, rg.to_str(rg.tiles[wire.rel].wires[wire.id].name))]
            nodes[key].append(NodeWire(x, y, name))
        return name

    for y in range(height):
        for x in range(width):
            tile = rg.tiles[pytrellis.Location(x, y)]
            # TODO: fix with proper tile type
            tt = ch.create_tile_type(f"R{y}C{x}")
            for wire in tile.wires:
                tt.create_wire(rg.to_str(wire.name))
            for bel in tile.bels:
                bel_type = rg.to_str(bel.type)
                if bel_type == "PIO":
                    bel_type = "TRELLIS_IO"
                b = tt.create_bel(rg.to_str(bel.name), bel_type, bel.z)
                for pin in bel.wires:
                    tt.add_bel_pin(b, rg.to_str(pin.pin), rg.to_str(tile.wires[pin.wire.id].name), PIN_DIRS[pin.dir])
            for arc in tile.arcs:
                pip = tt.create_pip(get_local_wire(tt, x, y, arc.srcWire), get_local_wire(tt, x, y, arc.sinkWire))
                pip.pip_type = ch.strs.id(rg.to_str(arc.tiletype))
                pip.flags = arc.lutperm_flags & 0xFFFF
                if arc.cls != 0:
                    pip.flags |= PIP_FLAG_FIXED
            inst = ch.set_tile_type(x, y, f"R{y}C{x}")
            inst.extra_data = TileExtraData([(ch.strs.id(t.info.name), ch.strs.id(t.info.type))
                                             for t in chip.get_tiles_by_position(y, x)])

    for node in nodes.values():
        ch.add_node(node)

    process_pio_db(ch, rg, chip.info.family, chip.info.name)
    process_devices_db(chip.info.family, chip.info.name)

    ch.set_speed_grades(speed_grade_names[chip.info.family])

    spines = [spine.row for spine in chip.global_data_machxo2.spines]
    ch.extra_data = ChipExtraData(chip.info.family, variants, spines)

    ch.write_bba(args.bba)

if __name__ == "__main__":
    main()
