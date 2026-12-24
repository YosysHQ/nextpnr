/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2021  gatecat <gatecat@ds0.me>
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

#include "log.h"
#include "nextpnr.h"
#include "placer_heap.h"

#define GEN_INIT_CONSTIDS
#define HIMBAECHEL_UARCH mistral
#include "mistral.h"

NEXTPNR_NAMESPACE_BEGIN

po::options_description MistralImpl::getUArchOptions()
{
    po::options_description specific("Mistral specific options");
    specific.add_options()("qsf", po::value<std::string>(), "path to QSF constraints file");
    return specific;
}

void MistralImpl::init_database(Arch *arch)
{
    init_uarch_constids(arch);
    arch->load_partnumber();
}

void MistralImpl::init(Context *ctx)
{
    HimbaechelAPI::init(ctx);
    create_labs();
}

void MistralImpl::loadConstraints(const std::string &filename)
{
    auto in = open_ifstream_and_log_error(filename, "input QSF file");
    read_qsf(in);
}

IdString MistralImpl::get_bank_name(BelId bel) const
{
    const PadInfoPOD *pad = ctx->get_bel_package_pin(bel);
    if (!pad)
        return IdString();
    auto extra_data = reinterpret_cast<const MistralChipExtraDataPOD *>(ctx->chip_info->extra_data.get());
    return IdString(extra_data->bank_names[pad->pad_bank]);
}

/*
CycloneV::rnode_t Arch::find_rnode(CycloneV::block_type_t bt, int x, int y, CycloneV::port_type_t port, int bi,
                                   int pi) const
{
    auto pn1 = CycloneV::pnode(bt, x, y, port, bi, pi);
    auto rn1 = cyclonev->pnode_to_rnode(pn1);
    if (rn1)
        return rn1;

    if (bt == CycloneV::GPIO) {
        auto pn2 = cyclonev->p2p_to(pn1);
        if (!pn2) {
            auto pnv = cyclonev->p2p_from(pn1);
            if (!pnv.empty())
                pn2 = pnv[0];
        }
        auto pn3 = cyclonev->hmc_get_bypass(pn2);
        auto rn2 = cyclonev->pnode_to_rnode(pn3);
        return rn2;
    }

    return 0;
}

WireId Arch::get_port(CycloneV::block_type_t bt, int x, int y, int bi, CycloneV::port_type_t port, int pi) const
{
    auto rn = find_rnode(bt, x, y, port, bi, pi);
    if (rn)
        return WireId(rn);

    log_error("Trying to connect unknown node %s\n", CycloneV::pn2s(CycloneV::pnode(bt, x, y, port, bi, pi)).c_str());
}

bool Arch::has_port(CycloneV::block_type_t bt, int x, int y, int bi, CycloneV::port_type_t port, int pi) const
{
    return find_rnode(bt, x, y, port, bi, pi) != 0;
}

Arch::Arch(ArchArgs args)
{
    this->args = args;
    this->cyclonev = mistral::CycloneV::get_model(args.device);
    NPNR_ASSERT(this->cyclonev != nullptr);

    // Setup fast identifier maps
    for (int i = 0; i < 1024; i++) {
        IdString int_id = idf("%d", i);
        int2id.push_back(int_id);
        id2int[int_id] = i;
    }

    for (int t = int(CycloneV::NONE); t <= int(CycloneV::DCMUX); t++) {
        IdString rnode_id = id(CycloneV::rnode_type_names[t]);
        rn_t2id.push_back(rnode_id);
        id2rn_t[rnode_id] = CycloneV::rnode_type_t(t);
    }

    log_info("Initialising bels...\n");
    bels_by_tile.resize(cyclonev->get_tile_sx() * cyclonev->get_tile_sy());

    for (auto lab_pos : cyclonev->lab_get_pos())
        create_lab(CycloneV::pos2x(lab_pos), CycloneV::pos2y(lab_pos), false);

    for (auto mlab_pos : cyclonev->mlab_get_pos())
        create_lab(CycloneV::pos2x(mlab_pos), CycloneV::pos2y(mlab_pos), true);

    for (auto gpio_pos : cyclonev->gpio_get_pos())
        create_gpio(CycloneV::pos2x(gpio_pos), CycloneV::pos2y(gpio_pos));

    for (auto cmuxh_pos : cyclonev->cmuxh_get_pos())
        create_clkbuf(CycloneV::pos2x(cmuxh_pos), CycloneV::pos2y(cmuxh_pos));

    create_control(CycloneV::pos2x(cyclonev->ctrl_get_pos()[0]), CycloneV::pos2y(cyclonev->ctrl_get_pos()[0]));

    auto hps_pos = cyclonev->hps_get_pos();
    if (!hps_pos.empty()) {
        create_hps_mpu_general_purpose(CycloneV::pos2x(hps_pos[CycloneV::I_HPS_MPU_GENERAL_PURPOSE]),
                                       CycloneV::pos2y(hps_pos[CycloneV::I_HPS_MPU_GENERAL_PURPOSE]));
    }

    for (auto m10k_pos : cyclonev->m10k_get_pos())
        create_m10k(CycloneV::pos2x(m10k_pos), CycloneV::pos2y(m10k_pos));

    // This import takes about 5s, perhaps long term we can speed it up, e.g. defer to Mistral more...
    log_info("Initialising routing graph...\n");
    int pip_count = 0;
    for (const auto &rnode : cyclonev->rnodes()) {
        WireId dst_wire(rnode.id());
        for (const auto &src : rnode.sources()) {
            WireId src_wire(src);
            wires[dst_wire].wires_uphill.push_back(src_wire);
            wires[src_wire].wires_downhill.push_back(dst_wire);
            ++pip_count;
        }
    }

    log_info("    imported %d wires and %d pips\n", int(wires.size()), pip_count);

    BaseArch::init_bel_buckets();
}

int Arch::getTileBelDimZ(int x, int y) const
{
    // This seems like a reasonable upper bound
    return 256;
}
*/

bool MistralImpl::isBelLocationValid(BelId bel, bool explain_invalid) const
{
    int lab = tile_to_lab.at(bel.tile);
    if (lab == -1)
        return true;
    int alm = ctx->getBelLocation(bel).z / 6;
    if (ctx->getBelType(bel).in(id_MISTRAL_COMB, id_MISTRAL_MCOMB)) {
        return is_alm_legal(lab, alm) && check_lab_input_count(lab) && check_mlab_groups(lab);
    } else {
        return is_alm_legal(lab, alm) && check_lab_input_count(lab) && is_lab_ctrlset_legal(lab) &&
               check_mlab_groups(lab);
    }
}

void MistralImpl::notifyBelChange(BelId bel, CellInfo *cell)
{
    int lab = tile_to_lab.at(bel.tile);
    // Cell info is not available when loading a pre-placed design, that is resolved in preRoute
    if (lab == -1 || cell_info.empty())
        return;
    update_alm_input_count(lab, ctx->getBelLocation(bel).z / 6, bel, cell);
}

bool MistralImpl::isValidBelForCellType(IdString cell_type, BelId bel) const
{
    // Any combinational cell type can - theoretically - be placed at a combinational ALM bel
    // The precise legality mechanics will be dealt with in isBelLocationValid.
    IdString bel_type = ctx->getBelType(bel);
    if (bel_type == id_MISTRAL_COMB)
        return is_comb_cell(cell_type);
    else if (bel_type == id_MISTRAL_MCOMB)
        return is_comb_cell(cell_type) || (cell_type == id_MISTRAL_MLAB);
    else if (bel_type == id_MISTRAL_IO)
        return is_io_cell(cell_type);
    // else if (bel_type == id_MISTRAL_CLKENA)
    //     return is_clkbuf_cell(cell_type);
    else
        return bel_type == cell_type;
}

BelBucketId MistralImpl::getBelBucketForCellType(IdString cell_type) const
{
    if (is_comb_cell(cell_type) || cell_type == id_MISTRAL_MLAB)
        return id_MISTRAL_COMB;
    else if (is_io_cell(cell_type))
        return id_MISTRAL_IO;
    // else if (is_clkbuf_cell(cell_type))
    //     return id_MISTRAL_CLKENA;
    else
        return cell_type;
}

BelBucketId MistralImpl::getBelBucketForBel(BelId bel) const
{
    IdString bel_type = ctx->getBelType(bel);
    if (bel_type == id_MISTRAL_MCOMB)
        return id_MISTRAL_COMB;
    else
        return bel_type;
}

void MistralImpl::reserve_route(uint32_t lab, WireId dst, int index)
{
    // Only allow given uphill pip to drive the wire. Control set muxes are created in same order as in the control set
    auto &blocked_pips = labs.at(lab).blocked_pips;
    blocked_pips.resize(chip_tile_info(ctx->chip_info, dst.tile).pips.ssize(), false);
    int i = 0;
    for (PipId pip : ctx->getPipsUphill(dst)) {
        NPNR_ASSERT(pip.tile == dst.tile);
        blocked_pips.at(pip.index) = (i++ != index);
    }
    NPNR_ASSERT(index < i);
}

bool MistralImpl::checkPipAvail(PipId pip) const
{
    int lab = tile_to_lab.at(pip.tile);
    if (lab == -1)
        return true;
    auto &blocked_pips = labs.at(lab).blocked_pips;
    return blocked_pips.empty() || !blocked_pips.at(pip.index);
}

/*
bool Arch::wires_connected(WireId src, WireId dst) const
{
    PipId pip(src.node, dst.node);
    return getBoundPipNet(pip) != nullptr;
}
*/

void MistralImpl::assign_default_pinmap(CellInfo *cell) const
{
    if (cell->type == id_MISTRAL_M10K)
        return; // M10Ks always have a custom pinmap
    for (auto &port : cell->ports) {
        auto &pinmap = cell->cell_bel_pins[port.first];
        // if (!pinmap.empty())
        //     continue; // already mapped
        pinmap.clear();
        if (is_comb_cell(cell->type) && comb_pinmap.count(port.first))
            pinmap.push_back(comb_pinmap.at(port.first)); // default comb mapping for placer purposes
        else
            pinmap.push_back(port.first); // default: assume bel pin named the same as cell pin
    }
}

void MistralImpl::assign_cell_info()
{
    ctx->assignArchInfo(); // sets flat_index
    cell_info.clear();
    cell_info.resize(ctx->cells.size());
    for (auto &cell : ctx->cells) {
        CellInfo *ci = cell.second.get();
        if (is_comb_cell(ci->type) || ci->type.in(id_MISTRAL_BUF, id_MISTRAL_MLAB))
            assign_comb_info(ci);
        else if (ci->type == id_MISTRAL_FF)
            assign_ff_info(ci);
        assign_default_pinmap(ci);
    }
}

/*
BoundingBox Arch::getRouteBoundingBox(WireId src, WireId dst) const
{
    BoundingBox bounds;
    int src_x = CycloneV::rn2x(src.node);
    int src_y = CycloneV::rn2y(src.node);
    int dst_x = CycloneV::rn2x(dst.node);
    int dst_y = CycloneV::rn2y(dst.node);
    bounds.x0 = std::min(src_x, dst_x);
    bounds.y0 = std::min(src_y, dst_y);
    bounds.x1 = std::max(src_x, dst_x);
    bounds.y1 = std::max(src_y, dst_y);
    return bounds;
}
*/

void MistralImpl::configurePlacerHeap(PlacerHeapCfg &cfg)
{
    cfg.ioBufTypes.insert(id_MISTRAL_IO);
    cfg.ioBufTypes.insert(id_MISTRAL_IB);
    cfg.ioBufTypes.insert(id_MISTRAL_OB);
    cfg.cellGroups.emplace_back();
    cfg.cellGroups.back().insert({id_MISTRAL_COMB});
    cfg.cellGroups.back().insert({id_MISTRAL_FF});

    // The Cyclone V is asymmetrical enough that it's somewhat beneficial to prefer connecting things horizontally.
    cfg.hpwl_scale_x = 1;
    cfg.hpwl_scale_y = 2;

    cfg.beta = 0.5; // TODO: find a good value of beta for sensible ALM spreading
    cfg.criticalityExponent = 7;
}

void MistralImpl::preRoute()
{
    if (cell_info.empty())
        assign_cell_info();

    lab_pre_route();

    // route_globals();
}

CellPinState MistralImpl::get_pin_state(const CellInfo *cell, IdString port) const
{
    auto fnd_cell = pin_states.find(cell->name);
    if (fnd_cell == pin_states.end())
        return PIN_SIG;
    auto fnd = fnd_cell->second.find(port);
    if (fnd != fnd_cell->second.end())
        return fnd->second;
    else
        return PIN_SIG;
}

namespace {
struct MistralArch : HimbaechelArch
{
    MistralArch() : HimbaechelArch("mistral") {};
    bool match_device(const std::string &device) override { return device.size() > 2 && device.substr(0, 2) == "5C"; }
    std::unique_ptr<HimbaechelAPI> create(const std::string &device) override
    {
        return std::make_unique<MistralImpl>();
    }
} mistralArch;
} // namespace

NEXTPNR_NAMESPACE_END
