#!/usr/bin/env python3
import argparse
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

PIN_DIRS = {0: PinType.INPUT, 1: PinType.OUTPUT, 2: PinType.INOUT}

def main():
    pytrellis.load_database(database.get_db_root())
    chip = pytrellis.Chip(args.device)
    rg = pytrellis.make_optimized_chipdb(chip, include_lutperm_pips=True, split_slice_mode=True)
    width = chip.get_max_col() + 1
    height = chip.get_max_row() + 1

    ch = Chip("machxo2", args.device, width, height)
    ch.strs.read_constids(path.join(path.dirname(__file__), "..", "constids.inc"))

    for y in range(height):
        for x in range(width):
            tile = rg.tiles[pytrellis.Location(x, y)]
            # TODO: fix with proper tile type
            tt = ch.create_tile_type(f"R{y}C{x}")
            for bel in tile.bels:
                b = tt.create_bel(rg.to_str(bel.name), rg.to_str(bel.type), bel.z)
                for pin in bel.wires:
                    wire = rg.to_str(tile.wires[pin.wire.id].name)
                    if not tt.has_wire(wire):
                        tt.create_wire(wire)
                    tt.add_bel_pin(b, rg.to_str(pin.pin), wire, PIN_DIRS[pin.dir])
            ch.set_tile_type(x, y, f"R{y}C{x}")

    ch.write_bba(args.bba)

if __name__ == "__main__":
    main()
