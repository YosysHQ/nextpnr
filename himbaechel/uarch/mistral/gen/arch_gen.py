#!/usr/bin/env python3
import argparse
import sys
from os import path

sys.path.append(path.join(path.dirname(__file__), "../../.."))
from himbaechel_dbgen.chip import *

parser = argparse.ArgumentParser(description="import Cyclone V devices from Project Mistral")
parser.add_argument("--device", type=str, required=True, help="target device")
parser.add_argument("--bba", type=str, required=True, help="output bba file")
parser.add_argument("--lib", type=str, action="append", default=[], help="extra Python library path")
args = parser.parse_args()

sys.path += args.lib
import pymistral

def main():
    models = [m for m in pymistral.CycloneV.models() if m.die == args.device]
    if not models:
        print(f"unknown device {args.device}", file=sys.stderr)
        sys.exit(1)

    cv = pymistral.CycloneV(models[0].name)
    width, height = cv.get_tile_sx(), cv.get_tile_sy()

    ch = Chip("mistral", args.device, width, height)
    ch.strs.read_constids(path.join(path.dirname(__file__), "..", "constids.inc"))

    ch.create_tile_type("NULL")
    for x in range(width):
        for y in range(height):
            ch.set_tile_type(x, y, "NULL")

    ch.set_speed_grades(sorted({str(m.speed) for m in models}))
    for package in sorted({m.package for m in models}):
        ch.create_package(package)
    for m in models:
        ch.add_partnumber(m.name, package=m.package, speed_grade=str(m.speed), device=m.variant)

    ch.write_bba(args.bba)

if __name__ == "__main__":
    main()
