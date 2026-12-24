#!/usr/bin/env python3
import argparse
import gc
import sys
from enum import IntEnum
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

@dataclass
class ChipExtraData(BBAStruct):
    bank_names: list[IdString] = field(default_factory=list)

    def serialise_lists(self, context: str, bba: BBAWriter):
        bba.label(f"{context}_bank_names")
        for name in self.bank_names:
            bba.u32(name.index)
    def serialise(self, context: str, bba: BBAWriter):
        bba.slice(f"{context}_bank_names", len(self.bank_names))

class BelZ(IntEnum):
    # LAB/MLAB, repeated for each ALM
    COMB0 = 0
    COMB1 = 1
    FF0 = 2
    FF1 = 3
    FF2 = 4
    FF3 = 5

    # GPIO, DQS16, LVL, SERPAR and FPLL can share tile
    IO0 = 0
    IO1 = 1
    IO2 = 2
    IO3 = 3
    DQS16 = 4
    LVL = 5
    SERPAR = 6
    FPLL = 7

    # CMUXHG, CMUXHR, PMA3 and HSSI can share tile
    CLKBUF0 = 0
    CLKBUF1 = 1
    CLKBUF2 = 2
    CLKBUF3 = 3
    CMUXHR = 4
    PMA3 = 8
    HSSI = 16

    # CMUXVG and CMUXVR can share tile
    CMUXVG = 0
    CMUXVR = 4

    # CMUXP, CMUXCR or DLL can share tile
    CMUXCR = 0
    DLL = 4
    CMUXP = 5

    # Always alone
    OSCILLATOR = 0
    M10K = 0
    DSP = 0
    CBUF = 0
    HIP = 0
    HMC = 0
    TERM = 0
    HPS_BOOT = 0
    HPS_CLOCKS = 0
    HPS_CLOCKS_RESETS = 0
    HPS_CROSS_TRIGGER = 0
    HPS_DBG_APB = 0
    HPS_DMA = 0
    HPS_FPGA2HPS = 0
    HPS_FPGA2SDRAM = 0
    HPS_HPS2FPGA = 0
    HPS_HPS2FPGA_LIGHT_WEIGHT = 0
    HPS_INTERRUPTS = 0
    HPS_JTAG = 0
    HPS_LOAN_IO = 0
    HPS_MPU_EVENT_STANDBY = 0
    HPS_MPU_GENERAL_PURPOSE = 0
    HPS_PERIPHERAL_CAN = 0
    HPS_PERIPHERAL_EMAC = 0
    HPS_PERIPHERAL_I2C = 0
    HPS_PERIPHERAL_NAND = 0
    HPS_PERIPHERAL_QSPI = 0
    HPS_PERIPHERAL_SDMMC = 0
    HPS_PERIPHERAL_SPI_MASTER = 0
    HPS_PERIPHERAL_SPI_SLAVE = 0
    HPS_PERIPHERAL_UART = 0
    HPS_PERIPHERAL_USB = 0
    HPS_STM_EVENT = 0
    HPS_TEST = 0
    HPS_TPIU_TRACE = 0

def create_lab(cv, tt, ports, comb_type="MISTRAL_COMB"):
    for alm in range(10):
        alm_z = alm * 6
        for i in range(2):
            tt.create_bel(f"ALM{alm}_COMB{i}", comb_type, z=alm_z + BelZ.COMB0 + i)
        for i in range(4):
            tt.create_bel(f"ALM{alm}_FF{i}", "MISTRAL_FF", z=alm_z + BelZ.FF0 + i)

def create_mlab(cv, tt, ports):
    create_lab(cv, tt, ports, comb_type="MISTRAL_MCOMB")

def create_gpio(cv, tt, ports):
    for z in range(4):
        # Notional pad wire
        tt.create_wire(f"PAD[{z}]", "PAD")
        bel = tt.create_bel(f"IO[{z}]", "MISTRAL_IO", z=BelZ.IO0 + z)
        tt.add_bel_pin(bel, "PAD", f"PAD[{z}]", PinType.INOUT)
        if ports.has_port("GPIO", z, "DATAOUT", 0):
            # FIXME: is the port index of zero always correct?
            tt.add_bel_pin(bel, "I", ports.get_port("GPIO", z, "DATAOUT", 0), PinType.INPUT)
            tt.add_bel_pin(bel, "OE", ports.get_port("GPIO", z, "OEIN", 0), PinType.INPUT)
            tt.add_bel_pin(bel, "O", ports.get_port("GPIO", z, "DATAIN", 0), PinType.OUTPUT)

def create_clkbuf(cv, tt, ports):
    for z in range(4):
        if z != 2:
            continue # TODO: why do other Zs not work?
        # For now we only consider the input path from general routing, other inputs like dedicated clock pins are
        # still a TODO
        bel = tt.create_bel(f"CLKBUF[{z}]", "MISTRAL_CLKENA", z=BelZ.CLKBUF0 + z)
        tt.add_bel_pin(bel, "A", ports.get_port("CMUXHG", -1, "CLKIN", z), PinType.INPUT)
        tt.add_bel_pin(bel, "Q", ports.get_port("CMUXHG", z, "CLKOUT"), PinType.OUTPUT)
        # TODO: enable pin

def create_control(cv, tt, ports):
    bel = tt.create_bel("cyclonev_oscillator", "cyclonev_oscillator", z=BelZ.OSCILLATOR)
    tt.add_bel_pin(bel, "oscena", ports.get_port("CTRL", -1, "OSC_ENA"), PinType.INPUT)
    tt.add_bel_pin(bel, "clkout", ports.get_port("CTRL", -1, "CLK_OUT"), PinType.OUTPUT)
    tt.add_bel_pin(bel, "clkout1", ports.get_port("CTRL", -1, "CLK_OUT1"), PinType.OUTPUT)

def create_hps_mpu_general_purpose(cv, tt, ports):
    bel = tt.create_bel("cyclonev_hps_interface_mpu_general_purpose", "cyclonev_hps_interface_mpu_general_purpose",
                        z=BelZ.HPS_MPU_GENERAL_PURPOSE)
    for i in range(32):
        tt.add_bel_pin(bel, f"gp_in[{i}]", ports.get_port("HPS_MPU_GENERAL_PURPOSE", -1, "GP_IN", i), PinType.INPUT)
        tt.add_bel_pin(bel, f"gp_out[{i}]", ports.get_port("HPS_MPU_GENERAL_PURPOSE", -1, "GP_OUT", i), PinType.OUTPUT)

def create_m10k(cv, tt, ports):
    bel = tt.create_bel("MISTRAL_M10K", "MISTRAL_M10K", z=BelZ.M10K)
    tt.add_bel_pin(bel, "ADDRSTALLA", ports.get_port("M10K", -1, "ADDRSTALLA", 0), PinType.INPUT)
    tt.add_bel_pin(bel, "ADDRSTALLB", ports.get_port("M10K", -1, "ADDRSTALLB", 0), PinType.INPUT)
    for z in range(2):
        tt.add_bel_pin(bel, f"BYTEENABLEA[{z}]", ports.get_port("M10K", -1, "BYTEENABLEA", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"BYTEENABLEB[{z}]", ports.get_port("M10K", -1, "BYTEENABLEB", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"ACLR[{z}]", ports.get_port("M10K", -1, "ACLR", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"RDEN[{z}]", ports.get_port("M10K", -1, "RDEN", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"WREN[{z}]", ports.get_port("M10K", -1, "WREN", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"CLKIN[{z}]", ports.get_port("M10K", -1, "CLKIN", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"CLKIN[{z + 6}]", ports.get_port("M10K", -1, "CLKIN", z + 6), PinType.INPUT)
    for z in range(4):
        tt.add_bel_pin(bel, f"ENABLE[{z}]", ports.get_port("M10K", -1, "ENABLE", z), PinType.INPUT)
    for z in range(12):
        tt.add_bel_pin(bel, f"ADDRA[{z}]", ports.get_port("M10K", -1, "ADDRA", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"ADDRB[{z}]", ports.get_port("M10K", -1, "ADDRB", z), PinType.INPUT)
    for z in range(20):
        tt.add_bel_pin(bel, f"DATAAIN[{z}]", ports.get_port("M10K", -1, "DATAAIN", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"DATABIN[{z}]", ports.get_port("M10K", -1, "DATABIN", z), PinType.INPUT)
        tt.add_bel_pin(bel, f"DATAAOUT[{z}]", ports.get_port("M10K", -1, "DATAAOUT", z), PinType.OUTPUT)
        tt.add_bel_pin(bel, f"DATABOUT[{z}]", ports.get_port("M10K", -1, "DATABOUT", z), PinType.OUTPUT)

MISTRAL_BELS = {
    # "CBUF": [],
    # "CMUXCR": [],
    "CMUXHG": create_clkbuf,
    # "CMUXHR": [],
    # "CMUXP": [],
    # "CMUXVG": [],
    # "CMUXVR": [],
    "CTRL": create_control,
    # "DEDICATED_PROGRAMMING_PAD": [],
    # "DLL": [],
    # "DQS16": [],
    # "DSP": [],
    # "FPLL": [],
    "GPIO": create_gpio,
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
    "HPS_MPU_GENERAL_PURPOSE": create_hps_mpu_general_purpose,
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
    "LAB": create_lab,
    # "LVL": [],
    "M10K": create_m10k,
    "MLAB": create_mlab,
    # "PMA3": [],
    # "SERPAR": [],
    # "TERM": [],
}

# Create wire connected to routing node in each tile
def create_input(tt, locs, source, nodes, wire_type="INPUT"):
    name = f"{wire_type}[{len(tt.wires)}]"
    wire = tt.create_wire(name, wire_type)
    for (x, y), rnode in zip(locs, source):
        if rnode is not None:
            nodes[rnode].append(NodeWire(x, y, wire.index))
    return name

def create_routing(cv, tt, locs, names, rnodes, nodes):
    muxes = list(zip(*[rnodes[x][y] for x, y in locs]))
    wires = dict(zip(muxes, names))
    for name in names:
        tt.create_wire(name, name.split("[")[0])

    for mux, name in zip(muxes, names):
        sources = [cv.rnode_sources(rnode) for rnode in mux]
        for i in range(max(len(s) for s in sources)):
            source = tuple([s[i] if i < len(s) else None for s in sources])
            if source not in wires:
                wires[source] = create_input(tt, locs, source, nodes)
            tt.create_pip(wires[source], name)
    return wires

class Ports:
    def __init__(self, cv, tt, locs, wires, nodes):
        self.cv, self.tt, self.locs, self.wires, self.nodes = cv, tt, locs, wires, nodes

    def find_rnodes(self, block, bi, port, pi=-1):
        return tuple([self.cv.port_to_rnode(x, y, block, bi, port, pi) for x, y in self.locs])

    def has_port(self, block, bi, port, pi=-1):
        return any(rnode is not None for rnode in self.find_rnodes(block, bi, port, pi))

    def get_port(self, block, bi, port, pi=-1):
        source = self.find_rnodes(block, bi, port, pi)
        if all(rnode is None for rnode in source):
            raise ValueError(f"port {block}.{bi}.{port}.{pi} is not connected in {self.tt.name}")
        if source not in self.wires:
            self.wires[source] = create_input(self.tt, self.locs, source, self.nodes, "PORT")
        return self.wires[source]

def main():
    gc.disable()

    models = [m for m in pymistral.CycloneV.models() if m.die == args.device]
    if not models:
        print(f"unknown device {args.device}", file=sys.stderr)
        sys.exit(1)

    cv = pymistral.CycloneV(models[0].name)
    width, height = cv.get_tile_sx(), cv.get_tile_sy()

    ch = Chip("mistral", args.device, width, height)
    ch.strs.read_constids(path.join(path.dirname(__file__), "..", "constids.inc"))

    rnodes = cv.get_rnodes()
    nodes = {}
    tiles = {}

    for x in range(width):
        for y in range(height):
            blocks = tuple(cv.pos_get_bels(x, y))
            names = tuple([cv.rnode_name(rnode) for rnode in rnodes[x][y]])
            tiles.setdefault((blocks, names), []).append((x, y))
            for i, rnode in enumerate(rnodes[x][y]):
                nodes[rnode] = [NodeWire(x, y, i)]

    for (blocks, names), locs in tiles.items():
        tt_name = f"{'+'.join(blocks) or 'NULL'}_{len(ch.tile_types)}"
        tt = ch.create_tile_type(tt_name)
        wires = create_routing(cv, tt, locs, names, rnodes, nodes)
        ports = Ports(cv, tt, locs, wires, nodes)
        for block in blocks:
            if block in MISTRAL_BELS:
                MISTRAL_BELS[block](cv, tt, ports)
        for x, y in locs:
            ch.set_tile_type(x, y, tt_name)

    for wires in nodes.values():
        if len(wires) > 1:
            ch.add_node(wires)

    ch.set_speed_grades(sorted({str(m.speed) for m in models}))
    packages = {m.package: m for m in models}
    banks = sorted({pin.bank for model in packages.values() for pin in model.io_pins})
    ch.extra_data = ChipExtraData([ch.strs.id(bank) for bank in banks])
    for package, model in sorted(packages.items()):
        pkg = ch.create_package(package)
        for pin in model.io_pins:
            if "GPIO" in cv.pos_get_bels(pin.io_x, pin.io_y):
                pkg.create_pad(f"PIN_{pin.name}", f"X{pin.io_x}Y{pin.io_y}", f"IO[{pin.io_z}]", pin.function or "",
                               pad_bank=banks.index(pin.bank), flags=pin.flags)
    for m in models:
        ch.add_partnumber(m.name, package=m.package, speed_grade=str(m.speed), device=m.variant)

    ch.write_bba(args.bba)

if __name__ == "__main__":
    main()
