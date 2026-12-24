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

// Connect the SLG47910 chip database to nextpnr and apply device-specific timing,
// placement and routing rules.

#include <algorithm>

#include "log.h"
#include "placer_heap.h"
#include "router2.h"
#include "timing.h"
#include "util.h"

#define GEN_INIT_CONSTIDS
#include "slg47910.h"

NEXTPNR_NAMESPACE_BEGIN

namespace slg47910 {

po::options_description SlgImpl::getUArchOptions()
{
    po::options_description options("SLG47910 specific options");

    options.add_options()("pins", po::value<std::string>(),
                          "pin file (PCF): `set_io [-nowarn] [-pullup no|yes|1x|2x] [-pullup_resistor 1x|2x] "
                          "[-drive 1x|2x] [-open_drain|-push_pull] <port> GPIO<n>|RBB_<row>_<col>|W0|W1|N0|N1|"
                          "OSC_CTRL_EN|<PLL control>|PLL_LOCK|OSC_READY|<BRAM pin>`, `set_frequency <net> <MHz>`");

    options.add_options()("speed", po::value<std::string>(),
                          "timing corner (defaults to the first speed grade in the chip database)");

    options.add_options()("placement", po::value<std::string>(), "where to write the placement, as JSON");

    options.add_options()("routing", po::value<std::string>(), "where to write the routing, as JSON");

    return options;
}

void SlgImpl::init_database(Arch *arch)
{
    init_uarch_constids(arch);
    arch->load_chipdb("slg47910/chipdb-slg47910.bin");

    // The generator puts the default speed grade first.
    const bool has_speed_override = arch->args.options.count("speed") != 0;
    std::string speed = has_speed_override ? arch->args.options.at("speed").as<std::string>()
                                           : IdString(arch->chip_info->speed_grades[0].name).str(arch);

    arch->set_speed_grade(speed);
}

void SlgImpl::init(Context *ctx)
{
    helpers.init(ctx);
    HimbaechelAPI::init(ctx);

    memory_lut_timing = ctx->get_cell_timing_idx(id_SLG_LUT_M);
    memory_lower_lut_timing = ctx->get_cell_timing_idx(id_SLG_LUTL_M);
    flipflop_timing = ctx->get_cell_timing_idx(id_SLG_FF);

    // Follow the last carry pip of each site to find the next site in the column.
    for (BelId bel : ctx->getBels()) {
        const bool is_memory_bel = ctx->getBelType(bel) == id_SLG_RAM;
        if (is_memory_bel)
            memory_sites.push_back(ctx->getBelLocation(bel));

        const bool is_last_carry =
                ctx->getBelType(bel) == id_SLG_CARRY && ctx->getBelLocation(bel).z == CARRY_Z + SLICES_PER_SITE - 1;

        if (!is_last_carry)
            continue;

        Loc location = ctx->getBelLocation(bel);
        const WireId carry_output = ctx->getBelPinWire(bel, id_CO);

        for (PipId pip : ctx->getPipsDownhill(carry_output)) {
            const bool is_carry_link = IdString(chip_pip_info(ctx->chip_info, pip).type) == id_CARRY;
            if (!is_carry_link)
                continue;
            Loc upper_site = ctx->getPipLocation(pip);
            site_above[{location.x, location.y}] = {upper_site.x, upper_site.y};
        }
    }

    std::set<std::pair<int, int>> upper_sites;

    for (auto &[lower_site, upper_site] : site_above) {
        upper_sites.insert(upper_site);
    }

    for (auto &[lower_site, upper_site] : site_above) {
        const bool is_column_base = upper_sites.count(lower_site) == 0;
        if (is_column_base)
            column_base = lower_site;
    }
}

// Place all cell types together so each long carry chain can claim a column before it fills up.
void SlgImpl::configurePlacerHeap(PlacerHeapCfg &cfg)
{
    cfg.placeAllAtOnce = true;
    cfg.chainRipup = true;
}

// Allow the router to cross the entire chip because site pins can be far from their BELs.
BoundingBox SlgImpl::getRouteBoundingBox(WireId src, WireId dst) const
{
    return BoundingBox(0, 0, ctx->getGridDimX() - 1, ctx->getGridDimY() - 1);
}

bool SlgImpl::getClusterPlacement(ClusterId cluster, BelId root_bel,
                                  std::vector<std::pair<CellInfo *, BelId>> &placement) const
{
    CellInfo *root = getClusterRootCell(cluster);

    const bool is_movable_muxf7 = root->type == id_SLG_MUXF7 && !root->constr_abs_z;
    if (is_movable_muxf7) {

        // F7A takes slices A and B, F7C slices C and D.
        Loc location = ctx->getBelLocation(root_bel);
        const bool is_muxf7_bel = ctx->getBelType(root_bel) == id_SLG_MUXF7;
        if (!is_muxf7_bel)
            return false;

        placement.clear();
        placement.emplace_back(root, root_bel);

        for (CellInfo *lut : root->constr_children) {
            const int lut_z = 2 * (location.z - MUXF_Z) + lut->constr_z;
            const Loc lut_location(location.x, location.y, lut_z);
            const BelId lut_bel = ctx->getBelByLocation(lut_location);
            const bool is_invalid_placement = lut_bel == BelId() || !isValidBelForCellType(lut->type, lut_bel);
            if (is_invalid_placement)
                return false;
            placement.emplace_back(lut, lut_bel);
        }

        return true;
    }

    const bool is_carry_chain = root->type == id_SLG_CARRY;
    if (!is_carry_chain) {
        return HimbaechelAPI::getClusterPlacement(cluster, root_bel, placement);
    }

    Loc location = ctx->getBelLocation(root_bel);
    std::vector<Loc> column{location};

    const bool is_first_carry = ctx->getBelType(root_bel) == id_SLG_CARRY && location.z == CARRY_Z;

    if (!is_first_carry)
        return false;

    placement.clear();
    placement.emplace_back(root, root_bel);

    for (CellInfo *child : root->constr_children) {
        while (int(column.size()) <= child->constr_y) {
            auto next_site = site_above.find({column.back().x, column.back().y});
            const bool is_top_of_column = next_site == site_above.end();
            if (is_top_of_column)
                return false;
            column.push_back(Loc(next_site->second.first, next_site->second.second, 0));
        }

        Loc child_location = column.at(child->constr_y);
        child_location.z = child->constr_z;
        BelId bel = ctx->getBelByLocation(child_location);

        const bool is_invalid_placement = bel == BelId() || !isValidBelForCellType(child->type, bel);

        if (is_invalid_placement)
            return false;

        placement.emplace_back(child, bel);
    }

    return true;
}

// Walk constr_y sites from the placed root because carry sites are unevenly spaced.
// Start at the column base if the root is still unplaced.
Loc SlgImpl::getClusterOffset(const CellInfo *cell) const
{
    const CellInfo *root = getClusterRootCell(cell->cluster);

    const bool is_movable_muxf7 = root->type == id_SLG_MUXF7 && !root->constr_abs_z;
    if (is_movable_muxf7)
        return Loc(0, 0, 0);

    const bool is_carry_chain = root->type == id_SLG_CARRY;
    if (!is_carry_chain)
        return HimbaechelAPI::getClusterOffset(cell);

    std::pair<int, int> base_site = column_base;

    const bool is_root_placed = root->bel != BelId();
    if (is_root_placed) {
        base_site = {ctx->getBelLocation(root->bel).x, ctx->getBelLocation(root->bel).y};
    }

    std::pair<int, int> site = base_site;

    for (int k = 0; k < cell->constr_y && site_above.count(site) != 0; k++) {
        site = site_above.at(site);
    }

    return Loc(site.first - base_site.first, site.second - base_site.second, cell->constr_z);
}

// Use the slower LUT_M timing arcs for LUTs on memory sites.
// Ignore the feedback input on LUTs that implement latches.
bool SlgImpl::getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort, DelayQuad &delay) const
{
    const bool is_lut = cell->type.in(id_SLG_LUT, id_SLG_LUTL);
    if (is_lut) {
        const NetInfo *input = cell->getPort(fromPort);
        const bool is_latch_feedback = input && input == cell->getPort(toPort);
        if (is_latch_feedback)
            return false;

        const bool is_on_memory_site =
                cell->bel != BelId() && (chip_bel_info(ctx->chip_info, cell->bel).flags & BEL_FLAG_MEMORY) != 0;

        if (is_on_memory_site) {

            const bool is_upper_lut = cell->type == id_SLG_LUT;
            int timing = is_upper_lut ? memory_lut_timing : memory_lower_lut_timing;
            return ctx->lookup_cell_delay(timing, fromPort, toPort, delay);
        }
    }

    return HimbaechelAPI::getCellDelay(cell, fromPort, toPort, delay);
}

TimingPortClass SlgImpl::getPortTimingClass(const CellInfo *cell, IdString port, int &clockInfoCount) const
{
    auto bram_arc = bram_arcs.find({cell->name, port});
    const bool has_bram_timing = bram_arc != bram_arcs.end();
    if (has_bram_timing) {
        clockInfoCount = 1;
        const bool is_bram_output = bram_arc->second.is_output;
        return is_bram_output ? TMG_REGISTER_OUTPUT : TMG_REGISTER_INPUT;
    }

    const bool is_registered_io = is_iob_ff_port(cell, port);
    if (is_registered_io) {
        clockInfoCount = 1;
        const bool is_input_pad = port == id_IN0;
        return is_input_pad ? TMG_REGISTER_OUTPUT : TMG_REGISTER_INPUT;
    }

    const bool is_io_clock = cell->type == id_SLG_IOB && port.in(id_WCLK, id_RCLK, id_CLK);
    if (is_io_clock)
        return TMG_CLOCK_INPUT;

    const bool is_timing_clock = port == id_clk_timed && id_clk_timed != IdString();
    if (is_timing_clock)
        return TMG_CLOCK_INPUT;

    return HimbaechelAPI::getPortTimingClass(cell, port, clockInfoCount);
}

TimingClockingInfo SlgImpl::getPortClockingInfo(const CellInfo *cell, IdString port, int index) const
{
    TimingClockingInfo info = clocking_info(cell, port, index);
    const bool uses_inverted_clock = info.clock_port == id_CLK && cell->ports.count(id_clk_timed) != 0;

    if (uses_inverted_clock) {
        info.clock_port = id_clk_timed;
        const bool is_rising_edge = info.edge == RISING_EDGE;
        info.edge = is_rising_edge ? FALLING_EDGE : RISING_EDGE;
    }

    return info;
}

TimingClockingInfo SlgImpl::clocking_info(const CellInfo *cell, IdString port, int index) const
{
    const bool is_registered_io = is_iob_ff_port(cell, port);
    if (is_registered_io) {

        const bool is_input_pad = port == id_IN0;
        const auto *arcs = ctx->lookup_cell_seq_timings(flipflop_timing, is_input_pad ? id_Q : id_D);
        NPNR_ASSERT(arcs != nullptr && arcs->ssize() > 0);
        const auto &arc = (*arcs)[0];

        TimingClockingInfo info;
        info.clock_port = id_CLK;
        info.edge = RISING_EDGE;
        info.setup = DelayPair(arc.setup.fast_min, arc.setup.slow_max);
        info.hold = DelayPair(arc.hold.fast_min, arc.hold.slow_max);
        info.clockToQ = DelayQuad(arc.clk_q.fast_min, arc.clk_q.slow_max);

        return info;
    }

    auto bram_arc = bram_arcs.find({cell->name, port});
    const bool has_bram_timing = bram_arc != bram_arcs.end();
    if (!has_bram_timing)
        return HimbaechelAPI::getPortClockingInfo(cell, port, index);

    TimingClockingInfo info;
    info.clock_port = bram_arc->second.clock;
    info.edge = bram_arc->second.edge;

    const bool is_bram_output = bram_arc->second.is_output;
    if (is_bram_output)
        info.clockToQ = DelayQuad(bram_arc->second.delay);
    else
        info.setup = DelayPair(bram_arc->second.delay);

    info.hold = DelayPair(0);

    return info;
}

bool SlgImpl::isBelLocationValid(BelId bel, bool explain_invalid) const
{
    // Even an empty BEL needs a check.
    // Moving one FF can force the other to use I5.
    const bool needs_site_check = ctx->getBelType(bel).in(id_SLG_LUT, id_SLG_LUTL, id_SLG_FF, id_SLG_CARRY,
                                                          id_SLG_MUXF7, id_SLG_MUXF8, id_SLG_RAM);

    if (!needs_site_check)
        return true;

    Loc location = ctx->getBelLocation(bel);
    auto fail = [&](const char *why) {
        if (explain_invalid)
            log_warning("slg47910: (%d,%d): %s\n", location.x, location.y, why);
        return false;
    };

    BelId ram_bel = ctx->getBelByLocation(Loc(location.x, location.y, RAM_Z));
    auto site_has_logic = [&](Loc site) {
        for (int k = 0; k < int(std::size(MUXF_SLICE)); k++) {
            const bool is_mux_occupied = bound_at(site, MUXF_Z + k) != nullptr;
            if (is_mux_occupied)
                return true;
        }

        for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
            const bool is_slice_occupied = bound_at(site, slice_index) || bound_at(site, FF_Z + slice_index) ||
                                           bound_at(site, OFF_Z + slice_index) ||
                                           bound_at(site, CARRY_Z + slice_index) ||
                                           bound_at(site, LUTL_Z + slice_index);

            if (is_slice_occupied)
                return true;
        }

        return false;
    };

    const bool is_memory_site = ram_bel != BelId();
    const bool has_ram = is_memory_site && ctx->getBoundBelCell(ram_bel);
    if (has_ram)
        return !site_has_logic(location) || fail("distributed RAM owns its memory site exclusively");

    // Unplaced SLG_RAM cells still need free memory sites.
    const bool uses_memory_site_for_logic = ram_count > 0 && is_memory_site && site_has_logic(location);

    if (uses_memory_site_for_logic) {
        int logic_site_count = 0;

        for (Loc memory_location : memory_sites) {
            const bool is_used_by_logic =
                    bound_at(memory_location, RAM_Z) == nullptr && site_has_logic(memory_location);

            if (is_used_by_logic)
                logic_site_count++;
        }

        const bool needs_reserved_site = logic_site_count > int(memory_sites.size()) - ram_count;
        if (needs_reserved_site) {
            return fail("memory site reserved for distributed RAM");
        }
    }

    std::set<const NetInfo *> i5_nets;
    std::vector<const CellInfo *> ffs;
    int occupied_slices = 0;
    bool has_regular_logic = false;
    const CellInfo *slice_mux[SLICES_PER_SITE] = {};

    for (int k = 0; k < int(std::size(MUXF_SLICE)); k++) {
        slice_mux[MUXF_SLICE[k]] = bound_at(location, MUXF_Z + k);
    }

    for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
        const CellInfo *lut = bound_at(location, slice_index);
        const CellInfo *primary_ff = bound_at(location, FF_Z + slice_index);
        const CellInfo *second_ff = bound_at(location, OFF_Z + slice_index);
        const CellInfo *carry = bound_at(location, CARRY_Z + slice_index);
        const CellInfo *mux = slice_mux[slice_index];
        const CellInfo *lower_lut = bound_at(location, LUTL_Z + slice_index);

        // Check for logic outside carry and MUXF8 clusters before applying the slice limit.
        for (const CellInfo *cell : {lut, primary_ff, second_ff, carry}) {
            has_regular_logic |= cell && (cell->cluster == ClusterId() ||
                                          !getClusterRootCell(cell->cluster)->type.in(id_SLG_CARRY, id_SLG_MUXF8));
        }

        occupied_slices += lut || primary_ff || second_ff;

        // The slice's XI input carries a mux select, carry G or FF data.
        // Both FFs can use XI only if they share the same data net.
        const bool uses_xi_for_data = (primary_ff && primary_ff->cluster == ClusterId());
        const NetInfo *primary_ff_data = uses_xi_for_data ? primary_ff->getPort(id_D) : nullptr;
        const bool has_second_ff = second_ff != nullptr;
        const NetInfo *second_ff_data = has_second_ff ? second_ff->getPort(id_D) : nullptr;
        const bool uses_primary_ff_output = primary_ff && second_ff_data == primary_ff->getPort(id_Q);
        const NetInfo *lower_lut_output = lower_lut ? lower_lut->getPort(id_O) : nullptr;
        const bool uses_lower_lut_output = lower_lut_output != nullptr && second_ff_data == lower_lut_output;

        if (uses_primary_ff_output || uses_lower_lut_output)
            second_ff_data = nullptr;

        int xi_users = int(carry != nullptr) + int(mux != nullptr) + int(primary_ff_data || second_ff_data);

        const bool has_distinct_ff_inputs = primary_ff_data && second_ff_data && primary_ff_data != second_ff_data;

        const bool has_xi_conflict = xi_users > 1 || has_distinct_ff_inputs;
        if (has_xi_conflict)
            return fail("two cells want one slice's XI");

        // Only one signal can leave through xMUX per slice.
        // A lower LUT that drives only this slice's second FF uses MUX_OXQ internally, not xMUX.
        const bool lower_lut_drives_only_second_ff = uses_lower_lut_output && lower_lut_output->users.entries() == 1;
        const bool lower_lut_uses_xmux = lower_lut != nullptr && !lower_lut_drives_only_second_ff;
        int xmux_users =
                int(second_ff != nullptr) + int(carry != nullptr) + int(mux != nullptr) + int(lower_lut_uses_xmux);

        const bool has_xmux_conflict = xmux_users > 1;
        if (has_xmux_conflict)
            return fail("two cells want one slice's xMUX pin");

        i5_nets.insert(primary_ff_data);
        i5_nets.insert(second_ff_data);

        const bool has_carry = carry != nullptr;
        if (has_carry)
            i5_nets.insert(carry->getPort(id_DI));

        const bool has_wide_mux = mux != nullptr;
        if (has_wide_mux)
            i5_nets.insert(mux->getPort(id_S));

        const bool has_upper_lut = lut != nullptr;
        if (has_upper_lut)
            i5_nets.insert(lut->getPort(id_I5));

        for (const CellInfo *flipflop : {primary_ff, second_ff}) {
            const bool has_flipflop = flipflop != nullptr;
            if (!has_flipflop)
                continue;

            ffs.push_back(flipflop);
            i5_nets.insert(flipflop->getPort(id_CE));
            i5_nets.insert(flipflop->getPort(id_R));
        }
    }

    // Carry chains can fill a site regardless of the normal slice limit.
    const bool exceeds_slice_limit = has_regular_logic && occupied_slices > slice_limit;
    if (exceeds_slice_limit)
        return fail("more slices in use than the design needs");

    // Count the distinct nets that share the four I5 pins for LUT I5, XI, enable and set/reset.
    i5_nets.erase(nullptr);
    const bool exceeds_i5_limit = i5_nets.size() > I5_PINS_PER_SITE;
    if (exceeds_i5_limit)
        return fail("more than four nets on the I5 pins");

    // Check that all eight FFs share the clock, enable, set/reset and reset mode.
    for (const CellInfo *flipflop : ffs) {
        const bool has_clock_conflict = flipflop->getPort(id_CLK) != ffs.front()->getPort(id_CLK);
        if (has_clock_conflict)
            return fail("two clocks");

        const bool has_enable_conflict = flipflop->getPort(id_CE) != ffs.front()->getPort(id_CE);
        if (has_enable_conflict)
            return fail("two enables");

        const bool has_reset_conflict = flipflop->getPort(id_R) != ffs.front()->getPort(id_R);
        if (has_reset_conflict)
            return fail("two set/resets");

        const bool has_reset_mode_conflict =
                flipflop->getPort(id_R) && has_async_reset(flipflop) != has_async_reset(ffs.front());

        if (has_reset_mode_conflict)
            return fail("a synchronous and an asynchronous set/reset");
    }

    return true;
}

// Reject routes that pass through pads or use REST pips reserved for output enables.
bool SlgImpl::checkPipAvailForNet(PipId pip, const NetInfo *net) const
{
    const IdString pip_type(chip_pip_info(ctx->chip_info, pip).type);
    const bool is_reserved = reserved_pip_types.count(pip_type) != 0;
    if (is_reserved)
        return false;

    WireId dst = ctx->getPipDstWire(pip);
    const bool ends_at_pad = ctx->getWireType(dst) == id_PAD;
    if (!ends_at_pad)
        return true;

    const bool has_net = net != nullptr;
    if (!has_net)
        return false;

    for (auto &user : net->users) {
        for (WireId sink_wire : ctx->getNetinfoSinkWires(net, user)) {
            const bool is_sink_wire = sink_wire == dst;
            if (is_sink_wire)
                return true;
        }
    }

    return false;
}

void SlgImpl::configureRouter2(Router2Cfg &cfg)
{
    // Allow detours beyond the net's bounding box for pads at the edge of the chip.
    if (!ctx->settings.count(ctx->id("router2/bbMargin/x")))
        cfg.bb_margin_x = 8;
    if (!ctx->settings.count(ctx->id("router2/bbMargin/y")))
        cfg.bb_margin_y = 8;
}

void SlgImpl::preRoute()
{
    // Coordinates of active output pads whose REST pips need protection.
    std::set<std::pair<int, int>> output_pads;
    for (auto &[name, cell] : ctx->cells) {
        const bool should_skip_cell = cell->type != id_SLG_IOB || cell->bel == BelId();
        if (should_skip_cell)
            continue;

        const bool drives_pad = cell->ports.count(id_PAD) != 0 && cell->ports.at(id_PAD).type == PORT_IN;

        if (!drives_pad)
            continue;

        Loc location = ctx->getBelLocation(cell->bel);
        output_pads.insert({location.x, location.y});
    }

    pool<IdString> seen_types;
    for (PipId pip : ctx->getPips()) {

        IdString pip_type(chip_pip_info(ctx->chip_info, pip).type);
        const bool is_first_visit = seen_types.insert(pip_type).second;
        if (!is_first_visit)
            continue;

        std::string pip_name = pip_type.str(ctx);
        const bool is_rest_pip = pip_name.compare(0, 5, "REST:") == 0;
        if (!is_rest_pip)
            continue;

        for (size_t i = 5; i < pip_name.size();) {
            size_t column_separator = pip_name.find(',', i);
            size_t coordinate_end = std::min(pip_name.find(';', i), pip_name.size());
            int x = std::stoi(pip_name.substr(i, column_separator - i));
            int y = std::stoi(pip_name.substr(column_separator + 1, coordinate_end - column_separator - 1));

            const bool is_active_output = output_pads.count({x, y}) != 0;
            if (is_active_output)
                reserved_pip_types.insert(pip_type);
            i = coordinate_end + 1;
        }
    }
}

// Report Fmax at each remaining timing corner using the same placement and routes.
void SlgImpl::time_other_corners()
{
    const SpeedGradePOD *active_grade = ctx->speed_grade;
    log_info("slg47910: placed and routed at corner %s\n", IdString(active_grade->name).c_str(ctx));

    for (const auto &grade : ctx->chip_info->speed_grades) {
        const bool is_compatible = grade.cell_types.ssize() == active_grade->cell_types.ssize();
        const bool should_skip_corner = &grade == active_grade || !is_compatible;
        if (should_skip_corner)
            continue;

        ctx->speed_grade = &grade;
        TimingAnalyser timing_analyser(ctx);
        timing_analyser.setup_only = false;
        timing_analyser.with_clock_skew = true;
        timing_analyser.setup(false, false, true);

        for (auto &[clock, fmax] : timing_analyser.get_timing_result().clock_fmax) {
            log_info("slg47910: at corner %s: Max frequency for clock '%s': %.2f MHz\n",
                     IdString(grade.name).c_str(ctx), clock.c_str(ctx), fmax.achieved);
        }
    }

    ctx->speed_grade = active_grade;
}

struct SlgArch : HimbaechelArch
{
    SlgArch() : HimbaechelArch("slg47910") {};
    bool match_device(const std::string &device) override { return device == "slg47910" || device == "SLG47910"; }
    std::unique_ptr<HimbaechelAPI> create(const std::string &device) override { return std::make_unique<SlgImpl>(); }
} slgArch;

} // namespace slg47910

NEXTPNR_NAMESPACE_END
