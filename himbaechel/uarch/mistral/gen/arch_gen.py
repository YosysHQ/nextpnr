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

def lab_bels(comb_type):
    bels = []
    for alm in range(10):
        bels += [(f"ALM{alm}_COMB{i}", comb_type) for i in range(2)]
        bels += [(f"ALM{alm}_FF{i}", "MISTRAL_FF") for i in range(4)]
    return bels

def single_bel(bel_type):
    return [(bel_type, bel_type)]

MISTRAL_BELS = {
    # "CBUF": [],
    # "CMUXCR": [],
    # Only CLKBUF[2] is used, as in https://github.com/YosysHQ/nextpnr/pull/707
    "CMUXHG": [("CLKBUF[2]", "MISTRAL_CLKENA")],
    # "CMUXHR": [],
    # "CMUXP": [],
    # "CMUXVG": [],
    # "CMUXVR": [],
    "CTRL": single_bel("cyclonev_oscillator"),
    # "DEDICATED_PROGRAMMING_PAD": [],
    # "DLL": [],
    # "DQS16": [],
    # "DSP": [],
    # "FPLL": [],
    "GPIO": [(f"IO[{z}]", "MISTRAL_IO") for z in range(4)],
    # "HIP": [],
    # "HMC": [],
    # "HPS_BOOT": [],
    # "HPS_CLOCKS": [],
    # "HPS_CLOCKS_RESETS": [],
    # "HPS_CROSS_TRIGGER": [],
    # "HPS_DBG_APB": [],
    # "HPS_DMA": [],
    # "HPS_FPGA2HPS": [],
    # "HPS_FPGA2SDRAM": [],
    # "HPS_HPS2FPGA": [],
    # "HPS_HPS2FPGA_LIGHT_WEIGHT": [],
    # "HPS_INTERRUPTS": [],
    # "HPS_JTAG": [],
    # "HPS_LOAN_IO": [],
    # "HPS_MPU_EVENT_STANDBY": [],
    "HPS_MPU_GENERAL_PURPOSE": single_bel("cyclonev_hps_interface_mpu_general_purpose"),
    # "HPS_PERIPHERAL_CAN": [],
    # "HPS_PERIPHERAL_EMAC": [],
    # "HPS_PERIPHERAL_I2C": [],
    # "HPS_PERIPHERAL_NAND": [],
    # "HPS_PERIPHERAL_QSPI": [],
    # "HPS_PERIPHERAL_SDMMC": [],
    # "HPS_PERIPHERAL_SPI_MASTER": [],
    # "HPS_PERIPHERAL_SPI_SLAVE": [],
    # "HPS_PERIPHERAL_UART": [],
    # "HPS_PERIPHERAL_USB": [],
    # "HPS_STM_EVENT": [],
    # "HPS_TEST": [],
    # "HPS_TPIU_TRACE": [],
    # "HSSI": [],
    # "HSSI_INPUT": [],
    # "HSSI_OUTPUT": [],
    # "JTAG": [],
    "LAB": lab_bels("MISTRAL_COMB"),
    # "LVL": [],
    "M10K": single_bel("MISTRAL_M10K"),
    "MLAB": lab_bels("MISTRAL_MCOMB"),
    # "PMA3": [],
    # "SERPAR": [],
    # "TERM": [],
}

def main():
    models = [m for m in pymistral.CycloneV.models() if m.die == args.device]
    if not models:
        print(f"unknown device {args.device}", file=sys.stderr)
        sys.exit(1)

    cv = pymistral.CycloneV(models[0].name)
    width, height = cv.get_tile_sx(), cv.get_tile_sy()

    ch = Chip("mistral", args.device, width, height)
    ch.strs.read_constids(path.join(path.dirname(__file__), "..", "constids.inc"))

    for x in range(width):
        for y in range(height):
            blocks = cv.pos_get_bels(x, y)
            tt_name = "+".join(blocks) if blocks else "NULL"
            if tt_name not in ch.tile_type_idx:
                tt = ch.create_tile_type(tt_name)
                bels = [bel for block in blocks for bel in MISTRAL_BELS.get(block, [])]
                for z, (name, bel_type) in enumerate(bels):
                    tt.create_bel(name, bel_type, z)
            ch.set_tile_type(x, y, tt_name)

    ch.set_speed_grades(sorted({str(m.speed) for m in models}))
    for package in sorted({m.package for m in models}):
        ch.create_package(package)
    for m in models:
        ch.add_partnumber(m.name, package=m.package, speed_grade=str(m.speed), device=m.variant)

    ch.write_bba(args.bba)

if __name__ == "__main__":
    main()
