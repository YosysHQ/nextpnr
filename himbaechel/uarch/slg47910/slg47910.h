/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2026  Jonas Karg <jonas.karg@hotmail.com>
 *
 *  Permission to use, copy, modify, and/or distribute this software for any
 *  purpose with or without fee is hereby granted, provided that the above
 *  copyright notice and this permission notice appear in all copies.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 */

// Declare the SLG47910 backend and the site layout it shares with the chip database generator.

#ifndef HIMBAECHEL_SLG47910_H
#define HIMBAECHEL_SLG47910_H

#include <map>
#include <set>
#include <tuple>

#include "himbaechel_api.h"
#include "himbaechel_helpers.h"
#include "nextpnr.h"

#define HIMBAECHEL_CONSTIDS "uarch/slg47910/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace slg47910 {

// Site layout from gen/slg47910_gen.py.
// Each slice contributes one I4 pin and one I5 pin.
constexpr int GRID_SIZE = 32;

// The four slices in each site are named A, B, C and D.
constexpr int SLICES_PER_SITE = 4;
constexpr int I4_PINS_PER_SITE = SLICES_PER_SITE;
constexpr int I5_PINS_PER_SITE = SLICES_PER_SITE;
constexpr int LUT_INPUTS = 6;
constexpr int LUT_INIT_BITS = 1 << LUT_INPUTS;
constexpr uint64_t LUT_CONST_HIGH_INIT = UINT64_MAX;

// Each slice in a full column contributes one carry bit.
constexpr int MAX_CARRY_BITS = 40;

// Distributed RAM uses I0-I3 for the low address bits.
// I4 can carry either address bit 4 or the write enable.
constexpr int RAM_LOW_ADDRESS_BITS = 4;

// The high address bit goes to I4.
constexpr int RAM_HIGH_ADDRESS_BIT = RAM_LOW_ADDRESS_BITS;
constexpr int RAM_ADDRESS_BITS = RAM_LOW_ADDRESS_BITS + 1;
constexpr int RAM_WORDS_PER_SLICE = 1 << RAM_ADDRESS_BITS;

// The RAM32M model in Yosys xilinx/cells_sim.v has four ports of 32 two-bit words.
// Each port gets one slice in each of two sites.
// The first site holds bit 0 of every word and the second holds bit 1.
constexpr int RAM32M_WORD_BITS = 2;
constexpr int RAM32M_PORT_INIT_BITS = RAM_WORDS_PER_SLICE * RAM32M_WORD_BITS;
constexpr int RAM32M_PLANE_BITS = SLICES_PER_SITE * RAM_WORDS_PER_SLICE;

// ADDRD supplies the write address for all four ports.
constexpr int RAM32M_WRITE_PORT = 3;

// Block RAM clock muxes (datasheet Table 10).
// All four slices on a side share the same read and write clocks.
constexpr int BRAM_SLICES_PER_SIDE = 4;
constexpr int BRAM_SLICES = 2 * BRAM_SLICES_PER_SIDE;
constexpr int BRAM_NORTH_WCLK = 4;
constexpr int BRAM_NORTH_RCLK = 5;
constexpr int BRAM_SOUTH_WCLK = 6;
constexpr int BRAM_SOUTH_RCLK = 7;

// Widths of the PLL control buses in the pad map.
constexpr int PLL_FBDIV_BITS = 12;
constexpr int PLL_REFDIV_BITS = 6;
constexpr int PLL_POSTDIV_BITS = 3;

// The Z coordinate identifies a BEL within a tile in gen/slg47910_gen.py.
// For resources repeated in slices A through D, the base Z is the BEL in slice A.
// The other slices use offsets 1, 2 and 3. For example, FF_Z + 2 selects the primary
// flip-flop in slice C.

constexpr int FF_Z = 4;
constexpr int CARRY_Z = 8;
constexpr int OFF_Z = 12;
constexpr int LUTL_Z = 20;
constexpr int MUXF_Z = 16;
constexpr int RAM_Z = 24;
constexpr int CLKIN_Z = 100;
constexpr int INVERTED_CLKIN_Z = CLKIN_Z + 6;
constexpr int MUXF_SLICE[3] = {0, 2, 1};

// Pad coordinates and output index of a chip control (AN-FG-006).
struct Control
{
    int row;
    int col;
    int out;
};

struct ClockToken
{
    int z;
    int domain;
    const char *side;
};

// Return the GPIO number at these coordinates, or -1 if the pad is not a GPIO.
int gpio_index(int row, int col);

// Check whether the pad at these coordinates belongs to a BRAM block.
bool is_bram_pad(int row, int col);

// Map each BRAM pin name to its pad coordinates and pin index.
const std::map<std::string, Control> &bram_pins();

// Look up the pad outputs that drive the PLL and BRAM control signals.
const std::map<std::string, Control> &control_names();

// Look up the pad inputs that carry the chip status signals and BRAM read data.
const std::map<std::string, Control> &status_names();

// Map each clock input name to its BEL offset, default clock domain and side.
const std::map<std::string, ClockToken> &clock_tokens();

struct SlgImpl : HimbaechelAPI
{
    /**
     *   Backend setup
     */

    // Define the options for pin constraints, speed grade and JSON output files.
    po::options_description getUArchOptions() override;

    // Load the chip database and select the requested or default speed grade.
    void init_database(Arch *arch) override;

    // Look up the cell timing models, memory sites and carry connections between sites.
    void init(Context *ctx) override;

    /**
     *   Packing and placement
     */

    // Map the synthesized design to SLG47910 cells and group the cells that must stay together.
    void pack() override;

    // Place all cell types together so long carry chains can claim an entire column.
    void configurePlacerHeap(PlacerHeapCfg &cfg) override;

    // Find a BEL for each cell in the cluster given the proposed root BEL.
    bool getClusterPlacement(ClusterId cluster, BelId root_bel,
                             std::vector<std::pair<CellInfo *, BelId>> &placement) const override;

    // Return the offset of a cell from its cluster root, accounting for gaps between sites.
    Loc getClusterOffset(const CellInfo *cell) const override;

    // Check whether the cells at this site can share its inputs, outputs and control signals.
    bool isBelLocationValid(BelId bel, bool explain_invalid) const override;

    /**
     *   Routing
     */

    // Select router2 as the default router for the SLG47910.
    std::string getDefaultRouter() const override { return "router2"; }

    // Allow extra room for routing detours around edge pads.
    void configureRouter2(Router2Cfg &cfg) override;

    // Reserve the output enables of active pads before routing.
    void preRoute() override;

    // Allow the router to search the entire chip for a path between the two wires.
    BoundingBox getRouteBoundingBox(WireId src, WireId dst) const override;

    // Reject reserved pips and paths that pass through a pad on the way to another sink.
    bool checkPipAvailForNet(PipId pip, const NetInfo *net) const override;

    // Write the requested JSON files and report timing at the other compatible speed grades.
    void postRoute() override;

    /**
     *   Timing
     */

    // Return zero because the hop graph is not Manhattan-monotonic and the 32x32 grid routes quickly with Dijkstra.
    delay_t estimateDelay(WireId src, WireId dst) const override { return 0; }

    // Look up the delay between two cell ports, including the slower LUT delays at memory sites.
    bool getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort, DelayQuad &delay) const override;

    // Classify the port for timing analysis and report how many clock relationships it has.
    TimingPortClass getPortTimingClass(const CellInfo *cell, IdString port, int &clockInfoCount) const override;

    // Return the clock edge and timing data for the port, accounting for clock inversion.
    TimingClockingInfo getPortClockingInfo(const CellInfo *cell, IdString port, int index) const override;

  private:
    using NewCells = std::vector<std::unique_ptr<CellInfo>>;
    using StatusNets = std::vector<std::tuple<Control, NetInfo *, std::string>>;

    struct IoConfig
    {
        // The default (-1) is a 1x pull-up.
        // A value of 0 selects Hi-Z, 1 selects 1x and 2 selects 2x.
        int pullup = -1;

        // The default (-1) and 0 select 1x drive strength. A value of 1 selects 2x.
        int drive = -1;

        // The default (-1) and 0 select push-pull. A value of 1 selects open-drain.
        int open_drain = -1;

        // Check whether the pin constraints override any electrical setting.
        bool any() const { return pullup >= 0 || drive >= 0 || open_drain >= 0; }
    };

    struct Held
    {
        int x;
        int y;
        int out;
        int value;
    };

    struct BramArc
    {
        IdString clock;
        ClockEdge edge;
        delay_t delay;
        bool is_output;
    };

    HimbaechelHelpers helpers;
    pool<IdString> reserved_pip_types;
    int slice_limit = 2;
    int ram_count = 0;
    std::vector<Loc> memory_sites;
    std::map<std::pair<int, int>, std::pair<int, int>> site_above;
    std::pair<int, int> column_base;

    // BEL flag for LUTs and RAM on memory sites.
    // This must match BEL_FLAG_MEMORY in slg47910_gen.py.
    static constexpr uint32_t BEL_FLAG_MEMORY = 0x100;
    int memory_lut_timing = -1;
    int memory_lower_lut_timing = -1;
    int flipflop_timing = -1;

    // Electrical settings for each GPIO, indexed by GPIO number (0 to 18).
    std::map<int, IoConfig> gpio_configs;
    std::map<std::string, BelId> io_bels;

    // The clock token assigned to each port.
    std::map<std::string, std::string> clock_ports;

    // The chip input driven by each control port.
    std::map<std::string, Control> control_ports;

    // The pad input that supplies each status port.
    std::map<std::string, Control> status_ports;

    // The pad supplies these constant values without routing.
    std::vector<Held> held_controls;

    // Control pad cells indexed by row and column.
    std::map<std::pair<int, int>, CellInfo *> control_cells;

    // Each BRAM clock port and the mux it uses.
    std::vector<std::pair<std::string, int>> bram_clock_ports;

    // The BRAM blocks used by the design. N covers slices 0 to 3 and S covers 4 to 7.
    std::set<char> bram_blocks;

    // Slices reserved by the PCF file or by SLG_BRAM cells.
    std::set<int> bram_slices;

    bool has_pll_cell = false;

    // The SLG_PLL output drives W1.
    NetInfo *pll_output_clock = nullptr;
    std::map<IdString, NetInfo *> output_ff_clocks;
    std::map<IdString, NetInfo *> input_ff_clocks;

    // The clock input selected by each BRAM clock mux (4 to 7).
    std::map<int, std::string> side_clocks;

    // Each entry holds the pad cell name, port, pin and a flag indicating an RDATA pin.
    std::vector<std::tuple<IdString, IdString, Control, bool>> bram_ports;
    dict<std::pair<IdString, IdString>, BramArc> bram_arcs;

    // Falling-edge FFs, RAMs and SRLs use the domain 1 inverter (CLK_9_INV).
    // Each entry links an inverted clock to the original net used for timing.
    dict<IdString, NetInfo *> inverted_clocks;

    // This timing-only port connects to the original clock and has no physical BEL pin.
    IdString id_clk_timed;

    /**
     *   Cell lookups
     */

    // Find the cell bound to the given Z coordinate at this site.
    const CellInfo *bound_at(Loc location, int z) const
    {
        const Loc bel_location(location.x, location.y, z);
        const BelId bel = ctx->getBelByLocation(bel_location);
        return ctx->getBoundBelCell(bel);
    }

    // Read an integer parameter or return the supplied default if it is missing.
    int64_t param(const CellInfo *cell, IdString key, int64_t otherwise = 0) const
    {
        auto parameter = cell->params.find(key);
        const bool is_missing = parameter == cell->params.end();
        return is_missing ? otherwise : parameter->second.as_int64();
    }

    // Read a string parameter or return an empty string if it is missing.
    std::string text(const CellInfo *cell, IdString key) const
    {
        auto parameter = cell->params.find(key);
        const bool is_missing = parameter == cell->params.end();
        return is_missing ? "" : parameter->second.as_string();
    }

    // Check whether the flip-flop has an asynchronous clear or preset.
    bool has_async_reset(const CellInfo *cell) const
    {
        const auto type = text(cell, id_FF_TYPE);
        return type == "FDCE" || type == "FDPE";
    }

    /**
     *   Pin constraints and I/O
     */

    // Read the pin assignments and clock frequencies from the PCF file.
    void read_pins();

    // Find the I/O BEL at the given row and column or report an invalid pad.
    BelId iob_at(int row, int col, const std::string &source_location);

    // Map the top-level ports and the dedicated chip signals to their pads.
    void pack_io();

    // Set a constant control value on the pad or route the signal through PAD or OE.
    void drive_control(const Control &control, NetInfo *net, const std::string &source_name, NewCells &new_cells);

    // Give each output pad a dedicated LUT so its signal can be inverted independently.
    void buffer_pads();

    // Move eligible input and output flip-flops into their GPIO cells.
    void pack_iob_ffs();

    // Check whether the pad port uses a flip-flop packed into the I/O cell.
    bool is_iob_ff_port(const CellInfo *cell, IdString port) const;

    // Connect the packed flip-flop to its clock for timing without routing a clock wire.
    void clock_iob_ff(CellInfo *cell, NetInfo *clock_net);

    /**
     *   Clocks and PLL
     */

    // Find the PLL and check for a second PLL or conflicting pin assignments.
    CellInfo *scan_pll();

    // Validate the PLL settings and connect its control signals, lock output and clock.
    void pack_pll(CellInfo *pll, NewCells &new_cells, StatusNets &statuses);

    // Identify the clock input that drives a BRAM clock net.
    std::string clock_token(const NetInfo *net, const std::string &source_name);

    // Choose a clock domain for the input, moving W0 to domain 1 if domain 0 is taken.
    int clock_domain(const std::string &token) const;

    // Feed a clock generated by the fabric back into the clock network through E0.
    void pack_fabric_clocks();

    // Assign the clock for falling-edge cells to the inverter in domain 1.
    void pack_inverted_clocks();

    // Connect falling-edge cells to the original clock for timing analysis.
    void time_inverted_clocks();

    /**
     *   Block RAM
     */

    // Check whether the BRAM clock mux is free or already uses the requested clock.
    bool side_fits(int mux, const std::string &token) const;

    // Assign the clock input to the BRAM mux or report a conflicting assignment.
    void side_clock(int mux, const std::string &token, const std::string &source_name);

    // Assign each block RAM to a slice with compatible clocks and connect its pins.
    void pack_brams(NewCells &new_cells, StatusNets &statuses);

    // Add the setup and clock-to-output timing arcs for the BRAM ports.
    void time_brams();

    /**
     *   Logic and distributed memory
     */

    // Map distributed RAM and shift registers to the memory sites.
    void pack_rams();

    // Convert the LUTs and inverters to SLG_LUT cells and select the LUT mode.
    void pack_luts();

    // Convert the flip-flops to SLG_FF cells and map their control signals.
    void pack_ffs();

    // Group each wide multiplexer with the LUTs that drive it.
    void pack_muxf();

    // Split the carry chains where necessary and group each segment with its LUTs.
    void pack_carry();

    // Pair each eligible flip-flop with its driving LUT to use the dedicated data path.
    void pair_ffs();

    // Fold the constant inputs into each LUT's truth table.
    void fold_constant_inputs();

    // Pack two compatible LUTs into one slice and give them the same input order.
    void pair_luts();

    // Limit the number of slices used per site to leave room for routing.
    void cap_slices();

    /**
     *   Timing analysis
     */

    // Look up the port's clock and timing arcs before accounting for clock inversion.
    TimingClockingInfo clocking_info(const CellInfo *cell, IdString port, int index) const;

    // Report the maximum clock frequency at each other compatible speed grade.
    void time_other_corners();

    /**
     *   Placement and routing output
     */

    // Follow the first routed pip back to the wire that drives the sink.
    WireId uphill_bound(WireId sink) const;

    // Follow the first routed pip from the source to its destination wire.
    WireId downhill_bound(WireId source) const;

    // Return the net name or the local constant for an unconnected port if one is specified.
    std::string net_of(const CellInfo *cell, IdString port, const char *key = nullptr) const;

    // Read the site pin index from the wire type or return -1 if the prefix does not match.
    int pin_of(WireId wire, const char *prefix) const;

    // Trace the BEL input back to its site pin, following the connection through XI if needed.
    int in_pin(BelId bel, IdString port) const;

    // Choose the clock domain for an output register from the cells that drive it.
    int output_domain(const CellInfo *io_cell, const std::map<std::string, int> &domains) const;

    // Write the cell locations, pin assignments and configuration settings to the placement JSON.
    void emit_placement();

    // Write the routed connections for each net to the routing JSON.
    void emit_routing();
};

} // namespace slg47910

NEXTPNR_NAMESPACE_END

#endif
