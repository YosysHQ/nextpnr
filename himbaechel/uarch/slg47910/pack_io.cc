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

// Connect the top-level ports, clocks, PLLs and block RAM to the SLG47910 pads.
// Fold the tristate buffers and eligible flip-flops into the I/O cells.

#include <algorithm>
#include <cctype>

#include "log.h"
#include "slg47910.h"
#include "util.h"

NEXTPNR_NAMESPACE_BEGIN

namespace slg47910 {

namespace {

// A constant enable needs no OE wire.
// The pad can still be read when its output is disabled.
struct TristateDriver
{
    NetInfo *data;
    NetInfo *output_enable;
    bool is_disabled;
};

} // namespace

// Move W0 to domain 1 when W1 or N0 needs domain 0.
// Mux 8 feeds domain 0 from W0, W1 or N0.
// Mux 9 feeds domain 1 from N1 or W0.
int SlgImpl::clock_domain(const std::string &token) const
{
    std::set<std::string> used;
    for (auto &[port, clock_token] : clock_ports) {
        used.insert(clock_token);
    }

    if (has_pll_cell)
        used.insert("W1");

    const bool is_domain0_taken = used.count("W1") != 0 || used.count("N0") != 0;
    const bool has_domain0_conflict = used.count("W1") != 0 && used.count("N0") != 0;
    const bool lacks_domain_for_w0 = used.count("W0") != 0 && is_domain0_taken && used.count("N1") != 0;

    const bool has_clock_conflict = has_domain0_conflict || lacks_domain_for_w0;
    if (has_clock_conflict)
        log_error("slg47910: more clock inputs than the two clock domains "
                  "hold\n");

    const bool should_move_w0 = (token == "W0" && is_domain0_taken);
    return should_move_w0 ? 1 : clock_tokens().at(token).domain;
}

// Set the constant PLL and BRAM control signals directly at the pad.
// Route the variable control signals through PAD or OE.
// Use the same I/O cell for both outputs of a pad.
void SlgImpl::drive_control(const Control &control, NetInfo *net, const std::string &source_name, NewCells &new_cells)
{
    const CellInfo *driver = net->driver.cell;
    bool is_vcc = driver && driver->type == id_VCC;
    bool is_gnd = driver && driver->type == id_GND;

    const bool is_constant = is_vcc || is_gnd;
    if (is_constant) {
        held_controls.push_back({control.col, control.row, control.out, is_vcc ? 1 : 0});
        return;
    }

    CellInfo *&pad = control_cells[{control.row, control.col}];
    const bool needs_pad = pad == nullptr;

    if (needs_pad) {
        const IdString cell_name = ctx->idf("$ctl_%d_%d", control.row, control.col);
        auto cell = std::make_unique<CellInfo>(ctx, cell_name, id_SLG_IOB);

        const BelId pad_bel = iob_at(control.row, control.col, source_name);
        cell->attrs[id_BEL] = std::string(ctx->nameOfBel(pad_bel));

        cell->attrs[id_CONTROL] = Property(1);
        pad = cell.get();
        new_cells.push_back(std::move(cell));
    }

    const bool uses_oe_pin = control.out != 0;
    IdString pin = uses_oe_pin ? id_OE : id_PAD;
    pad->addInput(pin);
    pad->connectPort(pin, net);

    const bool is_bram_control = is_bram_pad(control.row, control.col);
    if (is_bram_control)
        bram_ports.push_back({pad->name, pin, control, false});
}

// Find the clock input that drives the BRAM clock.
std::string SlgImpl::clock_token(const NetInfo *net, const std::string &source_name)
{
    const bool uses_pll_output = net != nullptr && net == pll_output_clock;
    if (uses_pll_output)
        return "W1";

    const bool has_net = net != nullptr;
    if (has_net) {

        for (auto &[port, token] : clock_ports) {
            const IdString port_id = ctx->id(port);
            const auto source = ctx->ports.find(port_id);
            const bool drives_net = source != ctx->ports.end() && source->second.net == net;
            if (drives_net)
                return token;
        }
    }

    log_error("slg47910: %s carries no clock input's net: a BRAM clock is a clock input\n", source_name.c_str());
}

CellInfo *SlgImpl::scan_pll()
{
    CellInfo *pll = nullptr;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_pll = cell->type == id_SLG_PLL;
        if (!is_pll)
            continue;

        const bool has_multiple_plls = pll != nullptr;
        if (has_multiple_plls)
            log_error("slg47910: the SLG47910 has only one PLL\n");
        pll = cell.get();
    }

    has_pll_cell = pll != nullptr;
    if (!has_pll_cell)
        return nullptr;

    for (auto &[port, token] : clock_ports) {
        const bool uses_pll_clock = token == "W1";
        if (uses_pll_clock)
            log_error("slg47910: SLG_PLL cannot be combined with a manual W1 clock "
                      "constraint on %s\n",
                      port.c_str());
    }

    for (auto &[port, control] : control_ports) {
        const bool is_pll_control = (control.row == 0 && control.col >= 11 && control.col <= 21) ||
                                    (control.row == 31 && control.col >= 19 && control.col <= 21);

        if (is_pll_control)
            log_error("slg47910: SLG_PLL cannot be combined with manual PLL "
                      "control constraint on %s\n",
                      port.c_str());
    }

    for (auto &[port, control] : status_ports) {
        const bool is_pll_lock = control.row == 0 && control.col == 12 && control.out == 1;

        if (is_pll_lock)
            log_error("slg47910: SLG_PLL cannot be combined with manual PLL_LOCK "
                      "constraint on %s\n",
                      port.c_str());
    }

    return pll;
}

void SlgImpl::pack_pll(CellInfo *pll, NewCells &new_cells, StatusNets &statuses)
{
    std::string pll_name = pll->name.str(ctx);
    int64_t fbdiv = param(pll, id_FBDIV, 40);
    int64_t refdiv = param(pll, id_REFDIV, 2);
    int64_t postdiv1 = param(pll, id_POSTDIV1, 4);
    int64_t postdiv2 = param(pll, id_POSTDIV2, 2);
    int64_t bypass = param(pll, id_BYPASS, 0);
    int64_t reference_select = param(pll, id_REF_CLK_SEL, 0);

    // The datasheet's limits (3.3.3 PLL Specifications, 6.3.2 Signal Descriptions).
    const bool is_feedback_divider_invalid = fbdiv < 16 || fbdiv > 400;
    if (is_feedback_divider_invalid)
        log_error("slg47910: %s: FBDIV=%lld out of range 16..400\n", pll_name.c_str(), (long long)fbdiv);

    const bool is_reference_divider_invalid = refdiv < 1 || refdiv > 63;
    if (is_reference_divider_invalid)
        log_error("slg47910: %s: REFDIV=%lld out of range 1..63\n", pll_name.c_str(), (long long)refdiv);

    const bool is_postdiv1_invalid = postdiv1 < 1 || postdiv1 > 7;
    if (is_postdiv1_invalid)
        log_error("slg47910: %s: POSTDIV1=%lld out of range 1..7\n", pll_name.c_str(), (long long)postdiv1);

    const bool is_postdiv2_invalid = postdiv2 < 1 || postdiv2 > 7;
    if (is_postdiv2_invalid)
        log_error("slg47910: %s: POSTDIV2=%lld out of range 1..7\n", pll_name.c_str(), (long long)postdiv2);

    const bool are_dividers_reversed = postdiv2 > postdiv1;
    if (are_dividers_reversed)
        log_error("slg47910: %s: POSTDIV1=%lld POSTDIV2=%lld: the datasheet "
                  "does not accept a POSTDIV2 larger than POSTDIV1; swap them\n",
                  pll_name.c_str(), (long long)postdiv1, (long long)postdiv2);

    const bool is_bypass_valid = bypass == 0 || bypass == 1;
    const bool is_reference_select_valid = reference_select == 0 || reference_select == 1;
    const bool has_invalid_control = !is_bypass_valid || !is_reference_select_valid;
    if (has_invalid_control)
        log_error("slg47910: %s: BYPASS and REF_CLK_SEL must be 0 or 1\n", pll_name.c_str());

    // The internal oscillator runs at 50 MHz.
    // The frequency on GPIO2 depends on the external clock.
    double output_mhz = 0;
    const bool is_bypassed = bypass != 0;
    const bool uses_internal_oscillator = reference_select == 0;
    if (uses_internal_oscillator) {
        const double input_mhz = 50.0;
        const double detector_mhz = input_mhz / refdiv;
        const double oscillator_mhz = detector_mhz * fbdiv;
        output_mhz = is_bypassed ? input_mhz : oscillator_mhz / (postdiv1 * postdiv2);

        if (!is_bypassed) {
            const bool is_detector_too_slow = detector_mhz < 5.0;
            if (is_detector_too_slow)
                log_error("slg47910: %s: 50 MHz / REFDIV=%lld is %.2f MHz, "
                          "below the PLL's 5 MHz minimum\n",
                          pll_name.c_str(), (long long)refdiv, detector_mhz);

            const bool is_oscillator_out_of_range = oscillator_mhz < 500.0 || oscillator_mhz > 2000.0;

            if (is_oscillator_out_of_range)
                log_error("slg47910: %s: 50 MHz * FBDIV / REFDIV is "
                          "%.1f MHz, outside the VCO's 500..2000 MHz\n",
                          pll_name.c_str(), oscillator_mhz);

            const bool is_output_too_slow = output_mhz < 10.0;
            if (is_output_too_slow)
                log_error("slg47910: %s: the PLL's clock would be %.2f MHz, "
                          "below its 10 MHz minimum\n",
                          pll_name.c_str(), output_mhz);
        }
    } else if (!is_bypassed) {
        log_info("slg47910: %s: the PLL takes its clock from GPIO2: make GPIO2's clock * FBDIV / "
                 "REFDIV 500..2000 MHz, and GPIO2's clock / REFDIV at least 5 MHz\n",
                 pll_name.c_str());
    }

    auto hold_control = [&](const std::string &control_name, int value) {
        const Control &control = control_names().at(control_name);
        held_controls.push_back({control.col, control.row, control.out, value & 1});
    };

    hold_control("PLL_REF_CLK_SELECTION", int(reference_select));
    hold_control("PLL_CTRL_BYPASS", int(bypass));

    for (int k = 0; k < PLL_FBDIV_BITS; k++) {
        hold_control("PLL_CTRL_FBDIV[" + std::to_string(k) + "]", int((fbdiv >> k) & 1));
    }

    for (int k = 0; k < PLL_REFDIV_BITS; k++) {
        hold_control("PLL_CTRL_REFDIV[" + std::to_string(k) + "]", int((refdiv >> k) & 1));
    }

    for (int k = 0; k < PLL_POSTDIV_BITS; k++) {
        hold_control("PLL_CTRL_POSTDIV1[" + std::to_string(k) + "]", int((postdiv1 >> k) & 1));
        hold_control("PLL_CTRL_POSTDIV2[" + std::to_string(k) + "]", int((postdiv2 >> k) & 1));
    }

    NetInfo *enable = pll->getPort(id_EN);
    NetInfo *output_clock = pll->getPort(id_CLKOUT);
    NetInfo *lock = pll->getPort(id_LOCK);
    for (IdString port : {id_EN, id_CLKOUT, id_LOCK}) {
        pll->disconnectPort(port);
    }

    const bool has_enable_input = enable != nullptr;
    if (has_enable_input)
        drive_control(control_names().at("PLL_CTRL_EN"), enable, pll_name, new_cells);
    else
        hold_control("PLL_CTRL_EN", 1);

    const bool has_lock_output = lock != nullptr;
    if (has_lock_output)
        statuses.push_back({status_names().at("PLL_LOCK"), lock, pll_name});

    const bool has_clock_output = output_clock != nullptr;
    if (has_clock_output) {
        auto cell = std::make_unique<CellInfo>(ctx, ctx->id("$clk_$pll"), id_SLG_CLKIN);
        cell->addOutput(id_PAD);
        cell->connectPort(id_PAD, output_clock);

        const ClockToken &w1 = clock_tokens().at("W1");
        const Loc pll_location(0, 0, CLKIN_Z + w1.z);
        const BelId pll_bel = ctx->getBelByLocation(pll_location);
        cell->attrs[id_BEL] = std::string(ctx->nameOfBel(pll_bel));
        cell->params[id_CLK_TOKEN] = Property(std::string("W1"));
        cell->params[id_CLK_SIDE] = Property(std::string(w1.side));
        cell->params[id_CLK_DOMAIN] = Property(clock_domain("W1"));

        pll_output_clock = output_clock;
        new_cells.push_back(std::move(cell));

        // An explicit PCF frequency takes precedence over the calculated PLL frequency.
        const bool needs_clock_constraint = output_mhz > 0 && output_clock->clkconstr == nullptr;

        if (needs_clock_constraint) {
            ctx->addClock(output_clock->name, float(output_mhz));
            log_info("slg47910: %s: timing the PLL's clock %s at %.2f MHz\n", pll_name.c_str(),
                     output_clock->name.c_str(ctx), output_mhz);
        }
    }

    log_info("slg47910: packed SLG_PLL %s (FBDIV=%lld REFDIV=%lld POSTDIV1=%lld POSTDIV2=%lld)\n", pll_name.c_str(),
             (long long)fbdiv, (long long)refdiv, (long long)postdiv1, (long long)postdiv2);

    ctx->cells.erase(pll->name);
}

bool SlgImpl::side_fits(int mux, const std::string &token) const
{
    return side_clocks.count(mux) == 0 || side_clocks.at(mux) == token;
}

void SlgImpl::side_clock(int mux, const std::string &token, const std::string &source_name)
{
    const bool can_share_clock = side_fits(mux, token);
    if (!can_share_clock)
        log_error("slg47910: %s: the BRAM clock output (mux %d) takes %s "
                  "already\n",
                  source_name.c_str(), mux, side_clocks.at(mux).c_str());
    side_clocks[mux] = token;
}

// Select the read or write clock mux for the north or south BRAM block.
static int bram_clock_mux(int slice, bool is_read)
{
    const bool is_north_slice = slice < BRAM_SLICES_PER_SIDE;
    if (is_north_slice)
        return is_read ? BRAM_NORTH_RCLK : BRAM_NORTH_WCLK;
    return is_read ? BRAM_SOUTH_RCLK : BRAM_SOUTH_WCLK;
}

// Map each SLG_BRAM port to its BRAM<k>_<port> pin.
// Use the requested SLICE or the first free slice with compatible clocks.
// All four slices on each side share WCLK and RCLK.
void SlgImpl::pack_brams(NewCells &new_cells, StatusNets &statuses)
{
    std::vector<CellInfo *> brams;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_bram = cell->type == id_SLG_BRAM;
        if (is_bram)
            brams.push_back(cell.get());
    }

    for (CellInfo *cell : brams) {
        std::string bram_name = cell->name.str(ctx);
        std::string write_clock = clock_token(cell->getPort(id_WCLK), bram_name + " WCLK");
        std::string read_clock = clock_token(cell->getPort(id_RCLK), bram_name + " RCLK");

        int requested = int(param(cell, id_SLICE, -1));
        int slice = -1;
        for (int k = 0; k < BRAM_SLICES; k++) {
            const bool is_wrong_slice = requested >= 0 && k != requested;
            if (is_wrong_slice)
                continue;
            const bool is_slice_taken = bram_slices.count(k) != 0;
            if (is_slice_taken)
                continue;

            const bool can_share_write_clock = side_fits(bram_clock_mux(k, false), write_clock);
            if (!can_share_write_clock)
                continue;
            const bool can_share_read_clock = side_fits(bram_clock_mux(k, true), read_clock);
            if (!can_share_read_clock)
                continue;

            slice = k;
            break;
        }

        const bool is_out_of_slices = slice < 0;
        if (is_out_of_slices)
            log_error("slg47910: no BRAM slice is left for %s: eight slices, the "
                      "four of a side on one write clock and one read clock\n",
                      bram_name.c_str());

        log_info("slg47910: %s is BRAM slice %d\n", bram_name.c_str(), slice);

        bram_slices.insert(slice);
        const bool is_north_slice = slice < BRAM_SLICES_PER_SIDE;
        bram_blocks.insert(is_north_slice ? 'N' : 'S');
        side_clock(bram_clock_mux(slice, false), write_clock, bram_name);
        side_clock(bram_clock_mux(slice, true), read_clock, bram_name);

        std::vector<IdString> pins;
        for (auto &[pin, info] : cell->ports) {
            pins.push_back(pin);
        }

        for (IdString pin : pins) {
            NetInfo *net = cell->getPort(pin);
            cell->disconnectPort(pin);

            const bool is_clock_pin = pin == id_WCLK || pin == id_RCLK;
            const bool should_skip_pin = !net || is_clock_pin;
            if (should_skip_pin)
                continue;

            std::string name = "BRAM" + std::to_string(slice) + "_" + pin.str(ctx);
            const bool is_status_pin = status_names().count(name) != 0;
            const bool is_control_pin = !is_status_pin && control_names().count(name) != 0;
            if (is_status_pin)
                statuses.push_back({status_names().at(name), net, bram_name});
            else if (is_control_pin)
                drive_control(control_names().at(name), net, bram_name, new_cells);
            else
                log_error("slg47910: %s: a BRAM has no pin %s\n", bram_name.c_str(), pin.c_str(ctx));
        }

        ctx->cells.erase(cell->name);
    }
}

// Use the longest delay listed in ram_def for each BRAM port.
// WCLK and RCLK are only used for timing.
// WCLKINV and RCLKINV select the active edge.
// Narrow modes use WDATA timing for the extra address bits.

void SlgImpl::time_brams()
{
    constexpr double WRITE_SETUP_NS = 1.9;
    constexpr double READ_SETUP_NS = 1.6;
    constexpr double READ_CLOCK_TO_DATA_NS = 22.6;

    static const std::map<std::tuple<int, int, int, bool>, std::string> pins = [] {
        std::map<std::tuple<int, int, int, bool>, std::string> pin_names;
        for (auto &[name, control] : bram_pins()) {
            const bool is_read_data = name.find("RDATA") != std::string::npos;
            const bool was_inserted =
                    pin_names.insert({{control.row, control.col, control.out, is_read_data}, name}).second;

            if (!was_inserted)
                log_error("slg47910: two BRAM pins at RBB_%d_%d %d\n", control.row, control.col, control.out);
        }
        return pin_names;
    }();

    auto clock_net = [&](int mux) -> NetInfo * {
        const bool has_clock_source = side_clocks.count(mux) != 0;
        if (has_clock_source) {

            const std::string &clock_token = side_clocks.at(mux);
            const bool uses_pll_output = clock_token == "W1" && pll_output_clock != nullptr;
            if (uses_pll_output)
                return pll_output_clock;

            for (auto &[port, token] : clock_ports) {
                const bool matches_clock = token == clock_token;
                if (!matches_clock)
                    continue;

                auto source = ctx->ports.find(ctx->id(port));
                const bool has_source_port = source != ctx->ports.end();
                if (has_source_port)
                    return source->second.net;
            }
        }

        return nullptr;
    };

    auto held_at_1 = [&](const std::string &name) {
        const Control &control = control_names().at(name);
        for (const auto &held_control : held_controls) {
            const bool is_same_control =
                    held_control.x == control.col && held_control.y == control.row && held_control.out == control.out;

            if (is_same_control)
                return held_control.value == 1;
        }

        return false;
    };

    for (auto &[cell_name, port, control, is_status] : bram_ports) {
        const std::string &name = pins.at({control.row, control.col, control.out, is_status});
        size_t separator = name.find('_');
        std::string slice = name.substr(0, separator);
        std::string pin = name.substr(separator + 1);

        bool is_write = pin == "NWEN" || pin == "NWCLKEN" || pin.rfind("WADDR", 0) == 0 || pin.rfind("WDATA", 0) == 0;

        bool is_read = pin == "NREN" || pin == "NRCLKEN" || pin.rfind("RADDR", 0) == 0 || is_status;

        const bool is_non_data_pin = !is_write && !is_read;
        if (is_non_data_pin)
            continue;

        NetInfo *net = clock_net(bram_clock_mux(slice[4] - '0', is_read));
        const bool has_clock = net != nullptr;
        if (!has_clock)
            continue;

        CellInfo *cell = ctx->cells.at(cell_name).get();
        IdString clock_port = is_read ? id_RCLK : id_WCLK;

        const bool needs_timing_port = cell->ports.count(clock_port) == 0;
        if (needs_timing_port) {
            cell->addInput(clock_port);
            cell->connectPort(clock_port, net);
            cell->cell_bel_pins[clock_port] = {};
        }

        bool uses_falling_edge = held_at_1(slice + (is_read ? "_RCLKINV" : "_WCLKINV"));
        const double setup_ns = is_write ? WRITE_SETUP_NS : READ_SETUP_NS;
        const double delay_ns = is_status ? READ_CLOCK_TO_DATA_NS : setup_ns;

        bram_arcs[{cell_name, port}] = {clock_port, uses_falling_edge ? FALLING_EDGE : RISING_EDGE,
                                        ctx->getDelayFromNS(delay_ns), is_status};
    }
}

void SlgImpl::pack_io()
{
    CellInfo *pll = scan_pll();
    std::vector<IdString> buffers_to_remove;

    // The inout buffer separates the output driver (I) from the input readers (O).
    std::map<NetInfo *, NetInfo *> driven_by;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_io_buffer =
                cell->type.in(ctx->id("$nextpnr_ibuf"), ctx->id("$nextpnr_obuf"), ctx->id("$nextpnr_iobuf"));

        if (!is_io_buffer)
            continue;

        const bool is_bidirectional =
                cell->type == ctx->id("$nextpnr_iobuf") && cell->getPort(id_O) && cell->getPort(id_I);

        if (is_bidirectional)
            driven_by[cell->getPort(id_O)] = cell->getPort(id_I);

        cell->disconnectPort(id_I);
        cell->disconnectPort(id_O);
        buffers_to_remove.push_back(name);
    }

    for (auto &name : buffers_to_remove) {
        ctx->cells.erase(name);
    }

    auto unpack_tristate = [&](CellInfo *tristate_buffer) {
        NetInfo *data = tristate_buffer->getPort(ctx->id("A"));
        NetInfo *enable = tristate_buffer->getPort(ctx->id("E"));

        for (const char *pin : {"A", "E", "Y"}) {
            tristate_buffer->disconnectPort(ctx->id(pin));
        }

        ctx->cells.erase(tristate_buffer->name);

        const bool has_enable = enable != nullptr;
        const CellInfo *driver = has_enable ? enable->driver.cell : nullptr;
        bool is_disabled = !enable || (driver && driver->type == id_GND);
        bool is_always_on = !is_disabled && driver && driver->type == id_VCC;

        const bool uses_fixed_enable = (is_disabled || is_always_on);
        return TristateDriver{data, uses_fixed_enable ? nullptr : enable, is_disabled};
    };

    NewCells new_cells;
    std::set<std::string> used;
    StatusNets statuses;

    for (auto &[name, port] : ctx->ports) {
        const bool has_connection = port.net != nullptr;
        if (!has_connection)
            continue;

        std::string port_name = name.str(ctx);
        const bool is_input = port.type == PORT_IN;
        const bool is_output = port.type == PORT_OUT;

        const bool is_status_port = status_ports.count(port_name) != 0;
        if (is_status_port) {
            if (!is_input)
                log_error("slg47910: %s reads what the chip states: it must be an "
                          "input\n",
                          port_name.c_str());

            statuses.push_back({status_ports.at(port_name), port.net, port_name});
            used.insert(port_name);

            continue;
        }

        const auto matches_port_name = [&port_name](const auto &entry) { return entry.first == port_name; };
        const bool forwards_bram_clock =
                clock_ports.count(port_name) == 0 &&
                std::any_of(bram_clock_ports.begin(), bram_clock_ports.end(), matches_port_name);

        if (forwards_bram_clock) {
            if (!is_output)
                log_error("slg47910: %s carries a BRAM clock: it must be an output\n", port_name.c_str());

            used.insert(port_name);
            continue;
        }

        const bool is_control_port = control_ports.count(port_name) != 0;
        if (is_control_port) {
            if (!is_output)
                log_error("slg47910: %s drives a chip control: it must be an output\n", port_name.c_str());

            drive_control(control_ports.at(port_name), port.net, port_name, new_cells);
            used.insert(port_name);
            continue;
        }

        const bool is_clock_input = clock_ports.count(port_name) != 0;
        if (is_clock_input) {
            if (!is_input)
                log_error("slg47910: the clock port %s must be an input\n", port_name.c_str());

            const std::string &token = clock_ports.at(port_name);
            const IdString clock_cell_name = ctx->idf("$clk_%s", port_name.c_str());
            auto cell = std::make_unique<CellInfo>(ctx, clock_cell_name, id_SLG_CLKIN);
            cell->addOutput(id_PAD);
            cell->connectPort(id_PAD, port.net);

            const ClockToken &clock = clock_tokens().at(token);
            const Loc clock_location(0, 0, CLKIN_Z + clock.z);
            const BelId clock_bel = ctx->getBelByLocation(clock_location);
            cell->attrs[id_BEL] = std::string(ctx->nameOfBel(clock_bel));
            cell->params[id_CLK_TOKEN] = Property(token);
            cell->params[id_CLK_SIDE] = Property(std::string(clock.side));
            cell->params[id_CLK_DOMAIN] = Property(clock_domain(token));

            used.insert(port_name);
            new_cells.push_back(std::move(cell));
            continue;
        }

        const IdString io_cell_name = ctx->idf("$io_%s", port_name.c_str());
        auto cell = std::make_unique<CellInfo>(ctx, io_cell_name, id_SLG_IOB);
        const bool has_fixed_location = io_bels.count(port_name) != 0;
        if (has_fixed_location) {
            const BelId pad_bel = io_bels.at(port_name);
            cell->attrs[id_BEL] = std::string(ctx->nameOfBel(pad_bel));
            used.insert(port_name);
        }

        // Read the GPIO inputs through IN0 (O4).
        // For bidirectional pads, wire the tristate buffer's data to PAD and its enable to OE.
        if (!is_output) {
            const bool has_output_driver = driven_by.count(port.net) != 0;
            CellInfo *tristate_buffer = has_output_driver ? driven_by.at(port.net)->driver.cell : nullptr;

            const bool is_bidirectional = port.type == PORT_INOUT;
            if (is_bidirectional) {
                const bool is_missing_tristate_driver =
                        tristate_buffer == nullptr || tristate_buffer->type != ctx->id("$_TBUF_");

                if (is_missing_tristate_driver)
                    log_error("slg47910: the inout %s is not driven by "
                              "a tristate buffer\n",
                              port_name.c_str());

                auto output = unpack_tristate(tristate_buffer);
                const bool is_disabled = output.is_disabled;
                if (!is_disabled) {
                    cell->addInput(id_PAD);
                    cell->connectPort(id_PAD, output.data);
                }

                const bool has_enable_wire = output.output_enable != nullptr;
                if (has_enable_wire) {
                    cell->addInput(id_OE);
                    cell->connectPort(id_OE, output.output_enable);
                }
            }

            cell->addOutput(id_IN0);
            cell->connectPort(id_IN0, port.net);
            new_cells.push_back(std::move(cell));
            continue;
        }

        NetInfo *output_data = port.net;
        CellInfo *tristate_buffer = output_data->driver.cell;
        const bool has_tristate_driver = tristate_buffer != nullptr && tristate_buffer->type == ctx->id("$_TBUF_");

        if (has_tristate_driver) {
            auto output = unpack_tristate(tristate_buffer);
            const bool is_disabled = output.is_disabled;
            if (is_disabled)
                continue;

            const bool has_enable_wire = output.output_enable != nullptr;
            if (has_enable_wire) {
                cell->addInput(id_OE);
                cell->connectPort(id_OE, output.output_enable);
            }
            output_data = output.data;
        }

        cell->addInput(id_PAD);

        // A dedicated constant LUT lets the placer keep the driver near the pad.
        const bool has_output_data = output_data != nullptr;
        const CellInfo *driver = has_output_data ? output_data->driver.cell : nullptr;
        bool is_vcc = driver && driver->type == id_VCC;
        bool is_gnd = driver && driver->type == id_GND;
        const bool is_constant = is_vcc || is_gnd;
        if (is_constant) {
            const IdString lut_name = ctx->idf("$const_%s", port_name.c_str());
            auto lut = std::make_unique<CellInfo>(ctx, lut_name, id_SLG_LUT);
            lut->params[id_INIT] = Property(is_vcc ? LUT_CONST_HIGH_INIT : 0ull, LUT_INIT_BITS);
            lut->params[id_LUT_MODE] = Property("LUT5");
            lut->addOutput(id_O);

            const IdString constant_net_name = ctx->idf("$const_%s_o", port_name.c_str());
            NetInfo *held = ctx->createNet(constant_net_name);
            lut->connectPort(id_O, held);
            cell->connectPort(id_PAD, held);
            new_cells.push_back(std::move(lut));
        } else
            cell->connectPort(id_PAD, output_data);

        new_cells.push_back(std::move(cell));
    }

    // Resolve the BRAM clock from the port constraint or the net it carries.
    for (auto &[port_name, mux] : bram_clock_ports) {
        const auto port = ctx->ports.find(ctx->id(port_name));
        const bool has_port = port != ctx->ports.end();
        NetInfo *net = has_port ? port->second.net : nullptr;

        const bool has_clock_constraint = clock_ports.count(port_name) != 0;
        const std::string token = has_clock_constraint ? clock_ports.at(port_name) : clock_token(net, port_name);
        side_clock(mux, token, port_name);
    }

    const bool has_pll = pll != nullptr;
    if (has_pll)
        pack_pll(pll, new_cells, statuses);
    pack_brams(new_cells, statuses);

    // For each status input, check whether we already have a cell for the same pad.
    // Reuse that cell if it exists. Otherwise, create one.
    for (auto &[control, net, port_name] : statuses) {
        const BelId status_bel = iob_at(control.row, control.col, port_name);
        const std::string bel_name = ctx->nameOfBel(status_bel);

        CellInfo *pad = nullptr;
        for (auto &cell : new_cells) {
            auto it = cell->attrs.find(id_BEL);
            const bool is_same_pad = it != cell->attrs.end() && it->second.as_string() == bel_name;

            if (is_same_pad)
                pad = cell.get();
        }

        const bool needs_status_pad = pad == nullptr;
        if (needs_status_pad) {
            const IdString pad_name = ctx->idf("$st_%d_%d", control.row, control.col);
            new_cells.push_back(std::make_unique<CellInfo>(ctx, pad_name, id_SLG_IOB));
            pad = new_cells.back().get();
            pad->attrs[id_BEL] = bel_name;
        }

        const bool uses_second_input = control.out != 0;
        IdString pin = uses_second_input ? id_IN1 : id_IN0;
        pad->addOutput(pin);
        pad->connectPort(pin, net);

        const bool is_bram_status = is_bram_pad(control.row, control.col);
        if (is_bram_status)
            bram_ports.push_back({pad->name, pin, control, true});
    }

    for (auto &cell : new_cells) {
        ctx->cells[cell->name] = std::move(cell);
    }

    time_brams();

    auto check_ports = [&](const auto &ports, const char *kind) {
        for (const auto &entry : ports) {
            const bool is_unused_port = used.count(entry.first) == 0;
            if (is_unused_port)
                log_error("slg47910: the pin file names a %s %s the design has "
                          "not\n",
                          kind, entry.first.c_str());
        }
    };

    check_ports(io_bels, "port");
    check_ports(control_ports, "port");
    check_ports(clock_ports, "clock port");
    check_ports(bram_clock_ports, "port");
}

// Route one fabric clock back through E0 on domain 1 (AN-FG-009, AN-FG-019).
// Drive pad (31,11) with the clock and hold its enable at (31,12) high.
void SlgImpl::pack_fabric_clocks()
{
    std::map<IdString, std::vector<CellInfo *>> clock_users;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_clocked_cell = cell->type.in(id_SLG_FF, id_SLG_RAM);
        NetInfo *clock_net = is_clocked_cell ? cell->getPort(id_CLK) : nullptr;
        const bool is_fabric_clock =
                clock_net && clock_net->driver.cell && clock_net->driver.cell->type != id_SLG_CLKIN;

        if (is_fabric_clock)
            clock_users[clock_net->name].push_back(cell.get());
    }

    const bool no_fabric_clocks = clock_users.empty();
    if (no_fabric_clocks)
        return;

    const bool has_multiple_fabric_clocks = clock_users.size() > 1;
    if (has_multiple_fabric_clocks)
        log_error("slg47910: %zu clocks are made in the fabric (%s, "
                  "%s, ...): the chip takes back one\n",
                  clock_users.size(), clock_users.begin()->first.c_str(ctx),
                  std::next(clock_users.begin())->first.c_str(ctx));

    for (auto &[port, token] : clock_ports) {
        const bool uses_domain1 = clock_domain(token) == 1;
        if (uses_domain1)
            log_error("slg47910: the clock %s made in the fabric needs domain 1, "
                      "which %s (%s) takes\n",
                      clock_users.begin()->first.c_str(ctx), port.c_str(), token.c_str());
    }

    auto &[name, clocked_cells] = *clock_users.begin();
    NetInfo *fabric_clock_net = ctx->nets.at(name).get();

    auto pad = std::make_unique<CellInfo>(ctx, ctx->id("$lac_31_11"), id_SLG_IOB);
    const BelId feedback_pad_bel = iob_at(31, 11, "logic as clock");
    pad->attrs[id_BEL] = std::string(ctx->nameOfBel(feedback_pad_bel));
    pad->attrs[id_CONTROL] = Property(1);
    pad->addInput(id_PAD);
    pad->connectPort(id_PAD, fabric_clock_net);
    held_controls.push_back({12, 31, 0, 1});

    auto clock_input = std::make_unique<CellInfo>(ctx, ctx->id("$clk_$lac"), id_SLG_CLKIN);
    const ClockToken &e0 = clock_tokens().at("E0");
    const Loc clock_location(0, 0, CLKIN_Z + e0.z);
    const BelId clock_bel = ctx->getBelByLocation(clock_location);
    clock_input->attrs[id_BEL] = std::string(ctx->nameOfBel(clock_bel));
    clock_input->params[id_CLK_TOKEN] = Property(std::string("E0"));
    clock_input->params[id_CLK_SIDE] = Property(std::string(e0.side));
    clock_input->params[id_CLK_DOMAIN] = Property(e0.domain);

    NetInfo *feedback_clock = ctx->createNet(ctx->id("$lac_clk"));
    clock_input->addOutput(id_PAD);
    clock_input->connectPort(id_PAD, feedback_clock);

    for (CellInfo *clocked_cell : clocked_cells) {
        clocked_cell->disconnectPort(id_CLK);
        clocked_cell->connectPort(id_CLK, feedback_clock);
    }

    log_info("slg47910: %zu flip-flops on %s, a clock made in the fabric: out at pad (31,11), back "
             "on E0\n",
             clocked_cells.size(), name.c_str(ctx));
    ctx->cells[pad->name] = std::move(pad);
    ctx->cells[clock_input->name] = std::move(clock_input);
}

// Route the inverted clock to CLK.
// Use the original clock's falling edge so paths between opposite edges get half a cycle.
void SlgImpl::time_inverted_clocks()
{
    id_clk_timed = ctx->id("CLK_TIMED");
    int timed_cells = 0;
    for (auto &[name, cell] : ctx->cells) {
        NetInfo *clock_net = cell->getPort(id_CLK);
        const bool should_skip_clock = clock_net == nullptr || inverted_clocks.count(clock_net->name) == 0;

        if (should_skip_clock)
            continue;

        cell->addInput(id_clk_timed);
        cell->connectPort(id_clk_timed, inverted_clocks.at(clock_net->name));
        cell->cell_bel_pins[id_clk_timed] = {};
        timed_cells++;
    }

    for (auto &[inverted_name, original_clock] : inverted_clocks) {
        log_info("slg47910: %d cell(s) on %s timed on the falling edge of %s\n", timed_cells, inverted_name.c_str(ctx),
                 original_clock->name.c_str(ctx));
    }
}

void SlgImpl::pack_inverted_clocks()
{
    auto uses_inverted_clock = [&](const CellInfo *cell) {
        const bool is_flipflop = cell->type == id_SLG_FF;
        if (is_flipflop)
            return param(cell, id_IS_C_INVERTED) != 0;
        const bool is_ram = cell->type == id_SLG_RAM;
        if (is_ram)
            return param(cell, id_IS_WCLK_INVERTED) != 0 || param(cell, id_IS_CLK_INVERTED) != 0;

        return false;
    };

    std::map<NetInfo *, std::vector<CellInfo *>> inverted_by_net;
    for (auto &[name, cell] : ctx->cells) {
        const bool needs_inverter = cell->type.in(id_SLG_FF, id_SLG_RAM) && uses_inverted_clock(cell.get());

        if (!needs_inverter)
            continue;

        NetInfo *clock_net = cell->getPort(id_CLK);
        const bool has_clock = clock_net != nullptr;
        if (!has_clock)
            log_error("slg47910: %s has inverted clock but no CLK connected\n", name.c_str(ctx));

        inverted_by_net[clock_net].push_back(cell.get());
    }

    const bool no_inverted_clocks = inverted_by_net.empty();
    if (no_inverted_clocks)
        return;

    const bool has_multiple_inverted_clocks = inverted_by_net.size() > 1;
    if (has_multiple_inverted_clocks)
        log_error("slg47910: falling-edge clock used on %zu "
                  "different clocks: SLG47910 has only one inverted clock domain (CLK_9_INV)\n",
                  inverted_by_net.size());

    NetInfo *original_clock = inverted_by_net.begin()->first;
    std::vector<CellInfo *> &inverted_cells = inverted_by_net.begin()->second;
    CellInfo *original_clock_input = original_clock->driver.cell;
    const bool is_missing_clock_input = original_clock_input == nullptr || original_clock_input->type != id_SLG_CLKIN;

    if (is_missing_clock_input)
        log_error("slg47910: inverted clock net %s has no SLG_CLKIN "
                  "driver\n",
                  original_clock->name.c_str(ctx));

    int original_domain = int(param(original_clock_input, id_CLK_DOMAIN));
    std::string token = text(original_clock_input, id_CLK_TOKEN);
    std::string side = text(original_clock_input, id_CLK_SIDE);

    const bool uses_domain1 = original_domain == 1;
    if (uses_domain1) {
        for (auto &[name, cell] : ctx->cells) {
            const bool uses_original_clock = cell->type.in(id_SLG_FF, id_SLG_RAM) &&
                                             cell->getPort(id_CLK) == original_clock &&
                                             !uses_inverted_clock(cell.get());

            if (uses_original_clock)
                log_error("slg47910: clock %s (%s) is on domain 1 and cannot "
                          "serve both posedge and negedge flip-flops (only CLK_9 has an inverter)\n",
                          original_clock->name.c_str(ctx), token.c_str());
        }

        original_clock_input->params[id_CLK_INV] = Property(1);
        for (CellInfo *cell : inverted_cells) {
            cell->params.erase(id_IS_C_INVERTED);
            cell->params.erase(id_IS_WCLK_INVERTED);
            cell->params.erase(id_IS_CLK_INVERTED);
        }

        log_info("slg47910: inverted domain 1 clock %s (%s, CLK_9_INV=1) for %zu cell(s)\n",
                 original_clock->name.c_str(ctx), token.c_str(), inverted_cells.size());

        return;
    }

    // Use domain 1 for the inverted copy of the domain 0 clock.
    for (auto &[name, cell] : ctx->cells) {
        const bool is_domain1_taken = cell->type == id_SLG_CLKIN && param(cell.get(), id_CLK_DOMAIN) == 1;

        if (is_domain1_taken)
            log_error("slg47910: falling-edge clock on %s (%s) needs domain 1 "
                      "(CLK_9_INV), which %s already takes\n",
                      original_clock->name.c_str(ctx), token.c_str(), name.c_str(ctx));
    }

    auto clock_input = std::make_unique<CellInfo>(ctx, ctx->id("$clk_$inv"), id_SLG_CLKIN);
    const Loc clock_location(0, 0, INVERTED_CLKIN_Z);
    const BelId clock_bel = ctx->getBelByLocation(clock_location);
    clock_input->attrs[id_BEL] = std::string(ctx->nameOfBel(clock_bel));
    clock_input->params[id_CLK_TOKEN] = Property(token);
    clock_input->params[id_CLK_SIDE] = Property(side);
    clock_input->params[id_CLK_DOMAIN] = Property(1);
    clock_input->params[id_CLK_INV] = Property(1);

    const IdString inverted_net_name = ctx->idf("$clk_inv_%s", original_clock->name.c_str(ctx));
    NetInfo *inverted_net = ctx->createNet(inverted_net_name);
    inverted_clocks[inverted_net->name] = original_clock;
    clock_input->addOutput(id_PAD);
    clock_input->connectPort(id_PAD, inverted_net);

    for (CellInfo *cell : inverted_cells) {
        cell->disconnectPort(id_CLK);
        cell->connectPort(id_CLK, inverted_net);
        cell->params.erase(id_IS_C_INVERTED);
        cell->params.erase(id_IS_WCLK_INVERTED);
        cell->params.erase(id_IS_CLK_INVERTED);
    }

    log_info("slg47910: %zu falling-edge cell(s) on %s (%s) mapped to domain 1 (CLK_9_INV=1)\n", inverted_cells.size(),
             original_clock->name.c_str(ctx), token.c_str());

    ctx->cells[clock_input->name] = std::move(clock_input);
}

// Use the timing of the fabric flip-flops because the database has no separate delays
// for the flip-flops in the I/O cells.
// The CLK port models the dedicated clock path and needs no routing.
void SlgImpl::clock_iob_ff(CellInfo *cell, NetInfo *clock_net)
{
    cell->addInput(id_CLK);
    cell->connectPort(id_CLK, clock_net);
    cell->cell_bel_pins[id_CLK] = {};
}

bool SlgImpl::is_iob_ff_port(const CellInfo *cell, IdString port) const
{
    return cell->type == id_SLG_IOB && ((port == id_PAD && output_ff_clocks.count(cell->name) != 0) ||
                                        (port == id_IN0 && input_ff_clocks.count(cell->name) != 0));
}

// Pack an adjacent FDRE into an input-only or output-only GPIO.
// This requires INIT=0 and unused CE and R pins.
// Skip packing if the IOB attribute is FALSE.
void SlgImpl::pack_iob_ffs()
{
    auto opt_out_attrs = [&](const dict<IdString, Property> &attrs) {
        auto attribute = attrs.find(id_IOB);
        const bool has_iob_attribute = attribute != attrs.end();
        if (!has_iob_attribute)
            return false;

        std::string attribute_value = attribute->second.as_string();
        for (auto &character : attribute_value) {
            character = std::tolower(static_cast<unsigned char>(character));
        }

        return attribute_value == "false" || attribute_value == "0" || attribute_value == "no";
    };

    auto opt_out = [&](const CellInfo *cell) { return opt_out_attrs(cell->attrs); };

    auto is_plain_ff = [&](const CellInfo *ff) {
        return ff != nullptr && ff->type == id_SLG_FF && ff->cluster == ClusterId() && text(ff, id_FF_TYPE) == "FDRE" &&
               param(ff, id_INIT) == 0 && ff->getPort(id_CE) == nullptr && ff->getPort(id_R) == nullptr &&
               ff->getPort(id_CLK) != nullptr && !opt_out(ff);
    };

    auto is_gpio_pad = [&](const CellInfo *io_cell) {
        const bool is_data_pad = io_cell->type == id_SLG_IOB && io_cell->attrs.count(id_CONTROL) == 0;

        const bool should_skip_pad = !is_data_pad || opt_out(io_cell);

        if (should_skip_pad)
            return false;

        auto attribute = io_cell->attrs.find(id_BEL);
        const bool has_location = attribute != io_cell->attrs.end();
        if (!has_location)
            return false;

        BelId bel = ctx->getBelByNameStr(attribute->second.as_string());
        const bool is_invalid_bel = bel == BelId();
        if (is_invalid_bel)
            return false;

        Loc loc = ctx->getBelLocation(bel);
        return gpio_index(loc.y, loc.x) >= 0;
    };

    auto can_pack_net = [&](const NetInfo *net) {
        return net && net->users.entries() == 1 && !opt_out_attrs(net->attrs);
    };

    std::vector<IdString> erase_ffs;
    int output_ff_count = 0;
    int input_ff_count = 0;

    // Pack the output flip-flops first.
    for (auto &[name, cell] : ctx->cells) {
        const bool can_pack_pad = is_gpio_pad(cell.get());
        if (!can_pack_pad)
            continue;

        const bool is_output_only =
                cell->ports.count(id_PAD) != 0 && cell->ports.count(id_OE) == 0 && cell->ports.count(id_IN0) == 0;

        if (!is_output_only)
            continue;

        NetInfo *pad_net = cell->getPort(id_PAD);
        const bool can_pack_output = can_pack_net(pad_net);
        if (!can_pack_output)
            continue;

        CellInfo *ff = pad_net->driver.cell;
        const bool has_incompatible_driver = !is_plain_ff(ff) || pad_net->driver.port != id_Q;
        if (has_incompatible_driver)
            continue;

        NetInfo *data_input = ff->getPort(id_D);
        NetInfo *clock_net = ff->getPort(id_CLK);
        const bool has_data_input = data_input != nullptr;
        if (!has_data_input)
            continue;

        cell->disconnectPort(id_PAD);
        ff->disconnectPort(id_D);
        ff->disconnectPort(id_Q);
        ff->disconnectPort(id_CLK);

        cell->connectPort(id_PAD, data_input);
        cell->params[id_OUT_FF] = Property(1);
        output_ff_clocks[cell->name] = clock_net;
        clock_iob_ff(cell.get(), clock_net);

        erase_ffs.push_back(ff->name);
        output_ff_count++;
    }

    for (IdString ff_name : erase_ffs) {
        ctx->cells.erase(ff_name);
    }

    erase_ffs.clear();

    // Pack the input flip-flops on pads that only serve as inputs.
    for (auto &[name, cell] : ctx->cells) {
        const bool can_pack_pad = is_gpio_pad(cell.get());
        if (!can_pack_pad)
            continue;

        const bool is_input_only =
                cell->ports.count(id_IN0) != 0 && cell->ports.count(id_PAD) == 0 && cell->ports.count(id_OE) == 0;

        if (!is_input_only)
            continue;

        NetInfo *in_net = cell->getPort(id_IN0);
        const bool can_pack_input = can_pack_net(in_net);
        if (!can_pack_input)
            continue;

        const PortRef &user = *in_net->users.begin();
        CellInfo *ff = user.cell;
        const bool has_incompatible_user = user.port != id_D || !is_plain_ff(ff);
        if (has_incompatible_user)
            continue;

        NetInfo *data_output = ff->getPort(id_Q);
        NetInfo *clock_net = ff->getPort(id_CLK);
        const bool should_skip_output = data_output == nullptr || opt_out_attrs(data_output->attrs);

        if (should_skip_output)
            continue;

        cell->disconnectPort(id_IN0);
        ff->disconnectPort(id_D);
        ff->disconnectPort(id_Q);
        ff->disconnectPort(id_CLK);

        cell->connectPort(id_IN0, data_output);
        cell->params[id_IN_FF] = Property(1);
        input_ff_clocks[cell->name] = clock_net;
        clock_iob_ff(cell.get(), clock_net);

        erase_ffs.push_back(ff->name);
        input_ff_count++;
    }

    for (IdString ff_name : erase_ffs) {
        ctx->cells.erase(ff_name);
    }

    const bool has_io_ffs = output_ff_count != 0 || input_ff_count != 0;
    if (has_io_ffs)
        log_info("slg47910: packed %d output and %d input IOB flip-flop(s)\n", output_ff_count, input_ff_count);
}

} // namespace slg47910

NEXTPNR_NAMESPACE_END
