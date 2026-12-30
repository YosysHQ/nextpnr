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

WIRE_ROUTING_NODE = 1

@dataclass
class GpioData(BBAStruct):
    x: int
    y: int
    bi: int
    dqs: tuple
    oein: list[NodeWire]

    def serialise_lists(self, context: str, bba: BBAWriter):
        pass
    def serialise(self, context: str, bba: BBAWriter):
        for value in (self.x, self.y, self.bi, *self.dqs):
            bba.u16(value)
        for node in self.oein:
            bba.u16(node.x)
            bba.u16(node.y)
            bba.u32(node.wire)

@dataclass
class ChipExtraData(BBAStruct):
    bank_names: list[IdString] = field(default_factory=list)
    gpios: list[GpioData] = field(default_factory=list)

    def serialise_lists(self, context: str, bba: BBAWriter):
        bba.label(f"{context}_bank_names")
        for name in self.bank_names:
            bba.u32(name.index)
        bba.label(f"{context}_gpios")
        for i, gpio in enumerate(self.gpios):
            gpio.serialise(f"{context}_gpio{i}", bba)
    def serialise(self, context: str, bba: BBAWriter):
        bba.slice(f"{context}_bank_names", len(self.bank_names))
        bba.slice(f"{context}_gpios", len(self.gpios))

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

# Create wire if it does not exist already, and return its name
def add_wire(tt, name, wire_type):
    if not tt.has_wire(name):
        tt.create_wire(name, wire_type)
    return name

class Lab:
    def __init__(self, is_mlab):
        self.is_mlab = is_mlab
        self.clk_wires = []
        self.ena_wires = []
        self.aclr_wires = []
        self.sclr_wire = None
        self.sload_wire = None

def create_alm(cv, tt, ports, z, lab):
    block_type = "MLAB" if lab.is_mlab else "LAB"
    sel_clk, sel_ena, sel_aclr, sel_ef = [], [], [], []
    comb_out, ff_in, ff_out = [], [], []
    # Create the control set and E/F selection - which is per pair of FF
    for i in range(2):
        # Wires
        sel_clk.append(add_wire(tt, f"CLK{'B' if i else 'T'}[{z}]", "LAB_CLK"))
        sel_ena.append(add_wire(tt, f"ENA{'B' if i else 'T'}[{z}]", "LAB_ENA"))
        sel_aclr.append(add_wire(tt, f"ACLR{'B' if i else 'T'}[{z}]", "LAB_ACLR"))
        sel_ef.append(add_wire(tt, f"{'B' if i else 'T'}EF[{z}]", "LAB_EF"))
        # Muxes - three CLK/ENA per LAB, two ACLR
        for j in range(3):
            tt.create_pip(lab.clk_wires[j], sel_clk[i], "LAB")
            tt.create_pip(lab.ena_wires[j], sel_ena[i], "LAB")
            if j < 2:
                tt.create_pip(lab.aclr_wires[j], sel_aclr[i], "LAB")
        # E/F pips
        # Note that the F choice is mirrored, F from the other half is picked
        tt.create_pip(ports.get_port(block_type, z, "E1" if i else "E0"), sel_ef[i], "LAB")
        tt.create_pip(ports.get_port(block_type, z, "F0" if i else "F1"), sel_ef[i], "LAB")

    # Create the combinational part of ALMs.
    # There are two of these, for the two LUT outputs, and these also contain the carry chain and associated logic
    # Each one has all 8 ALM inputs as input pins. In many cases only a subset of these are used; depending on mode;
    # and the bel-cell pin mappings are used to handle this post-placement without losing flexibility
    for i in range(2):
        # Carry/share wires are a bit tricky due to all the different permutations
        if z == 0 and i == 0:
            carry_in = add_wire(tt, "CI", "CARRY")
            share_in = add_wire(tt, "SHAREIN", "SHARE")
            # Carry is split at tile boundary (TTO_DIS bit), add a PIP to represent this.
            # TODO: what about BTO_DIS, in the middle of the LAB?
            tt.create_pip(add_wire(tt, "CO_ABOVE", "CARRY"), carry_in, "LAB")
            tt.create_pip(add_wire(tt, "SHAREOUT_ABOVE", "SHARE"), share_in, "LAB")
        else:
            # Output from last combinational unit
            carry_in = add_wire(tt, f"CARRY[{(z * 2 + i) - 1}]", "CARRY")
            share_in = add_wire(tt, f"SHARE[{(z * 2 + i) - 1}]", "SHARE")

        if z == 9 and i == 1:
            carry_out = add_wire(tt, "CO", "CARRY")
            share_out = add_wire(tt, "SHAREOUT", "SHARE")
        else:
            carry_out = add_wire(tt, f"CARRY[{z * 2 + i}]", "CARRY")
            share_out = add_wire(tt, f"SHARE[{z * 2 + i}]", "SHARE")

        bel = tt.create_bel(f"ALM{z}_COMB{i}", "MISTRAL_MCOMB" if lab.is_mlab else "MISTRAL_COMB",
                            z=z * 6 + BelZ.COMB0 + i)
        # LUT/MUX inputs
        tt.add_bel_pin(bel, "A", ports.get_port(block_type, z, "A"), PinType.INPUT)
        tt.add_bel_pin(bel, "B", ports.get_port(block_type, z, "B"), PinType.INPUT)
        tt.add_bel_pin(bel, "C", ports.get_port(block_type, z, "C"), PinType.INPUT)
        tt.add_bel_pin(bel, "D", ports.get_port(block_type, z, "D"), PinType.INPUT)
        tt.add_bel_pin(bel, "E0", ports.get_port(block_type, z, "E0"), PinType.INPUT)
        tt.add_bel_pin(bel, "E1", ports.get_port(block_type, z, "E1"), PinType.INPUT)
        # LAB halves can only access one F pin
        tt.add_bel_pin(bel, "F", ports.get_port(block_type, z, f"F{i}"), PinType.INPUT)
        # But both MLAB halves can access F0
        if lab.is_mlab:
            tt.add_bel_pin(bel, "F0", ports.get_port(block_type, z, "F0"), PinType.INPUT)
        # Carry/share chain
        tt.add_bel_pin(bel, "CI", carry_in, PinType.INPUT)
        tt.add_bel_pin(bel, "SHAREIN", share_in, PinType.INPUT)
        tt.add_bel_pin(bel, "CO", carry_out, PinType.OUTPUT)
        tt.add_bel_pin(bel, "SHAREOUT", share_out, PinType.OUTPUT)
        # Combinational output
        comb_out.append(add_wire(tt, f"COMBOUT[{z * 2 + i}]", "COMBOUT"))
        tt.add_bel_pin(bel, "COMBOUT", comb_out[i], PinType.OUTPUT)
        if lab.is_mlab:
            # Write address - shared between all ALMs in a LAB
            tt.add_bel_pin(bel, "WA0", ports.get_port(block_type, 2, "F1"), PinType.INPUT)
            tt.add_bel_pin(bel, "WA1", ports.get_port(block_type, 3, "F1"), PinType.INPUT)
            tt.add_bel_pin(bel, "WA2", ports.get_port(block_type, 7, "F1"), PinType.INPUT)
            tt.add_bel_pin(bel, "WA3", ports.get_port(block_type, 6, "F1"), PinType.INPUT)
            tt.add_bel_pin(bel, "WA4", ports.get_port(block_type, 1, "F1"), PinType.INPUT)
            # Write clock and enable appear to be based on bottom FF
            tt.add_bel_pin(bel, "WCLK", sel_clk[1], PinType.INPUT)
            tt.add_bel_pin(bel, "WE", sel_ena[1], PinType.INPUT)

    # Create the flipflops and associated routing
    outputs = ["FFT0", "FFT1", "FFB0", "FFB1"]
    l_outputs = ["FFT1L", "FFB1L"]

    for i in range(4):
        # FF input, selected by *PKREG*
        ff_in.append(add_wire(tt, f"FFIN[{(z * 4) + i}]", "FFIN"))
        tt.create_pip(comb_out[i // 2], ff_in[i], "LAB")
        tt.create_pip(sel_ef[i // 2], ff_in[i], "LAB")
        # FF bel
        bel = tt.create_bel(f"ALM{z}_FF{i}", "MISTRAL_UNUSABLE_FF" if (i % 2 == 1) else "MISTRAL_FF" , z=z * 6 + BelZ.FF0 + i)
        tt.add_bel_pin(bel, "CLK", sel_clk[i // 2], PinType.INPUT)
        tt.add_bel_pin(bel, "ENA", sel_ena[i // 2], PinType.INPUT)
        tt.add_bel_pin(bel, "ACLR", sel_aclr[i // 2], PinType.INPUT)
        tt.add_bel_pin(bel, "SCLR", lab.sclr_wire, PinType.INPUT)
        tt.add_bel_pin(bel, "SLOAD", lab.sload_wire, PinType.INPUT)
        tt.add_bel_pin(bel, "DATAIN", ff_in[i], PinType.INPUT)
        tt.add_bel_pin(bel, "SDATA", sel_ef[i // 2], PinType.INPUT)

        # FF output
        ff_out.append(add_wire(tt, f"FFOUT[{(z * 4) + i}]", "FFOUT"))
        tt.add_bel_pin(bel, "Q", ff_out[i], PinType.OUTPUT)
        # Output mux (*DFF*)
        out = ports.get_port(block_type, z, outputs[i])
        tt.create_pip(ff_out[i], out, "LAB")
        tt.create_pip(comb_out[i // 2], out, "LAB")
        # 'L' output mux where applicable
        if i == 1 or i == 3:
            l_out = ports.get_port(block_type, z, l_outputs[i // 2])
            tt.create_pip(ff_out[i], l_out, "LAB")
            tt.create_pip(comb_out[i // 2], l_out, "LAB")

    # TODO: MLAB-specific pins

def create_lab(cv, tt, ports, block_type):
    is_mlab = block_type == "MLAB"
    lab = Lab(is_mlab)

    # Create common control set configuration. This is actually a subset of what's possible, but errs on the side of
    # caution due to incomplete documentation

    # Clocks - hardcode to CLKA choices, as both CLKA and CLKB coming from general routing causes unexpected
    # permutations
    for i in range(3):
        lab.clk_wires.append(add_wire(tt, f"CLK{i}", "LAB_CLK"))
        tt.create_pip(ports.get_port(block_type, -1, "CLKIN", 0), lab.clk_wires[i], "LAB")  # dedicated routing
        tt.create_pip(ports.get_port(block_type, -1, "DATAIN", 0), lab.clk_wires[i], "LAB") # general routing

    # Enables - while it looks from the config like there are choices for these, it seems like EN0_SEL actually selects
    # SCLR not ENA0 and EN1_SEL actually selects SLOAD?
    lab.ena_wires.append(ports.get_port(block_type, -1, "DATAIN", 2))
    lab.ena_wires.append(ports.get_port(block_type, -1, "DATAIN", 3))
    lab.ena_wires.append(ports.get_port(block_type, -1, "DATAIN", 0))

    # ACLRs - only consider general routing for now
    lab.aclr_wires.append(ports.get_port(block_type, -1, "DATAIN", 3))
    lab.aclr_wires.append(ports.get_port(block_type, -1, "DATAIN", 2))

    # SCLR and SLOAD - as above it seems like these might be selectable using the "EN*_SEL" bits but play it safe for
    # now
    lab.sclr_wire = ports.get_port(block_type, -1, "DATAIN", 3)
    lab.sload_wire = ports.get_port(block_type, -1, "DATAIN", 1)

    for i in range(10):
        create_alm(cv, tt, ports, i, lab)

def create_gpio(cv, tt, ports, block):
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

def create_clkbuf(cv, tt, ports, block):
    for z in range(4):
        # For now we only consider the input path from general routing, other inputs like dedicated clock pins are
        # still a TODO
        bel = tt.create_bel(f"CLKBUF[{z}]", "MISTRAL_CLKENA", z=BelZ.CLKBUF0 + z)
        tt.add_bel_pin(bel, "A", ports.get_port(block, -1, "CLKIN", z), PinType.INPUT)
        tt.add_bel_pin(bel, "Q", ports.get_port(block, z, "CLKOUT"), PinType.OUTPUT)
        # TODO: enable pin

def create_control(cv, tt, ports, block):
    bel = tt.create_bel("cyclonev_oscillator", "cyclonev_oscillator", z=BelZ.OSCILLATOR)
    tt.add_bel_pin(bel, "oscena", ports.get_port("CTRL", -1, "OSC_ENA"), PinType.INPUT)
    tt.add_bel_pin(bel, "clkout", ports.get_port("CTRL", -1, "CLK_OUT"), PinType.OUTPUT)
    tt.add_bel_pin(bel, "clkout1", ports.get_port("CTRL", -1, "CLK_OUT1"), PinType.OUTPUT)

def create_hps_mpu_general_purpose(cv, tt, ports, block):
    bel = tt.create_bel("cyclonev_hps_interface_mpu_general_purpose", "cyclonev_hps_interface_mpu_general_purpose",
                        z=BelZ.HPS_MPU_GENERAL_PURPOSE)
    for i in range(32):
        tt.add_bel_pin(bel, f"gp_in[{i}]", ports.get_port("HPS_MPU_GENERAL_PURPOSE", -1, "GP_IN", i), PinType.INPUT)
        tt.add_bel_pin(bel, f"gp_out[{i}]", ports.get_port("HPS_MPU_GENERAL_PURPOSE", -1, "GP_OUT", i), PinType.OUTPUT)

def create_m10k(cv, tt, ports, block):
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

def create_dsp(cv, tt, ports, block):
    bel = tt.create_bel("MISTRAL_DSP", "MISTRAL_DSP", z=BelZ.DSP)
    for bi in range(12):
        for z in range(9):
            tt.add_bel_pin(bel, f"DATAIN[{bi}][{z}]", ports.get_port("DSP", bi, "DATAIN", z), PinType.INPUT)
    for z in range(74):
        tt.add_bel_pin(bel, f"RESULT[{z}]", ports.get_port("DSP", -1, "RESULT", z), PinType.OUTPUT)
    # TODO: clock and control inputs

def create_hps_periph(cv, tt, ports, block_type):
    all_pnodes = cv.get_all_pnodes_for_block(block_type)
    bel = tt.create_bel(block_type.lower(), f"cyclonev_{block_type.lower()}", z=len(tt.bels))
    for port, pi, is_output in sorted(all_pnodes):
        try:
            w = ports.get_port(block_type, -1, port, pi)
        except ValueError:
            continue # wire doesn't connect in this device/tile: skip
        tt.add_bel_pin(bel, f"{port.lower()}[{pi}]" if pi != -1 else port.lower(),
            w, PinType.OUTPUT if is_output else PinType.INPUT)


MISTRAL_BELS = {
    # "CBUF": [],
    # "CMUXCR": [],
    "CMUXHG": create_clkbuf,
    # "CMUXHR": [],
    # "CMUXP": [],
    "CMUXVG": create_clkbuf,
    # "CMUXVR": [],
    "CTRL": create_control,
    # "DEDICATED_PROGRAMMING_PAD": [],
    # "DLL": [],
    # "DQS16": [],
    "DSP": create_dsp,
    # "FPLL": [],
    "GPIO": create_gpio,
    # "HIP": [],
    # "HMC": [],
    "HPS_BOOT": create_hps_periph,
    # "HPS_CLOCKS": [],
    "HPS_CLOCKS_RESETS": create_hps_periph,
    "HPS_CROSS_TRIGGER": create_hps_periph,
    "HPS_DBG_APB": create_hps_periph,
    "HPS_DMA": create_hps_periph,
    "HPS_FPGA2HPS": create_hps_periph,
    "HPS_FPGA2SDRAM": create_hps_periph,
    "HPS_HPS2FPGA": create_hps_periph,
    "HPS_HPS2FPGA_LIGHT_WEIGHT": create_hps_periph,
    "HPS_INTERRUPTS": create_hps_periph,
    "HPS_JTAG": create_hps_periph,
    "HPS_LOAN_IO": create_hps_periph,
    "HPS_MPU_EVENT_STANDBY": create_hps_periph,
    "HPS_MPU_GENERAL_PURPOSE": create_hps_mpu_general_purpose,
    "HPS_PERIPHERAL_CAN": create_hps_periph,
    "HPS_PERIPHERAL_EMAC": create_hps_periph,
    "HPS_PERIPHERAL_I2C": create_hps_periph,
    "HPS_PERIPHERAL_NAND": create_hps_periph,
    "HPS_PERIPHERAL_QSPI": create_hps_periph,
    "HPS_PERIPHERAL_SDMMC": create_hps_periph,
    "HPS_PERIPHERAL_SPI_MASTER": create_hps_periph,
    "HPS_PERIPHERAL_SPI_SLAVE": create_hps_periph,
    "HPS_PERIPHERAL_UART": create_hps_periph,
    "HPS_PERIPHERAL_USB": create_hps_periph,
    "HPS_STM_EVENT": create_hps_periph,
    "HPS_TEST": create_hps_periph,
    "HPS_TPIU_TRACE": create_hps_periph,
    # "HSSI": [],
    # "HSSI_INPUT": [],
    # "HSSI_OUTPUT": [],
    # "JTAG": [],
    "LAB": create_lab,
    # "LVL": [],
    "M10K": create_m10k,
    "MLAB": create_lab,
    # "PMA3": [],
    # "SERPAR": [],
    # "TERM": [],
}

# Delays of pips in ps, by type of source routing node; or LAB for ones inside of LAB created by us
# This is guesswork based on average of (interconnect delay / number of pips)
PIP_DELAYS = {
    "LAB": (20, ),
    "SCLK": (136, 136, 139, 139),
    "SCLKB1": (296, 296, 370, 370),
    "SCLKB2": (71, 71, 83, 83),
    "HCLK": (183, 183, 239, 239),
    "HCLKB": (165, 165, 244, 244),
    "XCLKB1": (97, 97, 125, 125),
    "GIN": (100, ),
    "H14": (273, 286, 288, 291),
    "H3": (196, 226, 163, 173),
    "H6": (220, 275, 199, 217),
    "V12": (361, 374, 337, 340),
    "V2": (214, 231, 163, 175),
    "V4": (290, 294, 243, 245),
    "WM": (0, ), # WM explicitly has zero delay.
    "TD": (208, 208, 177, 177),
}

def set_pip_delays(ch, speed_grades):
    # TODO: speed grades
    for grade in speed_grades:
        for name in list(ch.timing.pip_classes):
            delay = PIP_DELAYS.get(name, (0, ))
            ch.timing.set_pip_class(grade, name, TimingValue(min(delay), max(delay)))

# Create wire connected to routing node in each tile
def create_input(tt, locs, source, nodes, wire_type="INPUT"):
    name = f"{wire_type}[{len(tt.wires)}]"
    wire = tt.create_wire(name, wire_type)
    for (x, y), rnode in zip(locs, source):
        if rnode is not None:
            nodes[rnode].append(NodeWire(x, y, wire.index))
    return name

def create_lab_routing(tt):
    def create_wire(name: str) -> str:
        if not tt.has_wire(name):
            wire = tt.create_wire(name, name.split("[")[0])
            wire.flags = WIRE_ROUTING_NODE
        return name

    def create_pip(src: str, dst: str):
        tt.create_pip(src, dst, src.split("[")[0])

    # The 46 Tile-data Dispatch signals and 20 Loopback Dispatch signals are split into four groups, A-D.
    # Each of the 84 Generic OUTputs connects to one of (A, B) and one of (C, D) in a repeating pattern.
    # Each Generic Output feeds a logic input (a LAB contains 10 ALMs of 8 inputs each, plus 4 control signals)
    TD = {
        'A': [0, 6, 8, 20, 22, 23, 33, 35, 36, 37, 38],
        'B': [1, 2, 3, 4, 5, 7, 9, 24, 25, 26, 32, 34],
        'C': [10, 11, 12, 13, 15, 17, 18, 21, 28, 29, 30, 39, 45],
        'D': [14, 16, 19, 27, 31, 40, 41, 42, 43, 44],
    }

    # tile-data dispatch groups
    td = [create_wire(f"TD[{n}]") for n in range(46)]
    td_a = [td[n] for n in TD['A']]
    td_b = [td[n] for n in TD['B']]
    td_c = [td[n] for n in TD['C']]
    td_d = [td[n] for n in TD['D']]

    LD = {
        'A': [2, 3, 4, 5, 10, 13, 14],
        'B': [0, 1, 7, 9, 12, 18],
        'C': [6, 8, 11, 16, 17],
        'D': [15, 19],
    }

    # loopback dispatch groups
    ld = [create_wire(f"LD[{n}]") for n in range(20)]
    ld_a = [ld[n] for n in LD['A']]
    ld_b = [ld[n] for n in LD['B']]
    ld_c = [ld[n] for n in LD['C']]
    ld_d = [ld[n] for n in LD['D']]

    def connect_dispatch(dispatches: list[str], gout: str):
        for dispatch in dispatches:
            create_pip(dispatch, gout)

    def connect_a(gout: str):
        connect_dispatch(td_a, gout)
        connect_dispatch(ld_a, gout)

    def connect_b(gout: str):
        connect_dispatch(td_b, gout)
        connect_dispatch(ld_b, gout)

    def connect_c(gout: str):
        connect_dispatch(td_c, gout)
        connect_dispatch(ld_c, gout)

    def connect_d(gout: str):
        connect_dispatch(td_d, gout)
        connect_dispatch(ld_d, gout)

    # generic output
    gout = [create_wire(f"GOUT[{n}]") for n in range(84)]

    for idx in range(84):
        if idx % 2 == 0:
            connect_b(gout[idx])
        else:
            connect_a(gout[idx])

        if idx % 8 in [0, 3, 5, 6]:
            connect_d(gout[idx])
        else:
            connect_c(gout[idx])

    # The 40 Generic Inputs are the outputs of the ALMs (10 ALMs of 4 outputs each).
    # Some of these Generic Inputs connect back to the Tile-data Dispatch muxes.
    GIN_TO_TD = {
        0: 0,
        4: 2,
        6: 2,
        8: 3,
        10: 3,
        12: 4,
        14: 4,
        16: 5,
        18: 6,
    }

    # generic input
    gin = [create_wire(f"GIN[{n}]") for n in range(40)]

    for gin_idx in range(40):
        if gin_idx % 20 in GIN_TO_TD:
            td_idx = (39 if gin_idx >= 20 else 32) + GIN_TO_TD[gin_idx % 20]
            create_pip(gin[gin_idx], td[td_idx])

def create_routing(cv, tt, blocks, locs, names, rnodes, nodes):
    muxes = list(zip(*[rnodes[x][y] for x, y in locs]))
    wires = dict(zip(muxes, names))
    for name in names:
        wire = tt.create_wire(name, name.split("[")[0])
        wire.flags = WIRE_ROUTING_NODE

    lab = "LAB" in blocks or "MLAB" in blocks
    if lab:
        create_lab_routing(tt)

    for mux, name in zip(muxes, names):
        if lab and name.startswith("GOUT["):
            continue # all pips already added by create_lab_routing
        all_sources = [cv.rnode_sources(rnode) for rnode in mux]
        if lab and name.startswith("TD["):
            # Keep only generic inputs from other tiles, pips from local ones already added by create_lab_routing
            for (x, y), sources in zip(locs, all_sources):
                sources["GIN"] = [s for s in sources.get("GIN", []) if s not in rnodes[x][y]]
        # Pip delay depends on type of source, so it must be the same in all tiles
        for src_type in sorted(set().union(*all_sources)):
            sources = [s.get(src_type, []) for s in all_sources]
            for i in range(max(len(s) for s in sources)):
                source = tuple([s[i] if i < len(s) else None for s in sources])
                if source not in wires:
                    wires[source] = create_input(tt, locs, source, nodes)
                tt.create_pip(wires[source], name, src_type)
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
            raise ValueError(f"port {block}.{bi}.{port}.{pi} is not connected in {self.tt.type_name}")
        if source not in self.wires:
            self.wires[source] = create_input(self.tt, self.locs, source, self.nodes, "PORT")
        return self.wires[source]

def get_gpio_data(cv, x, y, z, nodes):
    oein = []
    for i in range(2):
        rnode = cv.port_to_rnode(x, y, "GPIO", z, "OEIN", i)
        oein.append(NodeWire(0, 0, -1) if rnode is None else nodes[rnode][0])
    return GpioData(x, y, z, cv.gpio_to_dqs16(x, y, z) or (0, 0, -1), oein)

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
        wires = create_routing(cv, tt, blocks, locs, names, rnodes, nodes)
        ports = Ports(cv, tt, locs, wires, nodes)
        for block in blocks:
            if block in MISTRAL_BELS:
                MISTRAL_BELS[block](cv, tt, ports, block)
        for x, y in locs:
            ch.set_tile_type(x, y, tt_name)

    for wires in nodes.values():
        if len(wires) > 1:
            ch.add_node(wires)

    # Carry/share chain between LABs
    for x in range(width):
        for y in range(height - 1):
            if ch.tile_type_at(x, y).has_wire("CO_ABOVE") and ch.tile_type_at(x, y + 1).has_wire("CO"):
                ch.add_node([NodeWire(x, y + 1, "CO"), NodeWire(x, y, "CO_ABOVE")])
                ch.add_node([NodeWire(x, y + 1, "SHAREOUT"), NodeWire(x, y, "SHAREOUT_ABOVE")])

    speed_grades = sorted({str(m.speed) for m in models})
    ch.set_speed_grades(speed_grades)
    set_pip_delays(ch, speed_grades)
    packages = {m.package: m for m in models}
    banks = sorted({pin.bank for model in packages.values() for pin in model.io_pins})
    gpios = [get_gpio_data(cv, x, y, z, nodes) for x in range(width) for y in range(height) if "GPIO" in cv.pos_get_bels(x, y) for z in range(4)]
    ch.extra_data = ChipExtraData([ch.strs.id(bank) for bank in banks], gpios)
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
