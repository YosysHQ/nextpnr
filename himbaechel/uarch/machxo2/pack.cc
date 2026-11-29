/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2018  gatecat <gatecat@ds0.me>
 *  Copyright (C) 2026  The Project Trellis Authors.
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

#include "cells.h"
#include "design_utils.h"
#include "log.h"
#include "machxo2.h"
#include "util.h"

#define HIMBAECHEL_CONSTIDS "uarch/machxo2/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace {

static bool is_nextpnr_iob(Context *ctx, CellInfo *cell)
{
    return cell->type == ctx->id("$nextpnr_ibuf") || cell->type == ctx->id("$nextpnr_obuf") ||
           cell->type == ctx->id("$nextpnr_iobuf");
}

class MachXO2Packer
{
public:
    MachXO2Packer(Context *ctx, MachXO2Impl *uarch) : ctx(ctx), uarch(uarch) {};

    void pack();
private:
    void read_lpf();
    void flush_cells();
    void print_logic_usage();
    bool is_top_port(PortRef &port);
    bool drives_top_port(NetInfo *net, PortRef &tp);
    void pack_io();
    void prepack_checks();

    Context *ctx;
    MachXO2Impl *uarch;

    pool<IdString> packed_cells;
    std::vector<std::unique_ptr<CellInfo>> new_cells;
};

void MachXO2Packer::read_lpf()
{
    const ArchArgs &args = ctx->args;
    if (!args.options.count("lpf"))
        return;
    std::vector<std::string> files = args.options.at("lpf").as<std::vector<std::string>>();
    for (const auto &filename : files) {
        auto in = open_ifstream_and_log_error(filename, "LPF file");
        if (!uarch->apply_lpf(filename, in))
            log_error("failed to parse LPF file '%s'\n", filename.c_str());
    }

    for (auto &cell : ctx->cells) {
        CellInfo *ci = cell.second.get();
        if (ci->type == ctx->id("$nextpnr_ibuf") || ci->type == ctx->id("$nextpnr_obuf") ||
            ci->type == ctx->id("$nextpnr_iobuf")) {
            if (!ci->attrs.count(id_LOC)) {
                if (args.options.count("lpf-allow-unconstrained"))
                    log_warning("IO '%s' is unconstrained in LPF and will be automatically placed\n",
                                cell.first.c_str(ctx));
                else
                    log_error("IO '%s' is unconstrained in LPF (override this error with "
                              "-o lpf-allow-unconstrained)\n",
                              cell.first.c_str(ctx));
            }
        }
    }
}

void MachXO2Packer::flush_cells()
{
    for (auto pcell : packed_cells) {
        ctx->cells.erase(pcell);
    }
    for (auto &ncell : new_cells) {
        ctx->cells[ncell->name] = std::move(ncell);
    }
    packed_cells.clear();
    new_cells.clear();
}

// Print logic usage
void MachXO2Packer::print_logic_usage()
{
    int total_luts = 0, total_ffs = 0;
    int total_ramluts = 0, total_ramwluts = 0;
    for (auto bel : ctx->getBels()) {
        if (ctx->getBelType(bel) == id_TRELLIS_COMB) {
            total_luts += 1;
            Loc l = ctx->getBelLocation(bel);
            if (l.z <= 3)
                total_ramluts += 1;
        }
        if (ctx->getBelType(bel) == id_TRELLIS_FF)
            total_ffs += 1;
        if (ctx->getBelType(bel) == id_TRELLIS_RAMW)
            total_ramwluts += 2;
    }
    int used_lgluts = 0, used_cyluts = 0, used_ramluts = 0, used_ramwluts = 0, used_ffs = 0;
    for (auto &cell : ctx->cells) {
        CellInfo *ci = cell.second.get();
        if (is_lut(ctx, ci))
            ++used_lgluts;
        if (is_carry(ctx, ci))
            used_cyluts += 2;
        if (is_dpram(ctx, ci)) {
            used_ramluts += 4;
            used_ramwluts += 2;
        }
        if (is_ff(ctx, ci))
            ++used_ffs;
    }
    log_info("Logic utilisation before packing:\n");
    auto pc = [](int used, int total) { return 100 * used / total; };
    int used_luts = used_lgluts + used_cyluts + used_ramluts + used_ramwluts;
    log_info("    Total LUT4s:     %5d/%5d %5d%%\n", used_luts, total_luts, pc(used_luts, total_luts));
    log_info("        logic LUTs:  %5d/%5d %5d%%\n", used_lgluts, total_luts, pc(used_lgluts, total_luts));
    log_info("        carry LUTs:  %5d/%5d %5d%%\n", used_cyluts, total_luts, pc(used_cyluts, total_luts));
    log_info("          RAM LUTs:  %5d/%5d %5d%%\n", used_ramluts, total_ramluts, pc(used_ramluts, total_ramluts));
    log_info("         RAMW LUTs:  %5d/%5d %5d%%\n", used_ramwluts, total_ramwluts,
                pc(used_ramwluts, total_ramwluts));
    log_break();
    log_info("     Total DFFs:     %5d/%5d %5d%%\n", used_ffs, total_ffs, pc(used_ffs, total_ffs));
    log_break();
}

// Return true if an port is a top level port that provides its own IOBUF
bool MachXO2Packer::is_top_port(PortRef &port) { return false; }

// Return true if a net only drives a top port
bool MachXO2Packer::drives_top_port(NetInfo *net, PortRef &tp)
{
    if (net == nullptr)
        return false;
    for (auto user : net->users) {
        if (is_top_port(user)) {
            if (net->users.entries() > 1)
                log_error("   port %s.%s must be connected to (and only to) a top level pin\n",
                            user.cell->name.c_str(ctx), user.port.c_str(ctx));
            tp = user;
            return true;
        }
    }
    if (net->driver.cell != nullptr && is_top_port(net->driver)) {
        if (net->users.entries() > 1)
            log_error("   port %s.%s must be connected to (and only to) a top level pin\n",
                        net->driver.cell->name.c_str(ctx), net->driver.port.c_str(ctx));
        tp = net->driver;
        return true;
    }
    return false;
}


// Simple "packer" to remove nextpnr IOBUFs, this assumes IOBUFs are manually instantiated
void MachXO2Packer::pack_io()
{
    log_info("Packing IOs..\n");

    for (auto &cell : ctx->cells) {
        CellInfo *ci = cell.second.get();
        if (is_nextpnr_iob(ctx, ci)) {
            CellInfo *trio = nullptr;
            NetInfo *ionet = nullptr;
            PortRef tp;
            if (ci->type == ctx->id("$nextpnr_ibuf") || ci->type == ctx->id("$nextpnr_iobuf")) {
                ionet = ci->ports.at(id_O).net;
                trio = net_only_drives(ctx, ionet, is_trellis_io, id_B, true, ci);

            } else if (ci->type == ctx->id("$nextpnr_obuf")) {
                ionet = ci->ports.at(id_I).net;
                trio = net_only_drives(ctx, ci->ports.at(id_I).net, is_trellis_io, id_B, true, ci);
            }
            if (bool_or_default(ctx->settings, ctx->id("arch.ooc"))) {
                // No IO buffer insertion in out-of-context mode, just remove the nextpnr buffer
                // and leave the top level port
                for (auto &port : ci->ports)
                    ci->disconnectPort(port.first);
            } else if (trio != nullptr) {
                // Trivial case, TRELLIS_IO used. Just remove the IOBUF
                log_info("%s feeds TRELLIS_IO %s, removing %s %s.\n", ci->name.c_str(ctx), trio->name.c_str(ctx),
                            ci->type.c_str(ctx), ci->name.c_str(ctx));

                NetInfo *net = trio->ports.at(id_B).net;
                if (((ci->type == ctx->id("$nextpnr_ibuf") || ci->type == ctx->id("$nextpnr_iobuf")) &&
                        net->users.entries() > 1) ||
                    (ci->type == ctx->id("$nextpnr_obuf") &&
                        (net->users.entries() > 2 || net->driver.cell != nullptr)) ||
                    (ci->type == ctx->id("$nextpnr_iobuf") && ci->ports.at(id_I).net != nullptr &&
                        ci->ports.at(id_I).net->driver.cell != nullptr))
                    log_error("Pin B of %s '%s' connected to more than a single top level IO.\n",
                                trio->type.c_str(ctx), trio->name.c_str(ctx));
                if (net != nullptr) {
                    if (net->clkconstr != nullptr && trio->ports.count(id_O)) {
                        NetInfo *onet = trio->ports.at(id_O).net;
                        if (onet != nullptr && !onet->clkconstr) {
                            // Move clock constraint from IO pad to input buffer output
                            std::swap(net->clkconstr, onet->clkconstr);
                        }
                    }
                }
            } else if (drives_top_port(ionet, tp)) {
                log_info("%s feeds %s %s.%s, removing %s %s.\n", ci->name.c_str(ctx), tp.cell->type.c_str(ctx),
                            tp.cell->name.c_str(ctx), tp.port.c_str(ctx), ci->type.c_str(ctx), ci->name.c_str(ctx));
                if (ionet != nullptr) {
                    ctx->nets.erase(ionet->name);
                    tp.cell->ports.at(tp.port).net = nullptr;
                    ci->ports.at(ci->type == ctx->id("$nextpnr_obuf") ? id_I : id_O).net = nullptr;
                }
                if (ci->type == ctx->id("$nextpnr_iobuf")) {
                    NetInfo *net2 = ci->ports.at(id_I).net;
                    if (net2 != nullptr) {
                        ctx->nets.erase(net2->name);
                        ci->ports.at(id_I).net = nullptr;
                    }
                }
            } else {
                // Create a TRELLIS_IO buffer
                std::unique_ptr<CellInfo> tr_cell =
                        create_machxo2_cell(ctx, id_TRELLIS_IO, ci->name.str(ctx) + "$tr_io");
                nxio_to_tr(ctx, ci, tr_cell.get(), new_cells, packed_cells);
                new_cells.push_back(std::move(tr_cell));
                trio = new_cells.back().get();
            }
            for (auto port : ci->ports)
                ci->disconnectPort(port.first);
            packed_cells.insert(ci->name);
            if (trio != nullptr) {
                for (const auto &attr : ci->attrs)
                    trio->attrs[attr.first] = attr.second;

                auto loc_attr = trio->attrs.find(id_LOC);
                if (loc_attr != trio->attrs.end()) {
                    std::string pin = loc_attr->second.as_string();
                    BelId pinBel = ctx->get_package_pin_bel(ctx->id(pin));
                    if (pinBel == BelId()) {
                        log_error("IO pin '%s' constrained to pin '%s', which does not exist for package '%s'.\n",
                                    trio->name.c_str(ctx), pin.c_str(), uarch->package_name);
                    } else {
                        log_info("pin '%s' constrained to Bel '%s'.\n", trio->name.c_str(ctx),
                                    ctx->nameOfBel(pinBel));
                    }
                    trio->attrs[id_BEL] = ctx->getBelName(pinBel).str(ctx);
                }
            }
        }
    }
    flush_cells();
}

void MachXO2Packer::prepack_checks()
{
    // Check for legacy-style JSON (use CEMUX as a clue) and error out, avoiding a confusing assertion failure
    // later
    for (auto &cell : ctx->cells) {
        if (is_ff(ctx, cell.second.get()) && cell.second->params.count(id_CEMUX) &&
            !cell.second->params[id_CEMUX].is_string)
            log_error("Found netlist using legacy-style JSON parameter values, please update your Yosys.\n");
    }
}


void MachXO2Packer::pack()
{
    read_lpf();
    prepack_checks();
    print_logic_usage();
    pack_io();
}

};

void MachXO2Impl::pack()
{
    MachXO2Packer packer(ctx, this);
    packer.pack();
}

NEXTPNR_NAMESPACE_END
