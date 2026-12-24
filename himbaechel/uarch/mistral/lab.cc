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

#include "design_utils.h"
#include "log.h"
#include "mistral.h"
#include "nextpnr.h"
#include "util.h"

NEXTPNR_NAMESPACE_BEGIN

namespace mistral {

// This file contains functions related to our custom LAB structure, including creating the LAB bels; checking the
// legality of LABs; and manipulating LUT inputs and equations

void MistralImpl::create_labs()
{
    tile_to_lab.resize(ctx->chip_info->tile_insts.ssize(), -1);
    for (BelId bel : ctx->getBels()) {
        IdString type = ctx->getBelType(bel);
        if (!type.in(id_MISTRAL_COMB, id_MISTRAL_MCOMB, id_MISTRAL_FF))
            continue;
        int &lab_idx = tile_to_lab.at(bel.tile);
        if (lab_idx == -1) {
            lab_idx = int(labs.size());
            labs.emplace_back();
        }
        auto &lab = labs.at(lab_idx);
        if (type == id_MISTRAL_MCOMB)
            lab.is_mlab = true;
        // 2 COMB, 4 FF per ALM
        int z = ctx->getBelLocation(bel).z;
        auto &alm = lab.alms.at(z / 6);
        if (type == id_MISTRAL_FF)
            alm.ff_bels.at(z % 6 - 2) = bel;
        else
            alm.lut_bels.at(z % 6) = bel;
    }

    // Pips are in same order as created in arch_gen.py
    for (auto &lab : labs) {
        for (auto &alm : lab.alms) {
            size_t out = 0;
            for (int i = 0; i < 2; i++) {
                alm.comb_out[i] = ctx->getBelPinWire(alm.lut_bels[i], id_COMBOUT);
                alm.sel_ef[i] = ctx->getBelPinWire(alm.ff_bels[i * 2], id_SDATA);
            }
            for (int i = 0; i < 4; i++) {
                alm.ff_in[i] = ctx->getBelPinWire(alm.ff_bels[i], id_DATAIN);
                for (PipId pip : ctx->getPipsDownhill(ctx->getBelPinWire(alm.ff_bels[i], id_Q)))
                    alm.mux_out.at(out++) = ctx->getPipDstWire(pip);
            }
            NPNR_ASSERT(out == alm.mux_out.size());
        }
        size_t clk = 0;
        for (PipId pip : ctx->getPipsUphill(ctx->getBelPinWire(lab.alms[0].ff_bels[0], id_CLK)))
            lab.clk_wires.at(clk++) = ctx->getPipSrcWire(pip);
        NPNR_ASSERT(clk == lab.clk_wires.size());
        // First source is dedicated routing, second is general routing
        for (PipId pip : ctx->getPipsUphill(lab.clk_wires[0]))
            lab.fabric_clk = ctx->getPipSrcWire(pip);
    }
}

// Cell handling and annotation functions
namespace {
ControlSig get_ctrlsig(const Context *ctx, const MistralImpl *uarch, const CellInfo *cell, IdString port,
                       bool explicit_const = false)
{
    ControlSig result;
    result.net = cell->getPort(port);
    if (result.net == nullptr && explicit_const) {
        // For ENA, 1 (and 0) are explicit control set choices even though they aren't routed, as "no ENA" still
        // consumes a clock+ENA pair
        CellPinState st = PIN_1;
        result.net = ctx->nets.at((st == PIN_1) ? ctx->id("$PACKER_VCC_NET") : ctx->id("$PACKER_GND_NET")).get();
    }
    result.inverted = (uarch->get_pin_state(cell, port) == PIN_INV);
    return result;
}
} // namespace

bool MistralImpl::is_comb_cell(IdString cell_type) const
{
    // Return true if a cell is a combinational cell type, to be a placed at a MISTRAL_COMB location
    switch (cell_type.index) {
    case ID_MISTRAL_ALUT6:
    case ID_MISTRAL_ALUT5:
    case ID_MISTRAL_ALUT4:
    case ID_MISTRAL_ALUT3:
    case ID_MISTRAL_ALUT2:
    case ID_MISTRAL_NOT:
    case ID_MISTRAL_CONST:
    case ID_MISTRAL_ALUT_ARITH:
        return true;
    default:
        return false;
    }
}

dict<IdString, IdString> MistralImpl::get_mlab_key(const CellInfo *cell, bool include_raddr) const
{
    dict<IdString, IdString> key;
    for (auto &port : cell->ports) {
        if (port.first.in(id_A1DATA, id_B1DATA))
            continue;
        if (!include_raddr && port.first.str(ctx).find("B1ADDR") == 0)
            continue;
        key[port.first] = port.second.net ? port.second.net->name : IdString();
    }
    if (get_pin_state(cell, id_CLK1) == PIN_INV)
        key[id_WCLK_INV] = id_Y;
    if (get_pin_state(cell, id_A1EN) == PIN_INV)
        key[id_WE_INV] = id_Y;
    return key;
}

void MistralImpl::assign_comb_info(CellInfo *cell)
{
    auto &combInfo = cell_info.at(cell->flat_index).combInfo;
    combInfo.is_carry = false;
    combInfo.is_shared = false;
    combInfo.is_extended = false;
    combInfo.carry_start = false;
    combInfo.carry_end = false;
    combInfo.chain_shared_input_count = 0;
    combInfo.mlab_group = -1;

    if (cell->type == id_MISTRAL_MLAB) {
        combInfo.wclk = get_ctrlsig(ctx, this, cell, id_CLK1);
        combInfo.we = get_ctrlsig(ctx, this, cell, id_A1EN, true);
        combInfo.lut_input_count = 5;
        combInfo.lut_bits_count = 32;
        for (int i = 0; i < 5; i++)
            combInfo.lut_in[i] = cell->getPort(ctx->idf("B1ADDR[%d]", i));
        auto key = get_mlab_key(cell);
        combInfo.mlab_group = mlab_groups(key);
        combInfo.comb_out = cell->getPort(id_B1DATA);
    } else if (cell->type == id_MISTRAL_ALUT_ARITH) {
        combInfo.is_carry = true;
        combInfo.lut_input_count = 5;
        combInfo.lut_bits_count = 32;

        // This is a special case in terms of naming
        const std::array<IdString, 5> arith_pins{id_A, id_B, id_C, id_D0, id_D1};
        {
            int i = 0;
            for (auto pin : arith_pins) {
                combInfo.lut_in[i++] = cell->getPort(pin);
            }
        }

        const NetInfo *ci = cell->getPort(id_CI);
        const NetInfo *co = cell->getPort(id_CO);

        combInfo.comb_out = cell->getPort(id_SO);
        combInfo.carry_start = (ci == nullptr) || (ci->driver.cell == nullptr);
        combInfo.carry_end = (co == nullptr) || (co->users.empty());

        // Compute cross-ALM routing sharing - only check the z=0 case inside ALMs
        if (cell->constr_z > 0 && ((cell->constr_z % 2) == 0) && ci) {
            const CellInfo *prev = ci->driver.cell;
            if (prev != nullptr) {
                for (int i = 0; i < 5; i++) {
                    const NetInfo *a = cell->getPort(arith_pins[i]);
                    if (a == nullptr)
                        continue;
                    const NetInfo *b = prev->getPort(arith_pins[i]);
                    if (a == b)
                        ++combInfo.chain_shared_input_count;
                }
            }
        }

    } else {
        combInfo.comb_out = cell->getPort(id_Q);
        combInfo.lut_input_count = 0;
        switch (cell->type.index) {
        case ID_MISTRAL_ALUT6:
            ++combInfo.lut_input_count;
            combInfo.lut_in[5] = cell->getPort(id_F);
            [[fallthrough]];
        case ID_MISTRAL_ALUT5:
            ++combInfo.lut_input_count;
            combInfo.lut_in[4] = cell->getPort(id_E);
            [[fallthrough]];
        case ID_MISTRAL_ALUT4:
            ++combInfo.lut_input_count;
            combInfo.lut_in[3] = cell->getPort(id_D);
            [[fallthrough]];
        case ID_MISTRAL_ALUT3:
            ++combInfo.lut_input_count;
            combInfo.lut_in[2] = cell->getPort(id_C);
            [[fallthrough]];
        case ID_MISTRAL_ALUT2:
            ++combInfo.lut_input_count;
            combInfo.lut_in[1] = cell->getPort(id_B);
            [[fallthrough]];
        case ID_MISTRAL_BUF: // used to route through to FFs etc
        case ID_MISTRAL_NOT: // used for inverters that map to LUTs
            ++combInfo.lut_input_count;
            combInfo.lut_in[0] = cell->getPort(id_A);
            [[fallthrough]];
        case ID_MISTRAL_CONST:
            // MISTRAL_CONST is a nextpnr-inserted cell type for 0-input, constant-generating LUTs
            break;
        default:
            log_error("unexpected combinational cell type %s\n", ctx->nameOf(cell->type));
        }
        // Note that this relationship won't hold for extended mode, when that is supported
        combInfo.lut_bits_count = (1 << combInfo.lut_input_count);
    }
    combInfo.used_lut_input_count = 0;
    for (int i = 0; i < combInfo.lut_input_count; i++)
        if (combInfo.lut_in[i])
            ++combInfo.used_lut_input_count;
}

void MistralImpl::assign_ff_info(CellInfo *cell)
{
    auto &ffInfo = cell_info.at(cell->flat_index).ffInfo;
    ffInfo.ctrlset.clk = get_ctrlsig(ctx, this, cell, id_CLK);
    ffInfo.ctrlset.ena = get_ctrlsig(ctx, this, cell, id_ENA, true);
    ffInfo.ctrlset.aclr = get_ctrlsig(ctx, this, cell, id_ACLR);
    ffInfo.ctrlset.sclr = get_ctrlsig(ctx, this, cell, id_SCLR);
    ffInfo.ctrlset.sload = get_ctrlsig(ctx, this, cell, id_SLOAD);
    // If SCLR is used, but SLOAD isn't, then it seems like we need to pretend as if SLOAD is connected GND (so set
    // [BT]SLOAD_EN inside the ALMs, and clear SLOAD_INV)
    if (ffInfo.ctrlset.sclr.net != nullptr && ffInfo.ctrlset.sload.net == nullptr) {
        ffInfo.ctrlset.sload.net = ctx->nets.at(ctx->id("$PACKER_GND_NET")).get();
        ffInfo.ctrlset.sload.inverted = false;
    }

    ffInfo.sdata = cell->getPort(id_SDATA);
    ffInfo.datain = cell->getPort(id_DATAIN);
}

// Validity checking functions
bool MistralImpl::is_alm_legal(uint32_t lab, uint8_t alm) const
{
    auto &alm_data = labs.at(lab).alms.at(alm);
    // Get cells into an array for fast access
    std::array<const CellInfo *, 2> luts{ctx->getBoundBelCell(alm_data.lut_bels[0]),
                                         ctx->getBoundBelCell(alm_data.lut_bels[1])};
    std::array<const CellInfo *, 4> ffs{
            ctx->getBoundBelCell(alm_data.ff_bels[0]), ctx->getBoundBelCell(alm_data.ff_bels[1]),
            ctx->getBoundBelCell(alm_data.ff_bels[2]), ctx->getBoundBelCell(alm_data.ff_bels[3])};
    int used_lut_bits = 0;

    int total_lut_inputs = 0;
    // TODO: for more complex modes like extended/arithmetic, it might not always be possible for any LUT input to map
    // to any of the ALM half inputs particularly shared and extended mode will need more thought and probably for this
    // to be revisited
    for (int i = 0; i < 2; i++) {
        if (!luts[i])
            continue;
        total_lut_inputs += cell_info.at(luts[i]->flat_index).combInfo.lut_input_count;
        used_lut_bits += cell_info.at(luts[i]->flat_index).combInfo.lut_bits_count;
    }
    // An ALM only has 64 bits of storage. In theory some of these cases might be legal because of overlap between the
    // two functions, but the current placer is unlikely to stumble upon these cases frequently without anything to
    // guide it, and the cost of checking them here almost certainly outweighs any marginal benefit in supporting them,
    // at least for now.
    if (used_lut_bits > 64)
        return false;

    if (total_lut_inputs > 8) {
        NPNR_ASSERT(luts[0] && luts[1]); // something has gone badly wrong if this fails!
        // Make sure that LUT inputs are not overprovisioned
        int shared_lut_inputs = 0;
        // Even though this N^2 search looks inefficient, it's unlikely a set lookup or similar is going to be much
        // better given the low N.
        for (int i = 0; i < cell_info.at(luts[1]->flat_index).combInfo.lut_input_count; i++) {
            const NetInfo *sig = cell_info.at(luts[1]->flat_index).combInfo.lut_in[i];
            for (int j = 0; j < cell_info.at(luts[0]->flat_index).combInfo.lut_input_count; j++) {
                if (sig == cell_info.at(luts[0]->flat_index).combInfo.lut_in[j]) {
                    ++shared_lut_inputs;
                    break;
                }
            }
        }
        if ((total_lut_inputs - shared_lut_inputs) > 8)
            return false;
    }

    bool carry_mode = (luts[0] && cell_info.at(luts[0]->flat_index).combInfo.is_carry) ||
                      (luts[1] && cell_info.at(luts[1]->flat_index).combInfo.is_carry);

    // No mixing of carry and non-carry
    if (luts[0] && luts[1] &&
        cell_info.at(luts[0]->flat_index).combInfo.is_carry != cell_info.at(luts[1]->flat_index).combInfo.is_carry)
        return false;

    // For each ALM half; check FF control set sharing and input routeability
    for (int i = 0; i < 2; i++) {
        // There are two ways to route from the fabric into FF data - either routing through a LUT or using the E/F
        // signals and SLOAD=1 (*PKREF*)
        bool route_thru_lut_avail = !luts[i] && !carry_mode && (total_lut_inputs < 8) && (used_lut_bits < 64);
        // E/F is available if this LUT is using 3 or fewer inputs - this is conservative and sharing can probably
        // improve this situation. (1 - i) because the F input to EF_SEL is mirrored.
        bool ef_available =
                (!luts[1 - i] || (cell_info.at(luts[1 - i]->flat_index).combInfo.used_lut_input_count <= 2));
        // Control set checking
        bool found_ff = false;

        FFControlSet ctrlset;
        for (int j = 0; j < 2; j++) {
            const CellInfo *ff = ffs[i * 2 + j];
            if (!ff)
                continue;
            if (j == 1)
                return false; // TODO: why are these FFs broken?
            if (found_ff) {
                // Two FFs in the same half with an incompatible control set
                if (ctrlset != cell_info.at(ff->flat_index).ffInfo.ctrlset)
                    return false;
            } else {
                ctrlset = cell_info.at(ff->flat_index).ffInfo.ctrlset;
            }
            // SDATA must use the E/F input
            // TODO: rare case of two FFs with the same SDATA in the same ALM half
            if (cell_info.at(ff->flat_index).ffInfo.sdata) {
                if (!ef_available)
                    return false;
                ef_available = false;
            }
            // Find a way of routing the input through fabric, if it's not driven by the LUT
            if (cell_info.at(ff->flat_index).ffInfo.datain &&
                (!luts[i] ||
                 (cell_info.at(ff->flat_index).ffInfo.datain != cell_info.at(luts[i]->flat_index).combInfo.comb_out))) {
                if (route_thru_lut_avail)
                    route_thru_lut_avail = false;
                else if (ef_available)
                    ef_available = false;
                else
                    return false;
            }
            found_ff = true;
        }
    }

    return true;
}

void MistralImpl::update_alm_input_count(uint32_t lab, uint8_t alm, BelId changed_bel, const CellInfo *new_cell)
{
    // TODO: duplication with above
    auto &alm_data = labs.at(lab).alms.at(alm);
    auto get_cell = [&](BelId bel) { return (bel == changed_bel) ? new_cell : ctx->getBoundBelCell(bel); };
    // Get cells into an array for fast access
    std::array<const CellInfo *, 2> luts{get_cell(alm_data.lut_bels[0]), get_cell(alm_data.lut_bels[1])};
    std::array<const CellInfo *, 4> ffs{get_cell(alm_data.ff_bels[0]), get_cell(alm_data.ff_bels[1]),
                                        get_cell(alm_data.ff_bels[2]), get_cell(alm_data.ff_bels[3])};
    int total_inputs = 0;
    int total_lut_inputs = 0;
    for (int i = 0; i < 2; i++) {
        if (!luts[i])
            continue;
        // MLAB that has been clustered with other MLABs (due to shared read port) costs no extra inputs
        if (cell_info.at(luts[i]->flat_index).combInfo.mlab_group != -1 && luts[i]->constr_z > 2) {
            alm_data.unique_input_count = 0;
            return;
        }

        total_lut_inputs += cell_info.at(luts[i]->flat_index).combInfo.used_lut_input_count -
                            cell_info.at(luts[i]->flat_index).combInfo.chain_shared_input_count;
    }
    int shared_lut_inputs = 0;
    if (luts[0] && luts[1]) {
        for (int i = 0; i < cell_info.at(luts[1]->flat_index).combInfo.lut_input_count; i++) {
            const NetInfo *sig = cell_info.at(luts[1]->flat_index).combInfo.lut_in[i];
            if (!sig)
                continue;
            for (int j = 0; j < cell_info.at(luts[0]->flat_index).combInfo.lut_input_count; j++) {
                if (sig == cell_info.at(luts[0]->flat_index).combInfo.lut_in[j]) {
                    ++shared_lut_inputs;
                    break;
                }
            }
            if (shared_lut_inputs >= 2 && cell_info.at(luts[0]->flat_index).combInfo.mlab_group == -1) {
                // only 2 inputs have guaranteed sharing in non-MLAB mode, without routeability based LUT permutation at
                // least
                break;
            }
        }
    }
    total_inputs = std::max(0, total_lut_inputs - shared_lut_inputs);
    for (int i = 0; i < 4; i++) {
        const CellInfo *ff = ffs[i];
        if (!ff)
            continue;
        if (cell_info.at(ff->flat_index).ffInfo.sdata)
            ++total_inputs;
        // FF input doesn't consume routing resources if driven by associated LUT
        if (cell_info.at(ff->flat_index).ffInfo.datain &&
            (!luts[i / 2] ||
             cell_info.at(ff->flat_index).ffInfo.datain != cell_info.at(luts[i / 2]->flat_index).combInfo.comb_out))
            ++total_inputs;
    }
    alm_data.unique_input_count = total_inputs;
}

bool MistralImpl::check_lab_input_count(uint32_t lab) const
{
    // There are only 46 TD signals available to route signals from general routing to the ALM input. Currently, we
    // check the total sum of ALM inputs is less than 42; 46 minus 4 FF control inputs. This is a conservative check for
    // several reasons, because LD signals are also available for feedback routing from ALM output to input, and because
    // TD signals may be shared if the same net routes to multiple ALMs. But these cases will need careful handling and
    // LUT permutation during routing to be useful; and in any event conservative LAB packing will help nextpnr's
    // currently perfunctory place and route algorithms to achieve satisfactory runtimes.
    int count = 0;
    auto &lab_data = labs.at(lab);
    for (int i = 0; i < 10; i++) {
        count += lab_data.alms.at(i).unique_input_count;
    }
    return (count <= 42);
}

bool MistralImpl::check_mlab_groups(uint32_t lab) const
{
    auto &lab_data = labs.at(lab);
    if (!lab_data.is_mlab)
        return true;
    int found_group = -2;
    for (const auto &alm_data : lab_data.alms) {
        std::array<const CellInfo *, 2> luts{ctx->getBoundBelCell(alm_data.lut_bels[0]),
                                             ctx->getBoundBelCell(alm_data.lut_bels[1])};
        for (const CellInfo *lut : luts) {
            if (!lut)
                continue;
            if (found_group == -2)
                found_group = cell_info.at(lut->flat_index).combInfo.mlab_group;
            else if (found_group != cell_info.at(lut->flat_index).combInfo.mlab_group)
                return false;
        }
    }
    if (found_group >= 0) {
        for (const auto &alm_data : lab_data.alms) {
            std::array<const CellInfo *, 4> ffs{
                    ctx->getBoundBelCell(alm_data.ff_bels[0]), ctx->getBoundBelCell(alm_data.ff_bels[1]),
                    ctx->getBoundBelCell(alm_data.ff_bels[2]), ctx->getBoundBelCell(alm_data.ff_bels[3])};
            for (const CellInfo *ff : ffs) {
                if (ff)
                    return false; // be conservative and don't allow LUTRAMs and FFs together
            }
        }
    }
    return true;
}

namespace {
bool check_assign_sig(ControlSig &sig_set, const ControlSig &sig)
{
    if (sig.net == nullptr) {
        return true;
    } else if (sig_set == sig) {
        return true;
    } else if (sig_set.net == nullptr) {
        sig_set = sig;
        return true;
    } else {
        return false;
    }
};

template <size_t N> bool check_assign_sig(std::array<ControlSig, N> &sig_set, const ControlSig &sig)
{
    if (sig.net == nullptr)
        return true;
    for (size_t i = 0; i < N; i++)
        if (sig_set[i] == sig) {
            return true;
        } else if (sig_set[i].net == nullptr) {
            sig_set[i] = sig;
            return true;
        }
    return false;
};

// DATAIN mapping rules - which LAB DATAIN signals can be used for ENA and ACLR
static constexpr std::array<int, 3> ena_datain{2, 3, 0};
static constexpr std::array<int, 2> aclr_datain{3, 2};

struct LabCtrlSetWorker
{

    ControlSig clk{}, sload{}, sclr{};
    std::array<ControlSig, 2> aclr{};
    std::array<ControlSig, 3> ena{};

    std::array<ControlSig, 4> datain{};

    bool run(const Context *ctx, const MistralImpl *uarch, uint32_t lab)
    {
        // Strictly speaking the constraint is up to 2 unique CLK and 3 CLK+ENA pairs. For now we simplify this to 1 CLK
        // and 3 ENA though.
        for (uint8_t alm = 0; alm < 10; alm++) {
            for (uint8_t i = 0; i < 4; i++) {
                const CellInfo *ff = ctx->getBoundBelCell(uarch->labs.at(lab).alms.at(alm).ff_bels.at(i));
                if (ff == nullptr)
                    continue;
                const auto &ctrlset = uarch->cell_info.at(ff->flat_index).ffInfo.ctrlset;
                if (!check_assign_sig(clk, ctrlset.clk))
                    return false;
                if (!check_assign_sig(sload, ctrlset.sload))
                    return false;
                if (!check_assign_sig(sclr, ctrlset.sclr))
                    return false;
                if (!check_assign_sig(aclr, ctrlset.aclr))
                    return false;
                if (!check_assign_sig(ena, ctrlset.ena))
                    return false;
            }
        }
        // Check for overuse of the shared, LAB-wide datain signals
        // TODO: CLK only needs DATAIN[0] if it's not global
        // if (clk.net != nullptr && !clk.net->is_global)
        if (!check_assign_sig(datain[0], clk))
            return false;
        if (!check_assign_sig(datain[1], sload))
            return false;
        if (!check_assign_sig(datain[3], sclr))
            return false;
        for (const auto &aclr_sig : aclr) {
            // Check both possibilities that ACLR can map to
            // TODO: ACLR could be global, too
            if (check_assign_sig(datain[aclr_datain[0]], aclr_sig))
                continue;
            if (check_assign_sig(datain[aclr_datain[1]], aclr_sig))
                continue;
            // Failed to find any free ACLR-capable DATAIN
            return false;
        }
        for (const auto &ena_sig : ena) {
            // Check all 3 possibilities that ACLR can map to
            // TODO: ACLR could be global, too
            if (check_assign_sig(datain[ena_datain[0]], ena_sig))
                continue;
            if (check_assign_sig(datain[ena_datain[1]], ena_sig))
                continue;
            if (check_assign_sig(datain[ena_datain[2]], ena_sig))
                continue;
            // Failed to find any free ENA-capable DATAIN
            return false;
        }
        return true;
    }
};

}; // namespace

bool MistralImpl::is_lab_ctrlset_legal(uint32_t lab) const
{
    LabCtrlSetWorker worker;
    return worker.run(ctx, this, lab);
}

void MistralImpl::lab_pre_route()
{
    log_info("Preparing LABs for routing...\n");
    for (uint32_t lab = 0; lab < labs.size(); lab++) {
        assign_control_sets(lab);
        for (uint8_t alm = 0; alm < 10; alm++) {
            reassign_alm_inputs(lab, alm);
        }
    }
}

void MistralImpl::assign_control_sets(uint32_t lab)
{
    // Set up reservations for checkPipAvail for control set signals
    // This will be needed because clock and CE are routed together and must be kept together, there isn't free choice
    // e.g. CLK0 & ENA0 must be use for one control set, and CLK1 & ENA1 for another, they can't be mixed and matched
    // Similarly for how inverted & noninverted variants must be kept separate
    LabCtrlSetWorker worker;
    bool legal = worker.run(ctx, this, lab);
    NPNR_ASSERT(legal);
    auto &lab_data = labs.at(lab);

    for (int j = 0; j < 2; j++) {
        lab_data.aclr_used[j] = false;
    }

    for (uint8_t alm = 0; alm < 10; alm++) {
        auto &alm_data = lab_data.alms.at(alm);
        if (lab_data.is_mlab) {
            for (uint8_t i = 0; i < 2; i++) {
                BelId lut_bel = alm_data.lut_bels.at(i);
                const CellInfo *lut = ctx->getBoundBelCell(lut_bel);
                if (!lut || cell_info.at(lut->flat_index).combInfo.mlab_group == -1)
                    continue;
                WireId wclk_wire = ctx->getBelPinWire(lut_bel, id_WCLK);
                WireId we_wire = ctx->getBelPinWire(lut_bel, id_WE);
                // Force use of CLK0/ENA0 for LUTRAMs. Might have to revisit if we ever support packing LUTRAMs and FFs
                reserve_route(lab, wclk_wire, 0);
                reserve_route(lab, we_wire, 0);
            }
        }
        for (uint8_t i = 0; i < 4; i++) {
            BelId ff_bel = alm_data.ff_bels.at(i);
            const CellInfo *ff = ctx->getBoundBelCell(ff_bel);
            if (ff == nullptr)
                continue;
            ControlSig ena_sig = cell_info.at(ff->flat_index).ffInfo.ctrlset.ena;
            WireId clk_wire = ctx->getBelPinWire(ff_bel, id_CLK);
            WireId ena_wire = ctx->getBelPinWire(ff_bel, id_ENA);
            for (int j = 0; j < 3; j++) {
                if (ena_sig == worker.datain[ena_datain[j]]) {
                    if (ctx->debug) {
                        log_info("Assigned CLK/ENA set %d to FF %s (%s)\n", j, ctx->nameOf(ff), ctx->nameOfBel(ff_bel));
                    }
                    // TODO: lock clock according to ENA choice, too, when we support two clocks per ALM
                    reserve_route(lab, clk_wire, 0);
                    reserve_route(lab, ena_wire, j);
                    alm_data.clk_ena_idx[i / 2] = j;
                    break;
                }
            }
            ControlSig aclr_sig = cell_info.at(ff->flat_index).ffInfo.ctrlset.aclr;
            WireId aclr_wire = ctx->getBelPinWire(ff_bel, id_ACLR);
            for (int j = 0; j < 2; j++) {
                // TODO: could be global ACLR, too
                if (aclr_sig == worker.datain[aclr_datain[j]]) {
                    if (ctx->debug) {
                        log_info("Assigned ACLR set %d to FF %s (%s)\n", i, ctx->nameOf(ff), ctx->nameOfBel(ff_bel));
                    }
                    reserve_route(lab, aclr_wire, j);
                    lab_data.aclr_used[j] = (aclr_sig.net != nullptr);
                    alm_data.aclr_idx[i / 2] = j;
                    break;
                }
            }
        }
    }
}

namespace {
// Gets the name of logical LUT pin i for a given cell
static IdString get_lut_pin(CellInfo *cell, int i)
{
    const std::array<IdString, 6> log_pins{id_A, id_B, id_C, id_D, id_E, id_F};
    const std::array<IdString, 5> log_pins_arith{id_A, id_B, id_C, id_D0, id_D1};
    return (cell->type == id_MISTRAL_ALUT_ARITH) ? log_pins_arith.at(i) : log_pins.at(i);
}

static void assign_lut6_inputs(CellInfo *cell, int lut)
{
    std::array<IdString, 6> phys_pins{id_A, id_B, id_C, id_D, (lut == 1) ? id_E1 : id_E0, (lut == 1) ? id_F1 : id_F0};
    int phys_idx = 0;
    for (int i = 0; i < 6; i++) {
        IdString log = get_lut_pin(cell, i);
        if (!cell->ports.count(log) || cell->ports.at(log).net == nullptr)
            continue;
        cell->cell_bel_pins[log].clear();
        cell->cell_bel_pins[log].push_back(phys_pins.at(phys_idx++));
    }
}

static void assign_mlab_inputs(Context *ctx, CellInfo *cell, int lut)
{
    cell->cell_bel_pins[id_CLK1] = {id_WCLK};
    cell->cell_bel_pins[id_A1EN] = {id_WE};
    cell->cell_bel_pins[id_A1DATA] = {(lut == 1) ? id_E1 : id_E0};
    cell->cell_bel_pins[id_B1DATA] = {id_COMBOUT};
    cell->cell_bel_pins[id_A1EN] = {id_WE};

    std::array<IdString, 6> raddr_pins{id_A, id_B, id_C, id_D, id_F0};
    for (int i = 0; i < 5; i++) {
        cell->cell_bel_pins[ctx->idf("A1ADDR[%d]", i)] = {ctx->idf("WA%d", i)};
        cell->cell_bel_pins[ctx->idf("B1ADDR[%d]", i)] = {raddr_pins.at(i)};
    }
}

} // namespace

void MistralImpl::reassign_alm_inputs(uint32_t lab, uint8_t alm)
{
    // Based on the usage of LUTs inside the ALM, set up cell-bel pin map for the combinational cells in the ALM
    // so that each physical bel pin is only used for one net; and the logical functions can be implemented correctly.
    // This function should also insert route-through LUTs to legalise flipflop inputs as needed.
    auto &alm_data = labs.at(lab).alms.at(alm);
    alm_data.l6_mode = false;
    alm_data.carry_mode = false;
    std::array<CellInfo *, 2> luts{ctx->getBoundBelCell(alm_data.lut_bels[0]),
                                   ctx->getBoundBelCell(alm_data.lut_bels[1])};
    std::array<CellInfo *, 4> ffs{ctx->getBoundBelCell(alm_data.ff_bels[0]), ctx->getBoundBelCell(alm_data.ff_bels[1]),
                                  ctx->getBoundBelCell(alm_data.ff_bels[2]), ctx->getBoundBelCell(alm_data.ff_bels[3])};

    bool found_mlab = false;
    for (int i = 0; i < 2; i++) {
        // Currently we treat LUT6s and MLABs as a special case, as they never share inputs or have fixed mappings
        if (!luts[i])
            continue;
        if (cell_info.at(luts[i]->flat_index).combInfo.is_carry)
            alm_data.carry_mode = true;
        if (luts[i]->type != id_MISTRAL_MLAB)
            luts[i]->cell_bel_pins[(luts[i]->type == id_MISTRAL_ALUT_ARITH) ? id_SO : id_Q] = {id_COMBOUT};
        if (luts[i]->type == id_MISTRAL_ALUT6) {
            alm_data.l6_mode = true;
            NPNR_ASSERT(luts[1 - i] == nullptr); // only allow one LUT6 per ALM and no other LUTs
            assign_lut6_inputs(luts[i], i);
        } else if (luts[i]->type == id_MISTRAL_MLAB) {
            found_mlab = true;
            assign_mlab_inputs(ctx, luts[i], i);
        }
    }

    if (!alm_data.l6_mode && !found_mlab) {
        // In L5 mode; which is what we use in this case
        //  - A and B are shared
        //  - C, E0, and F0 are exclusive to the top LUT5 secion
        //  - D, E1, and F1 are exclusive to the bottom LUT5 section
        // First find up to two shared inputs
        dict<IdString, int> shared_nets;
        if (luts[0] && luts[1]) {
            for (int i = 0; i < cell_info.at(luts[0]->flat_index).combInfo.lut_input_count; i++) {
                for (int j = 0; j < cell_info.at(luts[1]->flat_index).combInfo.lut_input_count; j++) {
                    if (cell_info.at(luts[0]->flat_index).combInfo.lut_in[i] == nullptr)
                        continue;
                    if (cell_info.at(luts[0]->flat_index).combInfo.lut_in[i] !=
                        cell_info.at(luts[1]->flat_index).combInfo.lut_in[j])
                        continue;
                    IdString net = cell_info.at(luts[0]->flat_index).combInfo.lut_in[i]->name;
                    if (shared_nets.count(net))
                        continue;
                    int idx = int(shared_nets.size());
                    shared_nets[net] = idx;
                    if (shared_nets.size() >= 2)
                        goto shared_search_done;
                }
            }
        shared_search_done:;
        }
        // A and B can be used for half-specific nets if not assigned to shared nets
        bool a_avail = shared_nets.size() == 0, b_avail = shared_nets.size() <= 1;
        // Do the actual port assignment
        for (int i = 0; i < 2; i++) {
            if (!luts[i])
                continue;
            // Work out which physical ports are available
            std::vector<IdString> avail_phys_ports;
            // D/C always available and dedicated to the half, in L5 mode
            avail_phys_ports.push_back((i == 1) ? id_D : id_C);
            // In arithmetic mode, Ei can only be used for D0 and Fi can only be used for D1
            // otherwise, these are general and dedicated to one half
            if (!cell_info.at(luts[i]->flat_index).combInfo.is_carry) {
                avail_phys_ports.push_back((i == 1) ? id_E1 : id_E0);
                avail_phys_ports.push_back((i == 1) ? id_F1 : id_F0);
            }
            // A and B might be used for shared signals, or already used by the other half
            if (b_avail)
                avail_phys_ports.push_back(id_B);
            if (a_avail)
                avail_phys_ports.push_back(id_A);
            int phys_idx = 0;

            for (int j = 0; j < cell_info.at(luts[i]->flat_index).combInfo.lut_input_count; j++) {
                IdString log = get_lut_pin(luts[i], j);
                auto &bel_pins = luts[i]->cell_bel_pins[log];
                bel_pins.clear();

                NetInfo *net = luts[i]->getPort(log);
                if (net == nullptr) {
                    // Disconnected inputs don't need to be allocated a pin, because the router won't be routing these
                    continue;
                } else if (shared_nets.count(net->name)) {
                    // This pin is to be allocated one of the shared nets
                    bel_pins.push_back(shared_nets.at(net->name) ? id_B : id_A);
                } else if (log == id_D0) {
                    // Arithmetic
                    bel_pins.push_back((i == 1) ? id_E1 : id_E0); // reserved
                } else if (log == id_D1) {
                    bel_pins.push_back((i == 1) ? id_F1 : id_F0); // reserved
                } else {
                    // Allocate from the general pool of available physical pins
                    IdString phys = avail_phys_ports.at(phys_idx++);
                    bel_pins.push_back(phys);
                    // Mark A/B unavailable for the other LUT, if needed
                    if (phys == id_A)
                        a_avail = false;
                    else if (phys == id_B)
                        b_avail = false;
                }
            }
        }
    }

    // FF route-through insertion
    for (int i = 0; i < 2; i++) {
        // FF route-through will never be inserted if LUT is used
        if (luts[i])
            continue;
        for (int j = 0; j < 2; j++) {
            CellInfo *ff = ffs[i * 2 + j];
            if (!ff || !cell_info.at(ff->flat_index).ffInfo.datain || alm_data.l6_mode || alm_data.carry_mode)
                continue;
            CellInfo *rt_lut = ctx->createCell(ctx->idf("%s$ROUTETHRU", ctx->nameOf(ff)), id_MISTRAL_BUF);
            rt_lut->addInput(id_A);
            rt_lut->addOutput(id_Q);
            // Disconnect the original data input to the FF, and connect it to the route-thru LUT instead
            NetInfo *datain = ff->getPort(id_DATAIN);
            ff->disconnectPort(id_DATAIN);
            rt_lut->connectPort(id_A, datain);
            rt_lut->connectPorts(id_Q, ff, id_DATAIN);
            // Assign route-thru LUT physical ports, input goes to the first half-specific input
            rt_lut->cell_bel_pins[id_A].push_back(i ? id_D : id_C);
            rt_lut->cell_bel_pins[id_Q].push_back(id_COMBOUT);
            rt_lut->flat_index = int(cell_info.size());
            cell_info.emplace_back();
            assign_comb_info(rt_lut);
            // Place the route-thru LUT at the relevant combinational bel
            ctx->bindBel(alm_data.lut_bels[i], rt_lut, STRENGTH_STRONG);
            break;
        }
    }

    // TODO: in the future, as well as the reassignment here we will also have pseudo PIPs in front of the ALM so that
    // the router can permute LUTs for routeability; too. Here we will need to lock out some of those PIPs depending on
    // the usage of the ALM, as not all inputs are always interchangeable.
    // Get cells into an array for fast access
}

namespace {
// gets the value of the ith LUT init property of a given cell
uint64_t get_lut_init(const CellInfo *cell, int i)
{
    if (cell->type == id_MISTRAL_NOT) {
        return 1;
    } else if (cell->type == id_MISTRAL_BUF) {
        return 2;
    } else {
        IdString prop;
        if (cell->type == id_MISTRAL_ALUT_ARITH)
            prop = (i == 1) ? id_LUT1 : id_LUT0;
        else
            prop = id_LUT;
        auto fnd = cell->params.find(prop);
        if (fnd == cell->params.end())
            return 0;
        else
            return fnd->second.as_int64();
    }
}
// gets the state of a physical pin when evaluating the a given bit of LUT init for
bool get_phys_pin_val(bool l6_mode, bool arith_mode, int bit, IdString pin)
{
    switch (pin.index) {
    case ID_A:
        return (bit >> 0) & 0x1;
    case ID_B:
        return (bit >> 1) & 0x1;
    case ID_C:
        return (l6_mode && bit >= 32) ? ((bit >> 3) & 0x1) : ((bit >> 2) & 0x1);
    case ID_D:
        return (l6_mode && bit < 32) ? ((bit >> 3) & 0x1) : ((bit >> 2) & 0x1);
    case ID_E0:
    case ID_E1:
        return l6_mode ? ((bit >> 5) & 0x1) : ((bit >> 3) & 0x1);
    case ID_F0:
    case ID_F1:
        return arith_mode ? ((bit >> 3) & 0x1) : ((bit >> 4) & 0x1);
    default:
        NPNR_ASSERT_FALSE("unknown physical pin!");
    }
}

static const std::array<int, 64> mlab_permute = {0,  1,  4,  5,  8,  9,  12, 13, 29, 28, 25, 24, 21, 20, 17, 16,
                                                 2,  3,  6,  7,  10, 11, 14, 15, 31, 30, 27, 26, 23, 22, 19, 18,
                                                 32, 33, 36, 37, 40, 41, 44, 45, 61, 60, 57, 56, 53, 52, 49, 48,
                                                 34, 35, 38, 39, 42, 43, 46, 47, 63, 62, 59, 58, 55, 54, 51, 50};

// MLABs have permuted init values in hardware, we need to correct for this
uint64_t permute_mlab_init(uint64_t orig)
{
    uint64_t result = 0;
    for (int i = 0; i < 64; i++) {
        if ((orig >> uint64_t(i)) & 0x1) {
            result |= (uint64_t(1) << uint64_t(mlab_permute.at(i)));
        }
    }
    return result;
}

} // namespace

uint64_t MistralImpl::compute_lut_mask(uint32_t lab, uint8_t alm)
{
    uint64_t mask = 0;
    auto &alm_data = labs.at(lab).alms.at(alm);
    std::array<CellInfo *, 2> luts{ctx->getBoundBelCell(alm_data.lut_bels[0]),
                                   ctx->getBoundBelCell(alm_data.lut_bels[1])};

    for (int i = 0; i < 2; i++) {
        CellInfo *lut = luts[i];
        if (!lut)
            continue;
        int offset = ((i == 1) && !alm_data.l6_mode) ? 32 : 0;
        bool arith = cell_info.at(lut->flat_index).combInfo.is_carry;
        for (int j = 0; j < (alm_data.l6_mode ? 64 : 32); j++) {
            // Evaluate LUT function at this point
            uint64_t init = get_lut_init(lut, (arith && j >= 16) ? 1 : 0);

            int index = 0;
            for (int k = 0; k < cell_info.at(lut->flat_index).combInfo.lut_input_count; k++) {
                IdString log_pin = get_lut_pin(lut, k);
                int init_idx = k;
                if (arith) {
                    // D0 only affects lower half; D1 upper half
                    if (k == 3 && j >= 16)
                        continue;
                    if (k == 4) {
                        if (j < 16)
                            continue;
                        else
                            init_idx = 3;
                    }
                }
                CellPinState state = get_pin_state(lut, log_pin);
                if (state == PIN_0) {
                    continue;
                } else if (state == PIN_1) {
                    index |= (1 << init_idx);
                    continue;
                }
                // Ignore if no associated physical pin
                if (lut->getPort(log_pin) == nullptr || lut->cell_bel_pins.at(log_pin).empty())
                    continue;
                // ALM inputs appear to be inverted by default (TODO: check!)
                // so only invert if an inverter has _not_ been folded into the pin
                bool inverted = (state != PIN_INV);
                // Depermute physical pin
                IdString phys_pin = lut->cell_bel_pins.at(log_pin).at(0);
                if (get_phys_pin_val(alm_data.l6_mode, arith, j, phys_pin) != inverted)
                    index |= (1 << init_idx);
            }
            if ((init >> index) & 0x1) {
                mask |= (1ULL << uint64_t(j + offset));
            }
        }
    }

    // TODO: always inverted, or just certain paths?
    mask = ~mask;

    if (labs.at(lab).is_mlab)
        mask = permute_mlab_init(mask);

#if 1
    if (ctx->debug) {
        Loc loc = ctx->getBelLocation(alm_data.lut_bels[0]);
        log("ALM %03d.%03d.%d\n", loc.x, loc.y, alm);
        for (int i = 0; i < 2; i++) {
            log("    LUT%d: ", i);
            if (luts[i]) {
                log("%s:%s", ctx->nameOf(luts[i]), ctx->nameOf(luts[i]->type));
                for (auto &port : luts[i]->ports) {
                    if (port.second.type != PORT_IN)
                        continue;
                    log(" %s:", ctx->nameOf(port.first));
                    CellPinState state = get_pin_state(luts[i], port.first);
                    if (state == PIN_0)
                        log("0");
                    else if (state == PIN_1)
                        log("1");
                    else if (state == PIN_INV)
                        log("~");
                    for (auto bp : luts[i]->cell_bel_pins.at(port.first))
                        log("%s", ctx->nameOf(bp));
                }
            } else {
                log("<null>");
            }
            log("\n");
        }
        log("INIT: %016lx\n", mask);
        log("\n");
    }
#endif

    return mask;
}

} // namespace mistral

NEXTPNR_NAMESPACE_END
