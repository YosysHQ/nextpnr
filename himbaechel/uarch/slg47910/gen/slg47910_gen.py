#!/usr/bin/env python3
#  nextpnr -- Next Generation Place and Route
#
#  Copyright (C) 2026  Jonas Karg <jonas.karg@hotmail.com>
#
#  Permission to use, copy, modify, and/or distribute this software for any
#  purpose with or without fee is hereby granted, provided that the above
#  copyright notice and this permission notice appear in all copies.
#
#  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
#  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
#  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
#  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
#  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
#  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
#  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
#

"""
This script builds the chip database from the ForgeFPGA routing graph and timing data
for the Renesas ForgeFPGA SLG47910.
"""

import argparse
from collections import defaultdict
import json
import os
import re
import sys

sys.path.append(os.path.join(os.path.dirname(__file__), "../../.."))
from himbaechel_dbgen.chip import BEL_FLAG_GLOBAL, Chip, ClockEdge, NodeWire, PinType, TimingValue


# BEL flag for LUTs and RAM on memory sites.
# This is used in slg47910.cc to select LUT timing.
BEL_FLAG_MEMORY = 0x100


def cells(chip, grade, arcs):
    """Add cell timing arcs for one speed grade."""
    def value(pair):
        return TimingValue(pair[0], pair[1])
    lut = chip.timing.add_cell_variant(grade, "SLG_LUT")
    for pin, delay in arcs["LUT"].items():
        lut.add_comb_arc(pin, "O", value(delay))
    # Reuse the full LUT delays for the lower LUT because it has no measured arcs.
    lower_lut = chip.timing.add_cell_variant(grade, "SLG_LUTL")
    for pin, delay in arcs["LUT"].items():
        feeds_lower_lut = pin != "I5"
        if feeds_lower_lut:
            lower_lut.add_comb_arc(pin, "O", value(delay))
    # Apply the measured LUT_M delays to both the full and lower LUTs on memory sites.
    memory_lut = chip.timing.add_cell_variant(grade, "SLG_LUT_M")
    memory_lower_lut = chip.timing.add_cell_variant(grade, "SLG_LUTL_M")
    for pin, delay in arcs["LUT_M"].items():
        memory_lut.add_comb_arc(pin, "O", value(delay))
        feeds_lower_lut = pin != "I5"
        if feeds_lower_lut:
            memory_lower_lut.add_comb_arc(pin, "O", value(delay))
    carry = chip.timing.add_cell_variant(grade, "SLG_CARRY")
    carry_delays = arcs["CARRY"]
    carry.add_comb_arc("CI", "CO", value(carry_delays["CI_CO"]))
    carry.add_comb_arc("P", "CO", value(carry_delays["P_CO"]))
    carry.add_comb_arc("DI", "CO", value(carry_delays["P_CO"]))
    carry.add_comb_arc("CI", "O", value(carry_delays["CI_O"]))
    carry.add_comb_arc("P", "O", value(carry_delays["CI_O"]))
    ff = chip.timing.add_cell_variant(grade, "SLG_FF")
    ff_delays = arcs["FF"]
    for pin in ("D", "CE", "R"):
        ff.add_setup_hold("CLK", pin, ClockEdge.RISING, value(ff_delays["SETUP"]), TimingValue(0))
    ff.add_clock_out("CLK", "Q", ClockEdge.RISING, value(ff_delays["CLK_Q"]))
    ram = chip.timing.add_cell_variant(grade, "SLG_RAM")
    ram_comb = value(arcs["LUT_M"]["I0"])
    for pin in ("WE", "A_XI", "B_XI", "C_XI", "D_XI"):
        ram.add_setup_hold("CLK", pin, ClockEdge.RISING, value(ff_delays["SETUP"]), TimingValue(0))
    for slice_name in ("A", "B", "C", "D"):
        for k in range(5):
            pin = f"{slice_name}_I{k}"
            ram.add_setup_hold(
                "CLK", pin, ClockEdge.RISING, value(ff_delays["SETUP"]), TimingValue(0))
            for out in ("O_D", "O_C", "OMUX_A", "OMUX_B", "OMUX_C"):
                ram.add_comb_arc(pin, out, ram_comb)
    for pin in ("A_XI", "B_XI", "C_XI"):
        for out in ("OMUX_A", "OMUX_B", "OMUX_C"):
            ram.add_comb_arc(pin, out, ram_comb)
    for out in ("O_D", "O_C", "OMUX_A", "OMUX_B", "OMUX_C"):
        ram.add_clock_out("CLK", out, ClockEdge.RISING, value(ff_delays["CLK_Q"]))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--db", required=True, help="Project-Inkwell/forgefpga-db checkout")
    parser.add_argument("--bba", required=True, help="bba file to write")
    args = parser.parse_args()

    def read_db(filename):
        with open(os.path.join(args.db, "slg47910", filename), encoding="utf-8") as db_file:
            return json.load(db_file)

    db = read_db("graph.json")
    width, height = db["grid"]["width"], db["grid"]["height"]
    wires = {wire["id"]: wire for wire in db["wires"]}
    sites = []
    logic_sites = []
    memory_pins = {}
    for site in db["sites"]:
        is_logic_site = site["type"] == "L0"
        is_io_site = site["type"] == "L6"
        is_memory_site = site["type"] == "L1"
        if is_logic_site:
            logic_sites.append(site)
            sites.append(site)
        elif is_io_site:
            sites.append(site)
        elif is_memory_site:
            memory_pins[(site["x"], site["y"])] = {pin["name"]: pin for pin in site["pins"]}

    # Encode each site pin's direction and index in its wire type.
    pin_type = {}
    for site in sites:
        for pin in site["pins"]:
            is_input = pin["dir"] == "I"
            pin_type[pin["node"]] = ("SPI_" if is_input else "SPO_") + pin["name"][1:]

    # Enable and reset share the four I5 pins.
    # All 14,000 routes we observed used I5.
    shared_i5_pins = {str(6 * slice_index + 5) for slice_index in range(4)}
    chip = Chip("slg47910", "slg47910", width, height)
    chip.strs.read_constids(os.path.join(os.path.dirname(__file__), "..", "constids.inc"))
    by_tile = {
        (x, y): chip.create_tile_type(f"T_{x}_{y}")
        for x in range(width) for y in range(height)
    }
    aliases = {}  # node id -> [(x, y, alias name)]
    clock_pads = {}

    def type_of(node_id):
        return pin_type.get(node_id) or "SM"

    def local(x, y, node_id):
        """The name of node `node_id` in tile (x, y): its own, or an alias there."""
        wire = wires[node_id]
        is_local_wire = (wire["x"], wire["y"]) == (x, y)
        if is_local_wire:
            return wire["name"]
        name = f"@{wire['x']}_{wire['y']}_{wire['name']}"
        tile = by_tile[(x, y)]
        needs_alias = not tile.has_wire(name)
        if needs_alias:
            tile.create_wire(name, type_of(node_id))
            aliases.setdefault(node_id, []).append((x, y, name))
        return name

    # Load the speed grades in order so the first is the default.
    # Each pip delay includes the destination wire.
    timing = read_db("timing.json")
    grades = timing["grades"]
    chip.set_speed_grades(grades)
    pip_class = timing["pips"]

    # Map each output pin to its timing port, starting with O26 as port 0.
    # The delay includes the site pin and the first routed wire.
    # Each timing key has the form out:<layer>/<type>/o<port>><wire>.
    outputs = timing["outputs"]
    out_port = {}
    for site in logic_sites:
        for pin in site["pins"]:
            is_output = pin["dir"] == "O"
            if is_output:
                out_port[pin["node"]] = int(pin["name"][1:]) - 26

    def pip(tile, source_wire, sink_wire, kind, timing_key=None):
        # Cell delays already account for connections inside a site.
        has_output_delay = timing_key in outputs
        delay = pip_class.get(timing_key) or (timing_key if has_output_delay else "T0")
        connection = tile.create_pip(source_wire, sink_wire, delay)
        connection.pip_type = chip.strs.id(kind)

    for wire in db["wires"]:
        by_tile[(wire["x"], wire["y"])].create_wire(wire["name"], type_of(wire["id"]))

    # The allowed mux hops come from observed vendor routes (hops.json).
    # Other edges sent signals to the wrong pads in hardware tests.
    hops = {
        (tuple(sink_key), tuple(source_key), dx, dy)
        for sink_key, source_key, dx, dy, _ in read_db("hops.json")
    }

    def hop_key(node_id):
        match = re.fullmatch(r"([UD])(\d+)B(\d+)N(\d+)", wires[node_id]["name"])
        is_mux_wire = match is not None
        return (int(match[2]), match[1], int(match[3]), int(match[4])) if is_mux_wire else None

    # Record the pad coordinates for each REST pip so the router can reserve the output enables.
    rests = defaultdict(list)
    for site in sites:
        for node_id in site.get("rest", []):
            rests[node_id].append(f"{site['x']},{site['y']}")

    hop_keys = {node_id: hop_key(node_id) for node_id in wires}
    seen = set()
    for edge in db["pips"]:
        source_id, sink_id = edge["src"], edge["dst"]
        is_duplicate_pip = (source_id, sink_id) in seen
        if is_duplicate_pip:
            continue
        seen.add((source_id, sink_id))

        source, sink = wires[source_id], wires[sink_id]
        x, y = sink["x"], sink["y"]
        is_mux_hop = hop_keys[source_id] is not None and hop_keys[sink_id] is not None
        if is_mux_hop:
            hop = (hop_keys[sink_id], hop_keys[source_id], x - source["x"], y - source["y"])
            is_unobserved_hop = hop not in hops
            if is_unobserved_hop:
                continue

        starts_at_output = source_id in out_port
        if starts_at_output:
            timing_key = f"out:L/RBB_6L/o{out_port[source_id]}>{sink['name']}"
        else:
            timing_key = f"{x},{y},{source['name']},{sink['name']}"
        is_rest_pip = sink_id in rests
        kind = "REST:" + ";".join(rests[sink_id]) if is_rest_pip else "PIP"
        pip(by_tile[(x, y)], local(x, y, source_id), sink["name"], kind, timing_key)

    # Create the global clock inputs at (0, 0) so each site can reach them in one hop.
    # E0 and E1 feed fabric clocks back into the clock network (AN-FG-019).
    clock_tile = by_tile[(0, 0)]
    clock_inputs = [("W0", 0), ("N0", 0), ("N1", 1), ("W1", 0), ("E0", 1), ("E1", 1), ("INV", 1)]
    for z, (token, _domain) in enumerate(clock_inputs):
        wire = f"CLKPAD_{token}"
        clock_tile.create_wire(wire, "CLKPAD")
        bel = clock_tile.create_bel(f"CLKIN_{token}", "SLG_CLKIN", z=100 + z)
        bel.flags = BEL_FLAG_GLOBAL  # its net is the clock tree: no placer pulls cells to (0, 0)
        clock_tile.add_bel_pin(bel, "PAD", wire, PinType.OUTPUT)
        clock_pads[token] = wire

    # Memory rows can also hold logic.
    # The bitstream tools take care of the I4 wiring on these rows.
    site_at = {(site["sx"], site["sy"]): (site["x"], site["y"]) for site in logic_sites}

    memory = set(memory_pins)
    for site in sites:
        x, y = site["x"], site["y"]
        tile = by_tile[(x, y)]
        pins = {pin["name"]: pin for pin in site["pins"]}
        is_memory_site = (x, y) in memory
        input_nodes = []
        for pin in site["pins"]:
            is_input = pin["dir"] == "I"
            if is_input:
                input_nodes.append(pin["node"])
        is_io_site = site["type"] == "L6"
        if is_io_site:
            tile.create_wire("PAD", "PAD")
            bel = tile.create_bel("IOB", "SLG_IOB", z=0)
            tile.add_bel_pin(bel, "PAD", "PAD", PinType.INPUT)
            # Connect OE to the GPIO enable or a second chip control.
            tile.create_wire("OE", "OE")
            tile.add_bel_pin(bel, "OE", "OE", PinType.INPUT)
            # Connect the status signals to IN0 (O4) or IN1 (O5) as specified in AN-FG-019.
            # Use IN0 for GPIO reads because O5 reads zero on hardware.
            for k in range(2):
                tile.create_wire(f"IN{k}", "IN")
                tile.add_bel_pin(bel, f"IN{k}", f"IN{k}", PinType.OUTPUT)
            for pin in site["pins"]:
                wire = local(x, y, pin["node"])
                is_output = pin["dir"] == "O"
                if is_output:
                    pip(tile, f"IN{int(pin['name'][1:]) - 4}", wire, "IOPAD")
                else:
                    pip(tile, wire, "PAD", "IOPAD")
                    pip(tile, wire, "OE", "IOPAD")
            continue

        # Create the L0 clock, enable and reset wires shared by all FFs in the site.
        for name in ("CLK", "CE", "SR"):
            tile.create_wire(name, name)
        # Keep I0-I3 available for LUT inputs.
        for node_id in input_nodes:
            is_shared_input = pin_type[node_id][4:] in shared_i5_pins
            if is_shared_input:
                wire = local(x, y, node_id)
                pip(tile, wire, "CE", "MUX")
                pip(tile, wire, "SR", "MUX")
        # Connect slice A to the carry output of the site below.
        tile.create_wire("CIN", "CIN")
        below = site_at.get((site["sx"], site["sy"] - 1))
        has_carry_input = below is not None
        if has_carry_input:
            alias = f"@{below[0]}_{below[1]}_COUT3"
            tile.create_wire(alias, "COUT")
            aliases.setdefault(("cout",) + below, []).append((x, y, alias))
            pip(tile, alias, "CIN", "CARRY")
        for slice_index in range(4):
            lut_output = f"LUTO{slice_index}"
            ff_data = f"FFD{slice_index}"
            ff_output = f"FFQ{slice_index}"
            xi = f"XI{slice_index}"
            carry_sum, carry_out = f"CYO{slice_index}", f"COUT{slice_index}"
            for wire, kind in (
                (lut_output, "LUTO"), (ff_data, "FFD"), (ff_output, "FFQ"),
                (xi, "XI"), (carry_sum, "CYO"), (carry_out, "COUT"),
            ):
                tile.create_wire(wire, kind)
            # Route a shared I5 pin through XI to the data input of the flip-flop
            # or the generate input of the carry cell.
            for j in range(4):
                shared_input = local(x, y, pins[f"I{j * 6 + 5}"]["node"])
                pip(tile, shared_input, xi, "MUX")
            lut = tile.create_bel(f"LUT{slice_index}", "SLG_LUT", z=slice_index)
            if is_memory_site:
                lut.flags |= BEL_FLAG_MEMORY
            tile.add_bel_pin(lut, "O", lut_output, PinType.OUTPUT)
            for k in range(6):
                lut_input = f"LUTI{slice_index}_{k}"
                tile.create_wire(lut_input, "LUTI")
                tile.add_bel_pin(lut, f"I{k}", lut_input, PinType.INPUT)
                # I0-I3 are local to the slice.
                # MUX_x5 and MUX_x6 each select one of four shared pins for I4 and I5, respectively.
                is_local_input = k < 4
                for j in ([slice_index] if is_local_input else range(4)):
                    site_input = local(x, y, pins[f"I{j * 6 + k}"]["node"])
                    pip(tile, site_input, lut_input, "MUX")
            # Connect each LUT to its slice's O pin.
            lut_site_output = local(x, y, pins[f"O{26 + 3 * slice_index}"]["node"])
            pip(tile, lut_output, lut_site_output, "OMUX")

            # Add the lower LUT5 for split mode.
            # When I5 is high, the lower LUT5 drives xMUX (OX0) and the upper LUT5 drives O.
            lower_lut = tile.create_bel(f"LUTL{slice_index}", "SLG_LUTL", z=20 + slice_index)
            if is_memory_site:
                lower_lut.flags |= BEL_FLAG_MEMORY
            tile.create_wire(f"LUTLO{slice_index}", "LUTLO")
            tile.add_bel_pin(lower_lut, "O", f"LUTLO{slice_index}", PinType.OUTPUT)
            for k in range(5):
                tile.add_bel_pin(lower_lut, f"I{k}", f"LUTI{slice_index}_{k}", PinType.INPUT)
            xmux_output = local(x, y, pins[f"O{27 + 3 * slice_index}"]["node"])
            pip(tile, f"LUTLO{slice_index}", xmux_output, "XMUX")

            ff = tile.create_bel(f"FF{slice_index}", "SLG_FF", z=4 + slice_index)
            tile.add_bel_pin(ff, "D", ff_data, PinType.INPUT)
            tile.add_bel_pin(ff, "Q", ff_output, PinType.OUTPUT)
            tile.add_bel_pin(ff, "CLK", "CLK", PinType.INPUT)
            tile.add_bel_pin(ff, "CE", "CE", PinType.INPUT)
            tile.add_bel_pin(ff, "R", "SR", PinType.INPUT)
            # Connect the LUT, carry sum and XI to the D input mux (MUX_XQ).
            for wire in (lut_output, carry_sum, xi):
                pip(tile, wire, ff_data, "FFDMUX")
            ff_site_output = local(x, y, pins[f"O{28 + 3 * slice_index}"]["node"])
            pip(tile, ff_output, ff_site_output, "OMUX")

            # Connect the second flip-flop to the xMUX output that it shares with the carry sum
            # and the carry output.
            second_ff_data, second_ff_output = f"OFFD{slice_index}", f"OFFQ{slice_index}"
            tile.create_wire(second_ff_data, "OFFD")
            tile.create_wire(second_ff_output, "OFFQ")
            second_ff = tile.create_bel(f"OFF{slice_index}", "SLG_FF", z=12 + slice_index)
            tile.add_bel_pin(second_ff, "D", second_ff_data, PinType.INPUT)
            tile.add_bel_pin(second_ff, "Q", second_ff_output, PinType.OUTPUT)
            for pin, wire in (("CLK", "CLK"), ("CE", "CE"), ("R", "SR")):
                tile.add_bel_pin(second_ff, pin, wire, PinType.INPUT)
            # Connect XI, the first FF's Q and the lower LUT (OX0) to MUX_OXQ.
            for wire in (xi, ff_output, f"LUTLO{slice_index}"):
                pip(tile, wire, second_ff_data, "FFDMUX")
            pip(tile, second_ff_output, xmux_output, "XMUX")

            # Drive P from the LUT and G from XI.
            # The carry cell computes O = P ^ CI and CO = P ? CI : G.
            carry = tile.create_bel(f"CARRY{slice_index}", "SLG_CARRY", z=8 + slice_index)
            tile.add_bel_pin(carry, "P", lut_output, PinType.INPUT)
            tile.add_bel_pin(carry, "DI", xi, PinType.INPUT)
            is_first_slice = slice_index == 0
            tile.add_bel_pin(
                carry, "CI", "CIN" if is_first_slice else f"COUT{slice_index - 1}", PinType.INPUT)
            tile.add_bel_pin(carry, "O", carry_sum, PinType.OUTPUT)
            tile.add_bel_pin(carry, "CO", carry_out, PinType.OUTPUT)
            for wire in (carry_sum, carry_out):
                pip(tile, wire, xmux_output, "XMUX")
        # Connect F7A to A/B, F7C to C/D and F8 to F7A/F7C.
        # Each mux uses XI and xMUX on its assigned slice (A, C or B).
        for name, kind, z, mux_inputs, select_wire, slice_index in (
            ("F7A", "SLG_MUXF7", 16, ("LUTO0", "LUTO1"), "XI0", 0),
            ("F7C", "SLG_MUXF7", 17, ("LUTO2", "LUTO3"), "XI2", 2),
            ("F8", "SLG_MUXF8", 18, ("F7A", "F7C"), "XI1", 1),
        ):
            tile.create_wire(name, "MUXF")
            mux = tile.create_bel(name, kind, z=z)
            tile.add_bel_pin(mux, "I0", mux_inputs[0], PinType.INPUT)
            tile.add_bel_pin(mux, "I1", mux_inputs[1], PinType.INPUT)
            tile.add_bel_pin(mux, "S", select_wire, PinType.INPUT)
            tile.add_bel_pin(mux, "O", name, PinType.OUTPUT)
            xmux_output = local(x, y, pins[f"O{27 + 3 * slice_index}"]["node"])
            pip(tile, name, xmux_output, "XMUX")
        # Model the entire memory site as one SLG_RAM.
        # The write clock goes to CLK and the write enable goes to I4.
        # RAMI carries the low address bits and LUTI*_4 carries bit 4.
        # XI carries the data and higher address bits.
        # The outputs go through LUTO2/3 or F7A/F7C/F8.
        if is_memory_site:
            ram_pins = memory_pins[(x, y)]
            tile.create_wire("RAM_WE", "RAM_WE")
            for j in range(4):
                write_enable_input = local(x, y, pins[f"I{j * 6 + 4}"]["node"])
                pip(tile, write_enable_input, "RAM_WE", "MUX")
            ram = tile.create_bel("RAM", "SLG_RAM", z=24)
            ram.flags |= BEL_FLAG_MEMORY
            tile.add_bel_pin(ram, "CLK", "CLK", PinType.INPUT)
            tile.add_bel_pin(ram, "WE", "RAM_WE", PinType.INPUT)
            for slice_index, slice_name in enumerate(("A", "B", "C", "D")):
                for k in range(4):
                    ram_input = f"RAMI{slice_index}_{k}"
                    tile.create_wire(ram_input, "LUTI")
                    address_input = local(x, y, ram_pins[f"I{slice_index * 6 + k}"]["node"])
                    pip(tile, address_input, ram_input, "MUX")
                    tile.add_bel_pin(ram, f"{slice_name}_I{k}", ram_input, PinType.INPUT)
                tile.add_bel_pin(ram, f"{slice_name}_I4", f"LUTI{slice_index}_4", PinType.INPUT)
                tile.add_bel_pin(ram, f"{slice_name}_XI", f"XI{slice_index}", PinType.INPUT)
            tile.add_bel_pin(ram, "O_A", "LUTO0", PinType.OUTPUT)
            tile.add_bel_pin(ram, "O_B", "LUTO1", PinType.OUTPUT)
            tile.add_bel_pin(ram, "O_D", "LUTO3", PinType.OUTPUT)
            tile.add_bel_pin(ram, "O_C", "LUTO2", PinType.OUTPUT)
            tile.add_bel_pin(ram, "OMUX_A", "F7A", PinType.OUTPUT)
            tile.add_bel_pin(ram, "OMUX_B", "F8", PinType.OUTPUT)
            tile.add_bel_pin(ram, "OMUX_C", "F7C", PinType.OUTPUT)
        # Connect each clock pad to the site clock with one pip.
        for token, pad in clock_pads.items():
            alias = f"@0_0_{pad}"
            tile.create_wire(alias, "CLKPAD")
            aliases.setdefault(("clk", token), []).append((x, y, alias))
            pip(tile, alias, "CLK", "GCLK")

    for (x, y) in by_tile:
        chip.set_tile_type(x, y, f"T_{x}_{y}")
    for i, grade in enumerate(grades):
        chip.timing.set_pip_class(grade, "T0", TimingValue(0))
        for name, delays in timing["classes"].items():
            chip.timing.set_pip_class(grade, name, TimingValue(*delays[i]))
        for name, delays in outputs.items():
            chip.timing.set_pip_class(grade, name, TimingValue(*(delays[i] or [0, 0])))
        cells(chip, grade, timing["cells"][grade])

    # Merge the aliases of each node, starting with its owner.
    for node_id, alias_wires in aliases.items():
        is_special_node = isinstance(node_id, tuple)
        is_clock_node = is_special_node and node_id[0] == "clk"
        if is_clock_node:
            owner = NodeWire(0, 0, clock_pads[node_id[1]])
        elif is_special_node:
            owner = NodeWire(node_id[1], node_id[2], "COUT3")
        else:
            wire = wires[node_id]
            owner = NodeWire(wire["x"], wire["y"], wire["name"])
        chip.add_node([owner] + [NodeWire(x, y, name) for x, y, name in alias_wires])

    chip.write_bba(args.bba)


is_main_module = __name__ == "__main__"
if is_main_module:
    main()
