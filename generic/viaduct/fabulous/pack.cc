/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2021-22  gatecat <gatecat@ds0.me>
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
#include "log.h"
#include "util.h"

#define VIADUCT_CONSTIDS "viaduct/fabulous/constids.inc"
#include "viaduct_constids.h"
#include "viaduct_helpers.h"

#include "validity_check.h"

NEXTPNR_NAMESPACE_BEGIN

namespace {
struct FabulousPacker
{
    Context *ctx;
    const FabricConfig &cfg;
    ViaductHelpers h;

    dict<IdString, unsigned> lut_types;
    std::vector<IdString> lut_inputs;
    CellTagger cell_tags;

    FabulousPacker(Context *ctx, const FabricConfig &cfg) : ctx(ctx), cfg(cfg)
    {
        // Set up some structures for faster lookups
        for (unsigned i = 0; i < cfg.clb.lut_k; i++) {
            lut_types[ctx->idf("LUT%d", i + 1)] = i + 1;
            lut_inputs.push_back(ctx->idf("I%d", i));
        }
        if (cfg.clb.lut_k == 4)
            lut_types[id_LUT4_HA] = 4; // special case for now
        h.init(ctx);
    }

    void pack_luts()
    {
        // Pack LUTs into FABULOUS_COMB (split-LUTFF mode) or FABULOUS_LC (packed-LUTFF mode)
        // TODO: fracturable LUT handling
        for (auto &cell : ctx->cells) {
            CellInfo *ci = cell.second.get();
            auto fnd_lut = lut_types.find(ci->type);
            if (fnd_lut == lut_types.end())
                continue;
            unsigned lut_n = fnd_lut->second;
            // convert to the necessary type
            ci->type = cfg.clb.split_lc ? id_FABULOUS_COMB : id_FABULOUS_LC;
            // add disconnected unused inputs
            for (unsigned i = 0; i < cfg.clb.lut_k; i++)
                if (!ci->ports.count(lut_inputs.at(i)))
                    ci->addInput(lut_inputs.at(i));
            // replicate the INIT value so the unused MSBs become don't-cares
            auto inst_init = get_or_default(ci->params, id_INIT, Property(0));
            unsigned orig_init_len = 1U << lut_n, prim_len = 1U << cfg.clb.lut_k;
            Property new_init(0, prim_len);
            for (unsigned i = 0; i < prim_len; i += orig_init_len) {
                auto chunk = inst_init.extract(0, orig_init_len);
                for (unsigned j = 0; j < orig_init_len; j++)
                    new_init.str.at(i + j) = chunk.str.at(j);
            }
            new_init.update_intval();
            ci->params[id_INIT] = new_init;
        }
    }

    void assign_lc_info()
    {
        int flat_index = 0;
        for (auto &cell : ctx->cells) {
            cell.second->flat_index = flat_index++;
            if (cell.second->type == id_FABULOUS_LC)
                cell_tags.assign_for(ctx, cfg, cell.second.get());
        }
    }

    // Two-stage flipflop packing. First convert all the random primitives into a much easier-to-handle FABULOUS_FF
    // Then for split-LC mode, cluster it to connected LUTs; separate-LC mode, pack it into a connected or new LC

    void prepare_ffs()
    {
        // The following LUTFF are supported:
        // Enable before reset: LUTFF_[N][E][AS|AR|SS|SR]
        // Reset before enable: LUTFF_[N][AS|AR|SS|SR][E]

        // Note: A simple LUTFF will have SR and EN disconnected,
        //       ensure that the default value is SR=0 and EN=1.

        // N  ... clock inversion (NEG_CLK=1)
        // E  ... clock enable    (EN port)
        // AS ... async set       (SET_NORESET=1, ASYNC_SR=1)
        // AR ... async reset     (SET_NORESET=0, ASYNC_SR=1)
        // SS ... sync set        (SET_NORESET=1, ASYNC_SR=0)
        // SR ... sync reset      (SET_NORESET=0, ASYNC_SR=0)

        // The ports of FABULOUS_FF are:
        // - CLK: clock
        // - SR: set/reset
        // - EN: enable

        // The parameters of FABULOUS_FF are:
        // - SET_NORESET: the value to load into the flip-flop when SR=1
        // - ASYNC_SR: used to indicate asynchronous load
        // - NEG_CLK: invert the clock

        // Note: Both ASYNC_SR and NEG_CLK are currently unused by the default FABulous fabric.

        for (auto &cell : ctx->cells) {
            CellInfo *ci = cell.second.get();
            const std::string &type_str = ci->type.str(ctx);
            if (type_str.size() < 5 || type_str.substr(0, 5) != "LUTFF")
                continue;
            ci->type = id_FABULOUS_FF;

            // parse config string and unify
            size_t idx = 5;
            if (idx < type_str.size() && type_str.at(idx) == '_')
                ++idx;

            // clock inversion
            if (idx < type_str.size() && type_str.at(idx) == 'N') {
                ci->params[id_NEG_CLK] = 1;
                ++idx;
            } else {
                ci->params[id_NEG_CLK] = 0;
            }

            // clock enable (enable before reset)
            if (idx < type_str.size() && type_str.at(idx) == 'E')
                ++idx;

            // default settings
            ci->params[id_SET_NORESET] = 0;
            ci->params[id_ASYNC_SR] = 0;

            // synchronous set
            if (idx < type_str.size() - 1 && type_str.substr(idx, 2) == "SS") {
                ci->params[id_SET_NORESET] = 1;
                ci->params[id_ASYNC_SR] = 0;
                idx += 2;
            }

            // synchronous reset
            if (idx < type_str.size() - 1 && type_str.substr(idx, 2) == "SR") {
                ci->params[id_SET_NORESET] = 0;
                ci->params[id_ASYNC_SR] = 0;
                idx += 2;
            }

            // asynchronous set
            if (idx < type_str.size() - 1 && type_str.substr(idx, 2) == "AS") {
                ci->params[id_SET_NORESET] = 1;
                ci->params[id_ASYNC_SR] = 1;
                idx += 2;
            }

            // asynchronous reset
            if (idx < type_str.size() - 1 && type_str.substr(idx, 2) == "AR") {
                ci->params[id_SET_NORESET] = 0;
                ci->params[id_ASYNC_SR] = 1;
                idx += 2;
            }

            // clock enable (reset before enable)
            if (idx < type_str.size() && type_str.at(idx) == 'E')
                ++idx;

            // check that we are the end of the string
            if (idx != type_str.size()) {
                log_error("unhandled FF type %s of cell %s\n", type_str.c_str(), ci->name.c_str(ctx));
                NPNR_ASSERT_FALSE("unhandled FF type");
            }

            // Rename S/R ports to SR
            if (ci->ports.count(id_S))
                ci->renamePort(id_S, id_SR);
            else if (ci->ports.count(id_R))
                ci->renamePort(id_R, id_SR);

            // Rename E port to EN
            if (ci->ports.count(id_E))
                ci->renamePort(id_E, id_EN);

            // autocreate empty set/reset port if enable missing or unused
            if (!ci->ports.count(id_SR))
                ci->addInput(id_SR);

            // autocreate empty enable port if enable missing or unused
            if (!ci->ports.count(id_EN))
                ci->addInput(id_EN);
        }
    }

    void pack_muxes()
    {
        // TODO: don't hardcode z-offset -- we should come up with our own constraint structure
        int lut_muxes_dz = 9;
        int lut_lut_dz = 1;
        for (auto &cell : ctx->cells) {
            CellInfo *ci = cell.second.get();
            unsigned k = 0;
            if (ci->type == id_FABULOUS_MUX2)
                k = 1;
            else if (ci->type == id_FABULOUS_MUX4)
                k = 2;
            else if (ci->type == id_FABULOUS_MUX8)
                k = 3;
            else
                continue;
            unsigned m = (1U << k);
            std::vector<CellInfo *> luts;
            for (unsigned i = 0; i < m; i++) {
                NetInfo *ii = ci->getPort(ctx->idf("I%d", i));
                if (!ii || !ii->driver.cell || !ii->driver.cell->type.in(id_FABULOUS_LC, id_FABULOUS_COMB) ||
                    ii->driver.port != id_O)
                    log_error("mux %s input I%d net %s is not driven by a LUT!\n", ctx->nameOf(ci), i, ctx->nameOf(ii));
                CellInfo *lut = ii->driver.cell;
                NPNR_ASSERT(lut->cluster == ClusterId());
                luts.push_back(lut);
            }
            luts.at(0)->cluster = luts.at(0)->name;
            for (unsigned i = 0; i < m; i++) {
                luts.at(i)->cluster = luts.at(0)->name;
                luts.at(i)->constr_x = 0;
                luts.at(i)->constr_y = 0;
                luts.at(i)->constr_z = i * lut_lut_dz;
                luts.at(i)->constr_abs_z = false;
                if (i > 0)
                    luts.at(0)->constr_children.push_back(luts.at(i));
            }
            int extra_mux_dz = (m == 8) ? 7 : (m == 4) ? 1 : 0;
            ci->cluster = luts.at(0)->name;
            ci->constr_x = 0;
            ci->constr_y = 0;
            ci->constr_z = lut_muxes_dz + extra_mux_dz;
            ci->constr_abs_z = false;
            luts.at(0)->constr_children.push_back(ci);
        }
    }

    bool check_cluster_legality(CellInfo *lc)
    {
        if (lc->cluster == ClusterId())
            return true;
        CLBState test_clb(cfg.clb);
        auto process_cluster_cell = [&](CellInfo *ci) {
            if (ci->constr_y != lc->constr_y)
                return;
            if (ci->type == id_FABULOUS_LC) {
                NPNR_ASSERT(ci->constr_z >= 0 && ci->constr_z < int(cfg.clb.lc_per_clb));
                test_clb.lc_comb[ci->constr_z] = ci;
            } else if (ci->type.in(id_FABULOUS_MUX2, id_FABULOUS_MUX4, id_FABULOUS_MUX8)) {
                int mux_z = (ci->constr_z - cfg.clb.lc_per_clb - 1);
                NPNR_ASSERT(mux_z >= 0 && mux_z < int(cfg.clb.lc_per_clb));
                test_clb.mux[mux_z] = ci;
            }
            // TODO: non-split MODE
        };
        CellInfo *root = ctx->getClusterRootCell(lc->cluster);
        process_cluster_cell(root);
        for (auto child : root->constr_children)
            process_cluster_cell(child);
        return test_clb.check_validity(cfg.clb, cell_tags);
    }

    void pack_ffs()
    {
        pool<IdString> to_delete;
        assign_lc_info();
        for (auto &cell : ctx->cells) {
            CellInfo *ci = cell.second.get();
            if (ci->type != id_FABULOUS_FF)
                continue;
            NetInfo *d = ci->getPort(id_D);
            if (!d || !d->driver.cell)
                continue;
            CellInfo *drv = d->driver.cell;
            if (drv->type != (cfg.clb.split_lc ? id_FABULOUS_COMB : id_FABULOUS_LC) || d->driver.port != id_O)
                continue;
            if (!cfg.clb.split_lc && d->users.entries() > 1)
                continue; // TODO: could also resolve by duplicating LUT
            // we can pack them together
            if (cfg.clb.split_lc) {
                // create/modify cluster and add constraints. copy from an arch where we do this already...
                NPNR_ASSERT_FALSE("unimplemented");
            } else {
                // move config ports/params, these affect control set for the legality set
                ci->movePortTo(id_CLK, drv, id_CLK);
                ci->movePortTo(id_SR, drv, id_SR);
                ci->movePortTo(id_EN, drv, id_EN);
                drv->params[id_NEG_CLK] = ci->params[id_NEG_CLK];
                drv->params[id_ASYNC_SR] = ci->params[id_ASYNC_SR];
                drv->params[id_SET_NORESET] = ci->params[id_SET_NORESET];
                drv->params[id_FF] = 1;
                // update tags for this cluster checks
                cell_tags.assign_for(ctx, cfg, drv);
                if (drv->cluster != ClusterId()) {
                    if (!check_cluster_legality(drv)) {
                        // If packing wasn't legal; revert half-finished move
                        for (auto p : {id_NEG_CLK, id_SR, id_EN, id_FF})
                            drv->params.erase(p);
                        drv->movePortTo(id_CLK, ci, id_CLK);
                        drv->movePortTo(id_SR, ci, id_SR);
                        drv->movePortTo(id_EN, ci, id_EN);
                        // revert tag changes too for this cluster checks
                        cell_tags.assign_for(ctx, cfg, drv);
                        continue;
                    }
                }
                // this connection is packed inside the LC
                to_delete.insert(ci->name);
                ci->movePortTo(id_O, drv, id_Q);
                ci->disconnectPort(id_D);
                drv->disconnectPort(id_O);
                for (auto &attr : ci->attrs)
                    drv->attrs[attr.first] = attr.second;
                // update tags for future cluster checks
                cell_tags.assign_for(ctx, cfg, drv);
            }
        }
        for (auto del : to_delete)
            ctx->cells.erase(del);
        if (!cfg.clb.split_lc) {
            // convert remaining ffs to their own lc
            for (auto &cell : ctx->cells) {
                CellInfo *ci = cell.second.get();
                if (ci->type != id_FABULOUS_FF)
                    continue;
                ci->type = id_FABULOUS_LC;
                ci->renamePort(id_D, lut_inputs.at(0));
                ci->renamePort(id_O, id_Q);
                // configure LUT as a thru
                Property init(1U << cfg.clb.lut_k);
                for (unsigned i = 0; i < (1U << cfg.clb.lut_k); i += 2) {
                    init.str[i] = Property::S0;
                    init.str[i + 1] = Property::S1;
                }
                init.update_intval();
                ci->params[id_INIT] = init;
                ci->params[id_FF] = 1;
            }
        }
    }

    void update_bel_attrs()
    {
        // This new arch uses the new IdStringList system with a / separator
        // old fabulous arches used a dot separator in bel names
        // update old attributes for maximum cross-compat
        for (auto &cell : ctx->cells) {
            CellInfo *ci = cell.second.get();
            if (!ci->attrs.count(id_BEL))
                continue;
            std::string &bel = ci->attrs.at(id_BEL).str;
            if (bel.find('/') != std::string::npos) // new style
                continue;
            size_t dot_pos = bel.find('.');
            if (dot_pos != std::string::npos)
                bel[dot_pos] = '/';
        }
    }

    void handle_constants()
    {
        h.replace_constants(CellTypePort(id__CONST1_DRV, id_O), CellTypePort(id__CONST0_DRV, id_O), {}, {});
    }

    void handle_io()
    {
        // Any remaining $nextpnr_*buf cells were not constrained via PCF.
        // Verify each connects to an IO cell via PAD, then remove it.
        IdString ibuf = ctx->id("$nextpnr_ibuf");
        IdString obuf = ctx->id("$nextpnr_obuf");
        IdString iobuf = ctx->id("$nextpnr_iobuf");

        std::vector<IdString> to_remove;
        for (auto &cell : ctx->cells) {
            auto &ci = *cell.second;
            if (!ci.type.in(ibuf, obuf, iobuf))
                continue;
            bool found_pad = false;
            bool constrained = false;
            for (auto &port : ci.ports) {
                NetInfo *net = port.second.net;
                if (!net)
                    continue;

                for (auto &usr : net->users) {
                    if (usr.cell == &ci)
                        continue;
                    if (usr.port != id_PAD)
                        log_error("Top-level port '%s' connected to illegal port %s.%s (must be PAD)\n",
                                  ctx->nameOf(&ci), ctx->nameOf(usr.cell), ctx->nameOf(usr.port));
                    if (usr.cell->attrs.count(id_BEL))
                        constrained = true;
                    if (found_pad)
                        log_error("Top-level port '%s' connected to multiple PAD ports (at least %s.%s and %s.%s)\n",
                                  ctx->nameOf(&ci), ctx->nameOf(usr.cell), ctx->nameOf(usr.port),
                                  ctx->nameOf(net->driver.cell), ctx->nameOf(net->driver.port));
                    found_pad = true;
                }

                if (found_pad)
                    continue;

                auto &drv = net->driver;
                if (drv.cell && drv.cell != &ci) {
                    if (drv.port != id_PAD)
                        log_error("Top-level port '%s' connected to illegal port %s.%s (must be PAD)\n",
                                  ctx->nameOf(&ci), ctx->nameOf(drv.cell), ctx->nameOf(drv.port));
                    if (drv.cell->attrs.count(id_BEL))
                        constrained = true;
                    if (found_pad)
                        log_error("Top-level port '%s' connected to multiple PAD ports (at least %s.%s and %s.%s)\n",
                                  ctx->nameOf(&ci), ctx->nameOf(drv.cell), ctx->nameOf(drv.port),
                                  ctx->nameOf(net->driver.cell), ctx->nameOf(net->driver.port));
                    found_pad = true;
                }
            }
            if (!found_pad)
                log_error("No IO cell found connected to '%s' via PAD port. Was iopadmap run in Yosys?\n",
                          ctx->nameOf(&ci));
            if (!constrained)
                log_info("port is unconstrained: %s This pin will be assigned randomly\n", ctx->nameOf(&ci));
            ci.disconnectPort(id_I);
            ci.disconnectPort(id_O);
            to_remove.push_back(ci.name);
        }
        for (IdString cell_name : to_remove)
            ctx->cells.erase(cell_name);
    }

    void constrain_carries()
    {
        dict<IdString, int> custom_carry_bels_per_tile;
        for (BelId bel : ctx->getBels()) {
            const auto &bi = ctx->bel_info(bel);
            if (bi.type.in(id_FABULOUS_LC, id_FABULOUS_COMB))
                continue;
            if (bi.pins.count(id_Ci) && bi.pins.count(id_Co)) {
                int z_count = bi.z + 1;
                auto it = custom_carry_bels_per_tile.find(bi.type);
                if (it == custom_carry_bels_per_tile.end() || z_count > it->second)
                    custom_carry_bels_per_tile[bi.type] = z_count;
            }
        }
        auto is_const_net = [&](const NetInfo *net) {
            return net && net->driver.cell && net->driver.cell->type.in(id__CONST0_DRV, id__CONST1_DRV);
        };
        std::vector<CellInfo *> carry_roots;
        for (auto &cell : ctx->cells) {
            CellInfo *ci = cell.second.get();
            if (custom_carry_bels_per_tile.count(ci->type)) {
                NetInfo *ci_net = ci->getPort(id_Ci);
                NetInfo *co_net = ci->getPort(id_Co);
                bool has_ci_chain = ci_net && ci_net->driver.cell && !is_const_net(ci_net);
                bool has_co_chain = co_net && !co_net->users.empty();
                if (has_ci_chain) {
                    auto &drv = ci_net->driver;
                    if (drv.port != id_Co || drv.cell->type != ci->type)
                        log_error("Carry cell '%s' has Ci driven by illegal port '%s.%s'\n", ctx->nameOf(ci),
                                  ctx->nameOf(drv.cell), ctx->nameOf(drv.port));
                } else if (has_co_chain) {
                    carry_roots.push_back(ci);
                }
                continue;
            }
            if (!ci->type.in(id_FABULOUS_LC, id_FABULOUS_COMB))
                continue;
            if (!ci->getPort(id_Ci) && ci->getPort(id_Co))
                carry_roots.push_back(ci);
            else if (ci->getPort(id_Ci) && ci->getPort(id_Ci)->driver.cell) {
                auto &drv = ci->getPort(id_Ci)->driver;
                if (drv.port != id_Co || !drv.cell->type.in(id_FABULOUS_LC, id_FABULOUS_COMB))
                    log_error("Carry cell '%s' has Ci driven by illegal port '%s.%s'\n", ctx->nameOf(ci),
                              ctx->nameOf(drv.cell), ctx->nameOf(drv.port));
            }
        }
        int constrained_chains = 0;
        for (auto root : carry_roots) {
            bool is_custom = custom_carry_bels_per_tile.count(root->type) > 0;
            int tile_bels = is_custom ? custom_carry_bels_per_tile.at(root->type) : int(cfg.clb.lc_per_clb);
            std::vector<CellInfo *> chain;
            CellInfo *cursor = root;
            while (true) {
                chain.push_back(cursor);
                NetInfo *co = cursor->getPort(id_Co);
                if (co && !co->users.empty()) {
                    if (co->users.entries() > 1)
                        log_error("Carry cell '%s' has illegal multiple fanout on Co net '%s'\n", ctx->nameOf(cursor),
                                  ctx->nameOf(co));
                    auto &usr = *(co->users.begin());
                    bool valid_usr = (usr.port == id_Ci) &&
                                     (is_custom ? (usr.cell->type == root->type)
                                                : usr.cell->type.in(id_FABULOUS_LC, id_FABULOUS_COMB));
                    if (!valid_usr)
                        log_error("Carry cell '%s' has illegal fanout '%s.%s' on Co net '%s'\n", ctx->nameOf(cursor),
                                  ctx->nameOf(usr.cell), ctx->nameOf(usr.port), ctx->nameOf(co));
                    cursor = usr.cell;
                } else {
                    break;
                }
            }
            bool all_preplaced = true;
            for (CellInfo *member : chain) {
                if (member->bel == BelId() && !member->attrs.count(id_BEL)) {
                    all_preplaced = false;
                    break;
                }
            }
            if (all_preplaced)
                continue;
            bool multi_tile = int(chain.size()) > tile_bels;
            int dy = 0, dz = 0;
            for (CellInfo *member : chain) {
                member->cluster = root->name;
                if (multi_tile || !is_custom) {
                    member->constr_z = dz;
                    member->constr_abs_z = true;
                } else if (member != root) {
                    member->constr_z = dz;
                    member->constr_abs_z = false;
                }
                if (member != root) {
                    member->constr_x = 0;
                    member->constr_y = -dy;
                    root->constr_children.push_back(member);
                }
                ++dz;
                if (dz == tile_bels) {
                    dz = 0;
                    ++dy;
                }
            }
            ++constrained_chains;
        }
        if (constrained_chains > 0)
            log_info("Constrained %d carry chains.\n", constrained_chains);
    }

    void run()
    {
        update_bel_attrs();
        handle_constants();
        handle_io();
        pack_luts();
        pack_muxes();
        prepare_ffs();
        constrain_carries();
        pack_ffs();
    }
};
} // namespace

void fabulous_pack(Context *ctx, const FabricConfig &cfg)
{
    FabulousPacker packer(ctx, cfg);
    packer.run();
}

NEXTPNR_NAMESPACE_END
