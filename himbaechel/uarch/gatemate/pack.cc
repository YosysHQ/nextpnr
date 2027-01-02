/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2024  The Project Peppercorn Authors.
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

#include "pack.h"
#include "design_utils.h"
#include "gatemate_util.h"

#define HIMBAECHEL_CONSTIDS "uarch/gatemate/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

void GateMatePacker::flush_cells()
{
    for (auto pcell : packed_cells) {
        for (auto &port : ctx->cells[pcell]->ports) {
            ctx->cells[pcell]->disconnectPort(port.first);
        }
        if (ctx->cells[pcell]->bel != BelId())
            ctx->unbindBel(ctx->cells[pcell]->bel);
        ctx->cells.erase(pcell);
    }
    packed_cells.clear();
}

void GateMatePacker::disconnect_if_gnd(CellInfo *cell, IdString input)
{
    if (cell->getPort(input) == net_PACKER_GND)
        cell->disconnectPort(input);
}

void GateMatePacker::pack_misc()
{
    log_info("Packing misc..\n");
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (!ci.type.in(id_CC_USR_RSTN))
            continue;
        ci.type = id_USR_RSTN;
        ci.cluster = ci.name;
        Loc fixed_loc = uarch->locations[std::make_pair(id_USR_RSTN, uarch->preferred_die)];
        ctx->bindBel(ctx->getBelByLocation(fixed_loc), &ci, PlaceStrength::STRENGTH_FIXED);

        move_ram_i_fixed(&ci, id_USR_RSTN, fixed_loc);
    }
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (!ci.type.in(id_CC_CFG_CTRL))
            continue;
        ci.type = id_CFG_CTRL;
        ci.cluster = ci.name;
        Loc fixed_loc = uarch->locations[std::make_pair(id_CFG_CTRL, uarch->preferred_die)];
        ctx->bindBel(ctx->getBelByLocation(fixed_loc), &ci, PlaceStrength::STRENGTH_FIXED);

        move_ram_o_fixed(&ci, id_CLK, fixed_loc);
        move_ram_o_fixed(&ci, id_EN, fixed_loc);
        move_ram_o_fixed(&ci, id_VALID, fixed_loc);
        move_ram_o_fixed(&ci, id_RECFG, fixed_loc);
        for (int i = 0; i < 8; i++)
            move_ram_o_fixed(&ci, ctx->idf("DATA[%d]", i), fixed_loc);
    }
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (!ci.type.in(id_CC_ODDR, id_CC_IDDR))
            continue;
        log_error("Cell '%s' of type %s is not connected to GPIO pin.\n", ci.name.c_str(ctx), ci.type.c_str(ctx));
    }
}

void GateMatePacker::disconnect_not_used()
{
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        for (auto &p : ci.ports) {
            if (p.second.type == PortType::PORT_OUT) {
                NetInfo *net = ci.getPort(p.first);
                if (net && net->users.entries() == 0) {
                    ci.disconnectPort(p.first);
                }
            }
        }
    }
}

void GateMatePacker::copy_constraint(const NetInfo *in_net, NetInfo *out_net)
{
    if (!in_net || !out_net)
        return;
    if (ctx->debug)
        log_info("Copy clock period constraint on net '%s' from net '%s'\n", out_net->name.c_str(ctx),
                 in_net->name.c_str(ctx));
    if (out_net->clkconstr.get() != nullptr)
        log_warning("Found multiple clock constraints on net '%s'\n", out_net->name.c_str(ctx));
    if (in_net->clkconstr) {
        out_net->clkconstr = std::unique_ptr<ClockConstraint>(new ClockConstraint());
        out_net->clkconstr->low = in_net->clkconstr->low;
        out_net->clkconstr->high = in_net->clkconstr->high;
        out_net->clkconstr->period = in_net->clkconstr->period;
    }
}

void GateMatePacker::move_connections(NetInfo *from_net, NetInfo *to_net)
{
    for (const auto &usr : from_net->users) {
        IdString port = usr.port;
        usr.cell->disconnectPort(port);
        usr.cell->connectPort(port, to_net);
    }
}

void GateMatePacker::count_cell(CellInfo &ci)
{
    packed_cells.insert(ci.name);
    count_per_type[ci.type]++;
    count++;
}

inline int lut2_apply_constant_inputs(int init, int d0_const, int d1_const)
{
    int b0 = (init >> 0) & 1;
    int b1 = (init >> 1) & 1;
    int b2 = (init >> 2) & 1;
    int b3 = (init >> 3) & 1;

    int out[4];

    for (int i = 0; i < 4; i++) {
        int D1 = (i >> 1) & 1;
        int D0 = (i >> 0) & 1;

        // Apply constants if present
        if (d0_const != -1)
            D0 = d0_const;
        if (d1_const != -1)
            D1 = d1_const;

        int src = (D1 << 1) | D0;
        out[i] = (src == 0) ? b0 : (src == 1) ? b1 : (src == 2) ? b2 : b3;
    }

    return (out[3] << 3) | (out[2] << 2) | (out[1] << 1) | out[0];
}

void GateMatePacker::optimize_lut2(CellInfo &ci, IdString i0, IdString i1, IdString init)
{
    auto lut2_same_inputs = [&](int lut) -> int {
        int b0 = lut & 1;        // bit 0
        int b3 = (lut >> 3) & 1; // bit 3

        return (b3 << 3) | (b3 << 2) | (b0 << 1) | b0;
    };

    uint8_t val = int_or_default(ci.params, init, 0);
    int d0_const = -1;
    int d1_const = -1;
    if (ci.getPort(i0) && ci.getPort(i0) == net_PACKER_GND) {
        d0_const = 0;
        ci.disconnectPort(i0);
    }
    if (ci.getPort(i0) && ci.getPort(i0) == net_PACKER_VCC) {
        d0_const = 1;
        ci.disconnectPort(i0);
    }
    if (ci.getPort(i1) && ci.getPort(i1) == net_PACKER_GND) {
        d1_const = 0;
        ci.disconnectPort(i1);
    }
    if (ci.getPort(i1) && ci.getPort(i1) == net_PACKER_VCC) {
        d1_const = 1;
        ci.disconnectPort(i1);
    }

    val = lut2_apply_constant_inputs(val, d0_const, d1_const);

    if (ci.getPort(i0) == ci.getPort(i1)) {
        val = lut2_same_inputs(val);
        ci.params[init] = Property(val, 4);
        ci.disconnectPort(i1);
    }
}

void GateMatePacker::optimize_lut()
{
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (ci.type == id_CC_LUT2) {
            optimize_lut2(ci, id_I0, id_I1, id_INIT);
        } else if (ci.type == id_CC_L2T4) {
            optimize_lut2(ci, id_I0, id_I1, id_INIT_L00);
            optimize_lut2(ci, id_I2, id_I3, id_INIT_L01);
        } else if (ci.type == id_CC_L2T5) {
            optimize_lut2(ci, id_I0, id_I1, id_INIT_L02);
            optimize_lut2(ci, id_I2, id_I3, id_INIT_L03);
        }
        if (!ci.type.in(id_CC_LUT1, id_CC_LUT2))
            continue;
        if (ci.attrs.count(ctx->id("keep")))
            continue;
        NetInfo *o_net = ci.getPort(id_O);
        if (!o_net) {
            count_cell(ci);
            continue;
        }

        uint8_t val = int_or_default(ci.params, id_INIT, 0);
        if (ci.type == id_CC_LUT1)
            val = val << 2 | val;
        switch (val) {
        case LUT_ZERO: // constant 0
            move_connections(o_net, net_PACKER_GND);
            count_cell(ci);
            break;
        case LUT_D0: // propagate
            move_connections(o_net, ci.getPort(id_I0));
            count_cell(ci);
            break;
        case LUT_D1: // propagate
            move_connections(o_net, ci.getPort(id_I1));
            count_cell(ci);
            break;
        case LUT_ONE: // constant 1
            move_connections(o_net, net_PACKER_VCC);
            count_cell(ci);
            break;
        default:
            break;
        }
    }
    flush_cells();
}

void GateMatePacker::optimize_mx()
{
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (!ci.type.in(id_CC_MX2, id_CC_MX4))
            continue;
        if (ci.attrs.count(ctx->id("keep")))
            continue;
        NetInfo *y_net = ci.getPort(id_Y);
        if (!y_net) {
            count_cell(ci);
            continue;
        }
        if (ci.type == id_CC_MX2) {
            if (ci.getPort(id_S0) == net_PACKER_GND) {
                move_connections(y_net, ci.getPort(id_D0));
                count_cell(ci);
                continue;
            } else if (ci.getPort(id_S0) == net_PACKER_VCC) {
                move_connections(y_net, ci.getPort(id_D1));
                count_cell(ci);
                continue;
            }
        } else {
            if ((ci.getPort(id_S1) == net_PACKER_GND) && (ci.getPort(id_S0) == net_PACKER_GND)) {
                move_connections(y_net, ci.getPort(id_D0));
                count_cell(ci);
                continue;
            } else if ((ci.getPort(id_S1) == net_PACKER_GND) && (ci.getPort(id_S0) == net_PACKER_VCC)) {
                move_connections(y_net, ci.getPort(id_D1));
                count_cell(ci);
                continue;
            } else if ((ci.getPort(id_S1) == net_PACKER_VCC) && (ci.getPort(id_S0) == net_PACKER_GND)) {
                move_connections(y_net, ci.getPort(id_D2));
                count_cell(ci);
                continue;
            } else if ((ci.getPort(id_S1) == net_PACKER_VCC) && (ci.getPort(id_S0) == net_PACKER_VCC)) {
                move_connections(y_net, ci.getPort(id_D3));
                count_cell(ci);
                continue;
            }
        }
    }
    flush_cells();
}

void GateMatePacker::optimize_ff()
{
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (!ci.type.in(id_CC_DFF, id_CC_DLT))
            continue;
        if (ci.attrs.count(ctx->id("keep")))
            continue;

        NetInfo *q_net = ci.getPort(id_Q);
        if (!q_net) {
            count_cell(ci);
            continue;
        }

        int cpe_clk = int_or_default(ci.params, id_C_CPE_CLK, 0);
        int cpe_en = int_or_default(ci.params, id_C_CPE_EN, 0);
        int cpe_res = int_or_default(ci.params, id_C_CPE_RES, 0);
        int cpe_set = int_or_default(ci.params, id_C_CPE_SET, 0);
        int ff_init = int_or_default(ci.params, id_FF_INIT, 0);
        bool ff_has_init = (ff_init >> 1) & 1;
        bool ff_init_value = ff_init & 1;

        if (cpe_res == 0) { // RES is always ON
            move_connections(q_net, net_PACKER_GND);
            count_cell(ci);
            continue;
        }
        if (cpe_set == 0) { // SET is always ON
            move_connections(q_net, net_PACKER_VCC);
            count_cell(ci);
            continue;
        }

        if (ci.type == id_CC_DFF) {
            if ((cpe_en == 0 || cpe_clk == 0) && ci.getPort(id_SR) == nullptr) {
                // Only when there is no SR signal
                // EN always OFF (never loads) or CLK never triggers
                move_connections(q_net,
                                 ff_has_init ? (ff_init_value ? net_PACKER_VCC : net_PACKER_GND) : net_PACKER_GND);
                count_cell(ci);
                continue;
            }
        } else {
            if (cpe_clk == 3 && ci.getPort(id_SR) == nullptr && cpe_res == 3 && cpe_set == 3) {
                // Clamp G if there is no set or reset
                move_connections(q_net, ci.getPort(id_D));
                count_cell(ci);
                continue;
            }
        }
    }
    flush_cells();
}

void GateMatePacker::cleanup()
{
    log_info("Running cleanups..\n");
    dff_update_params();
    int i = 1;
    do {
        count = 0;
        disconnect_not_used();
        optimize_lut();
        optimize_mx();
        optimize_ff();
        for (auto c : count_per_type)
            log_info("    %6d %s cells removed (iteration %d)\n", c.second, c.first.c_str(ctx), i);
        count_per_type.clear();
        i++;
    } while (count != 0);
}

void GateMatePacker::rename_param(CellInfo *cell, IdString name, IdString new_name, int width)
{
    if (cell->params.count(name)) {
        cell->params[new_name] = Property(int_or_default(cell->params, name, 0), width);
        cell->unsetParam(name);
    }
}

void GateMatePacker::repack_cpe()
{
    log_info("Repacking CPEs..\n");
    for (auto &cell : ctx->cells) {
        if (cell.second->type.in(id_CPE_L2T4)) {
            Loc l = ctx->getBelLocation(cell.second->bel);
            if (l.z == CPE_LT_L_Z) {
                if (!cell.second->params.count(id_INIT_L20))
                    cell.second->params[id_INIT_L20] = Property(LUT_D1, 4);
            }
            cell.second->params[id_L2T4_UPPER] = Property((l.z == CPE_LT_U_Z) ? 1 : 0, 1);
        } else if (cell.second->type.in(id_CPE_LT_L)) {
            BelId bel = cell.second->bel;
            PlaceStrength strength = cell.second->belStrength;
            uint8_t func = int_or_default(cell.second->params, id_C_FUNCTION, 0);
            Loc loc = ctx->getBelLocation(bel);
            loc.z = CPE_LT_FULL_Z;
            ctx->unbindBel(bel);
            ctx->bindBel(ctx->getBelByLocation(loc), cell.second.get(), strength);
            cell.second->renamePort(id_D0_00, id_D0_02);
            cell.second->renamePort(id_D1_00, id_D1_02);
            cell.second->renamePort(id_D0_01, id_D0_03);
            cell.second->renamePort(id_D1_01, id_D1_03);
            cell.second->renamePort(id_D0_10, id_D0_11);
            cell.second->renamePort(id_D1_10, id_D1_11);

            cell.second->renamePort(id_IN1, id_IN5);
            cell.second->renamePort(id_IN2, id_IN6);
            cell.second->renamePort(id_IN3, id_IN7);
            cell.second->renamePort(id_IN4, id_IN8);
            cell.second->renamePort(id_OUT, id_OUT1);
            cell.second->renamePort(id_CPOUT, id_CPOUT1);
            if (!cell.second->params.count(id_INIT_L20))
                cell.second->params[id_INIT_L20] = Property(LUT_D1, 4);
            rename_param(cell.second.get(), id_INIT_L00, id_INIT_L02, 4);
            rename_param(cell.second.get(), id_INIT_L01, id_INIT_L03, 4);
            rename_param(cell.second.get(), id_INIT_L10, id_INIT_L11, 4);

            switch (func) {
            case C_ADDF:
                cell.second->type = id_CPE_ADDF;
                break;
            case C_ADDF2:
                cell.second->type = id_CPE_ADDF2;
                break;
            case C_MULT:
                cell.second->type = id_CPE_MULT;
                break;
            case C_MX4:
                cell.second->type = id_CPE_MX4;
                break;
            case C_EN_CIN:
                log_error("EN_CIN should be using L2T4.\n");
                break;
            case C_CONCAT:
                cell.second->type = id_CPE_CONCAT;
                break;
            case C_ADDCIN:
                log_error("ADDCIN should be using L2T4.\n");
                break;
            default:
                break;
            }

            loc.z = CPE_LT_U_Z;
            CellInfo *upper = ctx->getBoundBelCell(ctx->getBelByLocation(loc));
            if (upper->params.count(id_INIT_L00))
                cell.second->params[id_INIT_L00] = Property(int_or_default(upper->params, id_INIT_L00, 0), 4);
            if (upper->params.count(id_INIT_L01))
                cell.second->params[id_INIT_L01] = Property(int_or_default(upper->params, id_INIT_L01, 0), 4);
            if (upper->params.count(id_INIT_L10))
                cell.second->params[id_INIT_L10] = Property(int_or_default(upper->params, id_INIT_L10, 0), 4);
            if (upper->params.count(id_C_I1))
                cell.second->params[id_C_I1] = Property(int_or_default(upper->params, id_C_I1, 0), 1);
            if (upper->params.count(id_C_I2))
                cell.second->params[id_C_I2] = Property(int_or_default(upper->params, id_C_I2, 0), 1);

            upper->movePortTo(id_D0_00, cell.second.get(), id_D0_00);
            upper->movePortTo(id_D1_00, cell.second.get(), id_D1_00);
            upper->movePortTo(id_D0_01, cell.second.get(), id_D0_01);
            upper->movePortTo(id_D1_01, cell.second.get(), id_D1_01);
            upper->movePortTo(id_D0_10, cell.second.get(), id_D0_10);
            upper->movePortTo(id_D1_10, cell.second.get(), id_D1_10);

            upper->movePortTo(id_IN1, cell.second.get(), id_IN1);
            upper->movePortTo(id_IN2, cell.second.get(), id_IN2);
            upper->movePortTo(id_IN3, cell.second.get(), id_IN3);
            upper->movePortTo(id_IN4, cell.second.get(), id_IN4);
            upper->movePortTo(id_OUT, cell.second.get(), id_OUT2);
            upper->movePortTo(id_CPOUT, cell.second.get(), id_CPOUT2);

        }
        // Mark for deletion
        else if (cell.second->type.in(id_CPE_LT_U, id_CPE_DUMMY)) {
            packed_cells.insert(cell.second->name);
        }
    }
    flush_cells();
}

void GateMatePacker::remove_double_constrained()
{
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (!ci.attrs.count(ctx->id("BEL")))
            continue;
        if (ci.cluster != ClusterId()) {
            log_warning("Removing BEL attribute for cell '%s'.\n", ci.name.c_str(ctx));
            ci.unsetAttr(ctx->id("BEL"));
        }
    }
}

void GateMatePacker::recursiveAddToRegion(CellInfo *root, IdString die)
{
    if (root->region && root->region->name != die)
        log_error("Trying to assign cell '%s' to multiple regions.\n", root->name.c_str(ctx));
    ctx->constrainCellToRegion(root->name, die);
    for (auto cell : root->constr_children) {
        if (cell->region && cell->region->name != die)
            log_error("Trying to assign cell '%s' to multiple regions.\n", cell->name.c_str(ctx));
        ctx->constrainCellToRegion(cell->name, die);
        recursiveAddToRegion(cell, die);
    }
}

void GateMatePacker::assign_clocks()
{
    log_info("Assign cells based on clock..\n");
    for (auto &glob : uarch->global_signals) {
        const NetInfo *net = glob.first;
        for (auto &user : net->users) {
            IdString die = uarch->index_to_die[uarch->tile_extra_data(net->driver.cell->bel.tile)->die];
            if (user.cell->region && user.cell->region->name != die)
                log_error("Trying to assign cell '%s' to multiple regions.\n", user.cell->name.c_str(ctx));
            ctx->constrainCellToRegion(user.cell->name, die);
        }
    }
}

static IdString get_scopename(Context *ctx, CellInfo &ci)
{
    std::string scope = "top";
    if (ci.attrs.count(ctx->id("scopename"))) {
        scope = str_or_default(ci.attrs, ctx->id("scopename"), "");
        scope = "top " + scope;
    } else if (ci.attrs.count(ctx->id("hdlname"))) {
        scope = str_or_default(ci.attrs, ctx->id("hdlname"), "");
        scope = "top " + scope;
    }
    return IdString(ctx, scope.c_str());
}

void GateMatePacker::find_regions()
{
    if (!uarch->scopenames.empty())
        return;
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        IdString name = get_scopename(ctx, ci);
        uarch->scopenames.emplace(name);
    }
    if (uarch->scopenames.size() > 1) {
        log_info("Detected regions..\n");
        for (auto &scope : uarch->scopenames) {
            log_info("    %s\n", scope.c_str(ctx));
        }
    }
}

void GateMatePacker::assign_regions()
{
    log_info("Assign cell region based on attributes..\n");
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        IdString name = get_scopename(ctx, ci);
        if (uarch->scopenames_used.count(name))
            ctx->constrainCellToRegion(ci.name, name);
        if (ci.attrs.count(id_GATEMATE_DIE) != 0) {
            std::string die_name = str_or_default(ci.attrs, id_GATEMATE_DIE, "");
            IdString die = ctx->id(die_name);
            if (!uarch->die_to_index.count(die))
                log_error("Trying to assign cell '%s' to non existing die '%s'.\n", ci.name.c_str(ctx), die.c_str(ctx));
            if (ci.region && ci.region->name != die)
                log_error("Trying to assign cell '%s' to multiple regions.\n", ci.name.c_str(ctx));
            ctx->constrainCellToRegion(ci.name, die);
        }
    }
}

void GateMatePacker::fix_regions()
{
    log_info("Fix cell assigned regions..\n");
    for (auto &cell : ctx->cells) {
        CellInfo &ci = *cell.second;
        if (ci.region && ci.cluster != ClusterId()) {
            CellInfo *root = ctx->getClusterRootCell(ci.cluster);
            recursiveAddToRegion(root, ci.region->name);
        }
    }
}

/*
    Since A2 and A4 (multi-die) devices are composed of multiple A1 dies, and each die has its own
    separate set of global clocks, there are several strategies for distributing these clocks:

    mirror — (default)
        Allows up to four clocks. A mirrored PLL and BUFG are instantiated on each die.
        This ensures all clocks are available on all dies, but clocks are not phase-synchronized
        across dies. As a result, designs may experience timing issues at higher frequencies.

    clk1 — (experimental)
        Most designs use a single global clock. In this mode, the clock is generated on one die,
        output through an unused dedicated clock pin, and re-entered as an input on the other dies.
        Since global clock inputs are shared between dies, this enables higher-frequency operation
        for designs that span multiple dies.

    full — (experimental)
        Intended for designs that need to utilize all available PLLs across all dies.
        In this strategy, placement is restricted so that logic using a specific clock
        resides only in the die where that clock is available. This generally works well,
        though it can be problematic for RAM blocks that may require access to multiple
        global clock signals.
*/
void GateMateImpl::loadConstraints(const std::string &filename)
{
    GateMatePacker packer(ctx, this);
    packer.find_regions();
    parse_ccf(filename);
}

void GateMateImpl::pack()
{
    const ArchArgs &args = ctx->args;
    GateMatePacker packer(ctx, this);
    packer.find_regions();
    if (args.options.count("ccf")) {
        parse_ccf(args.options["ccf"].as<std::string>());
    }

    if (args.options.count("strategy")) {
        std::string val = args.options["strategy"].as<std::string>();
        if (val == "mirror") {
            strategy = MultiDieStrategy::CLOCK_MIRROR;
            log_info("Multidie mode: CLOCK MIRROR.\n");
        } else if (val == "clk1") {
            strategy = MultiDieStrategy::REUSE_CLK1;
            log_info("Multidie mode: REUSE CLK1.\n");
        } else if (val == "full") {
            strategy = MultiDieStrategy::FULL_USE;
            log_info("Multidie mode: FULL USE.\n");
        } else {
            log_error("Unknown value='%s' for 'strategy' option. Allowed values are 'mirror', 'full' and 'clk1'.\n",
                      val.c_str());
        }
    } else {
        strategy = MultiDieStrategy::CLOCK_MIRROR;
        if (dies != 1)
            log_warning("Multi die clock placement strategy set to 'mirror'.\n");
    }

    if (forced_die != IdString()) {
        preferred_die = die_to_index[forced_die];
        if (strategy == MultiDieStrategy::FULL_USE)
            log_error("Not allowed to use forced die in FULL USE mode.\n");
    }

    if (strategy == MultiDieStrategy::REUSE_CLK1 || strategy == MultiDieStrategy::FULL_USE)
        preferred_die = 0;

    if (forced_die == IdString())
        packer.assign_regions();
    packer.pack_constants();
    packer.cleanup();
    packer.pack_io();
    packer.insert_clocking();
    packer.pack_pll();
    packer.pack_bufg();
    packer.pack_io_sel(); // merge in FF and DDR
    packer.pack_misc();
    packer.pack_ram();
    packer.pack_serdes();
    packer.pack_mult();
    packer.pack_addf();
    packer.pack_cpe();
    packer.copy_clocks();
    packer.remove_constants();
    packer.remove_double_constrained();
    if (forced_die != IdString()) {
        for (auto &cell : ctx->cells) {
            if (cell.second->belStrength != PlaceStrength::STRENGTH_FIXED)
                ctx->constrainCellToRegion(cell.second->name, forced_die);
        }
    }
    if (strategy == MultiDieStrategy::FULL_USE)
        packer.assign_clocks();
    packer.fix_regions();
}

void GateMateImpl::repack()
{
    GateMatePacker packer(ctx, this);
    packer.repack_ram();
    packer.repack_cpe();
    if (strategy != MultiDieStrategy::FULL_USE)
        packer.reassign_clocks();
    packer.remove_clocking();
}

NEXTPNR_NAMESPACE_END
