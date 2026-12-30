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

#include "array2d.h"
#include "log.h"
#include "nextpnr.h"
#include "placer_heap.h"
#include "placer_static.h"

#define GEN_INIT_CONSTIDS
#define HIMBAECHEL_UARCH mistral
#include "mistral.h"

NEXTPNR_NAMESPACE_BEGIN

namespace mistral {

po::options_description MistralImpl::getUArchOptions()
{
    po::options_description specific("Mistral specific options");
    specific.add_options()("qsf", po::value<std::string>(), "path to QSF constraints file");
    specific.add_options()("bt", po::value<std::string>(), "bitstream in Mistral text format to write");
    specific.add_options()("compress-rbf", "generate compressed bitstream");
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

bool MistralImpl::is_dsp_cell(IdString cell_type) const
{
    return cell_type.in(id_MISTRAL_MUL9X9, id_MISTRAL_MUL18X18, id_MISTRAL_MUL27X27);
}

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
    else if (bel_type == id_MISTRAL_CLKENA)
        return is_clkbuf_cell(cell_type);
    else if (bel_type == id_MISTRAL_DSP)
        return is_dsp_cell(cell_type);
    else
        return bel_type == cell_type;
}

BelBucketId MistralImpl::getBelBucketForCellType(IdString cell_type) const
{
    if (is_comb_cell(cell_type) || cell_type == id_MISTRAL_MLAB)
        return id_MISTRAL_COMB;
    else if (is_io_cell(cell_type))
        return id_MISTRAL_IO;
    else if (is_clkbuf_cell(cell_type))
        return id_MISTRAL_CLKENA;
    else if (is_dsp_cell(cell_type))
        return id_MISTRAL_DSP;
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

bool MistralImpl::wires_connected(WireId src, WireId dst) const
{
    for (PipId pip : ctx->getPipsUphill(dst))
        if (ctx->getPipSrcWire(pip) == src)
            return ctx->getBoundPipNet(pip) != nullptr;
    return false;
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
    }
    index_control_sets();
}

void MistralImpl::configurePlacerHeap(PlacerHeapCfg &cfg)
{
    cfg.ioBufTypes.insert(id_MISTRAL_IO);
    cfg.ioBufTypes.insert(id_MISTRAL_IB);
    cfg.ioBufTypes.insert(id_MISTRAL_OB);
    cfg.cellGroups.emplace_back();
    cfg.cellGroups.back().insert({id_MISTRAL_COMB});
    cfg.cellGroups.back().insert({id_MISTRAL_FF});
    cfg.placeAllAtOnce = true;

    // The Cyclone V is asymmetrical enough that it's somewhat beneficial to prefer connecting things horizontally.
    cfg.hpwl_scale_x = 1;
    cfg.hpwl_scale_y = 2;

    cfg.beta = 0.5; // TODO: find a good value of beta for sensible ALM spreading
    cfg.criticalityExponent = 7;

    cfg.ff_bel_bucket = id_MISTRAL_FF;
    cfg.ff_control_set_groups.resize(1);
    for (int z = 0; z < 10; z++) {
        cfg.ff_control_set_groups.at(0).push_back(z * 6 + 2);
        cfg.ff_control_set_groups.at(0).push_back(z * 6 + 4);
    }
    cfg.ctrl_set_max_radius = std::vector<int>{9, 7, 5, 3, 2};

    cfg.get_cell_control_set = [this](Context *, const CellInfo *ci) {
        if (ci->type != id_MISTRAL_FF)
            return -1;
        return ff_info(ci).ctrl_set_idx;
    };
}

void MistralImpl::configurePlacerStatic(PlacerStaticCfg &cfg)
{
    cfg.hpwl_scale_x = 1;
    cfg.hpwl_scale_y = 2;

    cfg.logic_dark_nodes = true;

    cfg.glbBufTypes.insert(id_MISTRAL_CLKENA);
    {
        cfg.cell_groups.emplace_back();
        auto &comb = cfg.cell_groups.back();
        comb.name = ctx->id("COMB");
        comb.bel_area[id_MISTRAL_COMB] = StaticRect(1.0f, 0.05f);
        comb.bel_area[id_MISTRAL_MCOMB] = StaticRect(1.0f, 0.05f);

        comb.cell_area[id_MISTRAL_MLAB] = StaticRect(1.0f, 0.05f);
        comb.cell_area[id_MISTRAL_ALUT_ARITH] = StaticRect(1.0f, 0.05f);

        comb.cell_area[id_MISTRAL_BUF] = StaticRect(1.0f, 0.025f);
        comb.cell_area[id_MISTRAL_NOT] = StaticRect(1.0f, 0.025f);
        comb.cell_area[id_MISTRAL_CONST] = StaticRect(1.0f, 0.025f);

        // We limit to 42 inputs per LAB (TD congestion), so set our areas based on that
        comb.cell_area[id_MISTRAL_ALUT2] = StaticRect(1.0f, 2.f / 42.f);
        comb.cell_area[id_MISTRAL_ALUT3] = StaticRect(1.0f, 3.f / 42.f);
        comb.cell_area[id_MISTRAL_ALUT4] = StaticRect(1.0f, 4.f / 42.f);
        comb.cell_area[id_MISTRAL_ALUT5] = StaticRect(1.0f, 5.f / 42.f);
        comb.cell_area[id_MISTRAL_ALUT6] = StaticRect(1.0f, 6.f / 42.f);

        comb.spacer_rect = StaticRect(1.0f, 0.05f);
    }

    {
        cfg.cell_groups.emplace_back();
        auto &ff = cfg.cell_groups.back();
        ff.name = ctx->id("FF");

        ff.bel_area[id_MISTRAL_FF] = StaticRect(1.0f, 0.05f);
        ff.cell_area[id_MISTRAL_FF] = StaticRect(1.0f, 0.05f);

        ff.spacer_rect = StaticRect(1.0f, 0.05f);
    }

    {
        cfg.cell_groups.emplace_back();
        auto &ram = cfg.cell_groups.back();
        ram.name = ctx->id("RAM");

        ram.bel_area[id_MISTRAL_M10K] = StaticRect(1.0f, 1.0f);
        ram.cell_area[id_MISTRAL_M10K] = StaticRect(1.0f, 1.0f);
        ram.spacer_rect = StaticRect(1.0f, 1.0f);
    }

    {
        cfg.cell_groups.emplace_back();
        auto &dsp = cfg.cell_groups.back();
        dsp.name = ctx->id("DSP");

        dsp.bel_area[id_MISTRAL_DSP] = StaticRect(1.0f, 2.0f);
        dsp.cell_area[id_MISTRAL_MUL9X9] = StaticRect(1.0f, 2.0f);
        dsp.cell_area[id_MISTRAL_MUL18X18] = StaticRect(1.0f, 2.0f);
        dsp.cell_area[id_MISTRAL_MUL27X27] = StaticRect(1.0f, 2.0f);
        dsp.spacer_rect = StaticRect(1.0f, 2.0f);
    }

    cfg.use_area_scaling = true;
    cfg.scale_cell_areas = [&](Context *ctx, int iter, int width, int height, std::vector<CellAreaHandover> &cells) {
        array2d<dict<int, int> *> control_sets;
        control_sets.reset(width, height, nullptr);
        for (auto &entry : cells) {
            if (entry.group != 1)
                continue; // not a DFF
            int ix = std::min(width - 1, std::max(0, int(entry.x + 0.5)));
            int iy = std::min(height - 1, std::max(0, int(entry.y + 0.5)));
            if (!control_sets.at(ix, iy))
                control_sets.at(ix, iy) = new dict<int, int>();
            // add control set to count
            int ctrlset = ff_info(entry.base_cell).ctrl_set_idx;
            if (ctrlset == -1)
                continue;
            (*control_sets.at(ix, iy))[ctrlset] += 1;
        }
        for (auto &entry : cells) {
            if (entry.group != 1)
                continue; // not a DFF
            int ix = int(entry.x + 0.5);
            int iy = int(entry.y + 0.5);
            int ours = ff_info(entry.base_cell).ctrl_set_idx;
            if (ours == -1)
                continue;
            pool<int> unique_control_sets;
            int share = 0;
            // compute number of control sets in a 3x3 region
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    int x = (ix + dx), y = (iy + dy);
                    if (x < 0 || x >= width || y < 0 || y >= height)
                        continue;
                    if (!control_sets.at(x, y))
                        continue;
                    for (auto entry : *control_sets.at(x, y)) {
                        unique_control_sets.insert(entry.first);
                        if (entry.first == ours)
                            share += entry.second;
                    }
                }
            }
            float penalty = 0.75f + 5.0f * (float(unique_control_sets.size()) / 9.f) / float(std::max(share, 1));
            penalty = std::min(penalty, 3.0f);
            entry.area_scale = penalty;
        }
    };
}

void MistralImpl::preRoute()
{
    if (cell_info.empty())
        assign_cell_info();

    lab_pre_route();

    route_globals();
}

void MistralImpl::postRoute()
{
    const ArchArgs &args = ctx->args;
    if (args.options.count("bt"))
        write_bitstream(args.options.at("bt").as<std::string>());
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

bool MistralImpl::getClusterPlacement(ClusterId cluster, BelId root_bel,
                                      std::vector<std::pair<CellInfo *, BelId>> &placement) const
{
    CellInfo *root_cell = ctx->getClusterRootCell(cluster);
    placement.clear();
    NPNR_ASSERT(root_bel != BelId());
    Loc root_loc = ctx->getBelLocation(root_bel);
    bool abs_z_override = false;

    if (root_cell->constr_abs_z) {
        // Coerce root to absolute z constraint
        if (small_carry_chains.count(cluster) && root_loc.z >= 5 * 6) {
            NPNR_ASSERT(root_cell->constr_z == 0);
            // Also allow placing in upper half of the ALM
            root_loc.z = 5 * 6;
            abs_z_override = true;
        } else {
            root_loc.z = root_cell->constr_z;
        }
        root_bel = ctx->getBelByLocation(root_loc);
        if (root_bel == BelId() || !ctx->isValidBelForCellType(root_cell->type, root_bel))
            return false;
    }
    placement.emplace_back(root_cell, root_bel);

    for (auto child : root_cell->constr_children) {
        Loc child_loc;
        child_loc.x = root_loc.x + child->constr_x;
        child_loc.y = root_loc.y + child->constr_y;
        if (child->constr_abs_z && !abs_z_override) {
            child_loc.z = child->constr_z;
        } else if (child->type == id_MISTRAL_FF && child->constr_z == 2) {
            child_loc.z = (root_loc.z % 2 == 1) ? (root_loc.z + 3) : (root_loc.z + 2);
        } else {
            child_loc.z = root_loc.z + child->constr_z;
        }
        BelId child_bel = ctx->getBelByLocation(child_loc);
        if (child_bel == BelId() || !ctx->isValidBelForCellType(child->type, child_bel))
            return false;
        placement.emplace_back(child, child_bel);
    }
    return true;
}

namespace {
struct MistralArch : HimbaechelArch
{
    MistralArch() : HimbaechelArch("mistral") {};
    bool match_device(const std::string &device) override
    {
        return device.size() > 3 &&
               (device.substr(0, 3) == "5CE" || device.substr(0, 3) == "5CG" || device.substr(0, 3) == "5CS");
    }
    std::unique_ptr<HimbaechelAPI> create(const std::string &device) override
    {
        return std::make_unique<MistralImpl>();
    }
} mistralArch;
} // namespace

} // namespace mistral

NEXTPNR_NAMESPACE_END
