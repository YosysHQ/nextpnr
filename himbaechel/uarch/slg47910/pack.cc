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

// Map the synthesized logic and distributed memory to SLG47910 cells.
// Group the cells that need dedicated connections or share slice inputs into clusters.

#include <algorithm>

#include "log.h"
#include "slg47910.h"
#include "util.h"

NEXTPNR_NAMESPACE_BEGIN

namespace slg47910 {

// With I0 as the only input, INIT bits 0 and 1 give the outputs for low and high.
constexpr uint64_t INVERTER_INIT = 0x1;
constexpr uint64_t BUFFER_INIT = 0x2;
constexpr int LUT5_INPUTS = 5;
constexpr int LUT5_INIT_BITS = 1 << LUT5_INPUTS;
constexpr uint64_t LUT5_INIT_MASK = (1ULL << LUT5_INIT_BITS) - 1;

namespace {

struct CarryBit
{
    NetInfo *propagate;
    NetInfo *generate;
    NetInfo *sum;
    NetInfo *carry_out;
};

struct CarrySegment
{
    std::vector<CarryBit> bits;
    int initial_carry;
};

} // namespace

void SlgImpl::pack_luts()
{
    for (auto &[name, cell] : ctx->cells) {
        const bool is_lut = cell->type.in(id_LUT1, id_LUT2, id_LUT3, id_LUT4, id_LUT5, id_LUT6, id_INV);

        if (!is_lut)
            continue;

        bool has_single_input = cell->type.in(id_INV, id_LUT1);
        bool uses_lut5_mode = cell->type != id_LUT6;
        bool is_inverter = cell->type == id_INV;
        auto init = cell->params.find(id_INIT);

        cell->type = id_SLG_LUT;
        const bool has_init = init != cell->params.end();
        if (is_inverter)
            cell->params[id_INIT] = Property(INVERTER_INIT, LUT_INIT_BITS);
        else if (has_init)
            cell->params[id_INIT] = Property(uint64_t(init->second.as_int64()), LUT_INIT_BITS);

        // A LUT6 can use LUT5 mode if both halves have the same truth table.
        const bool can_reduce_lut6 = !uses_lut5_mode && has_init;
        if (can_reduce_lut6) {
            uint64_t truth_table = uint64_t(init->second.as_int64());
            uses_lut5_mode = (truth_table >> LUT5_INIT_BITS) == (truth_table & LUT5_INIT_MASK);
        }

        cell->params[id_LUT_MODE] = uses_lut5_mode ? Property("LUT5") : Property("LUT6");
        const bool has_generic_input = has_single_input && cell->ports.count(id_I) != 0;
        if (has_generic_input)
            cell->renamePort(id_I, id_I0);

        const bool has_inverter_input = has_single_input && cell->ports.count(id_A) != 0;
        if (has_inverter_input)
            cell->renamePort(id_A, id_I0);
    }
}

// Implement IS_D_INVERTED with a LUT because the FF cannot invert D.
void SlgImpl::pack_ffs()
{
    NewCells new_cells;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_rising_edge_ff = cell->type.in(id_FDRE, id_FDSE, id_FDCE, id_FDPE);
        const bool is_falling_edge_ff = cell->type.in(id_FDRE_1, id_FDSE_1, id_FDCE_1, id_FDPE_1);
        const bool is_supported_ff = is_rising_edge_ff || is_falling_edge_ff;
        if (!is_supported_ff)
            continue;

        if (is_falling_edge_ff) {
            cell->params[id_IS_C_INVERTED] = Property(1);

            const bool has_sync_reset = cell->type == id_FDRE_1;
            const bool has_sync_set = cell->type == id_FDSE_1;
            const bool has_async_clear = cell->type == id_FDCE_1;
            const bool has_async_preset = cell->type == id_FDPE_1;
            if (has_sync_reset)
                cell->type = id_FDRE;
            else if (has_sync_set)
                cell->type = id_FDSE;
            else if (has_async_clear)
                cell->type = id_FDCE;
            else if (has_async_preset)
                cell->type = id_FDPE;
        }

        const bool needs_data_inverter = param(cell.get(), id_IS_D_INVERTED) != 0;
        if (needs_data_inverter) {
            NetInfo *data_input = cell->getPort(id_D);

            const IdString inverter_name = ctx->idf("%s$dinv", name.c_str(ctx));
            auto lut = std::make_unique<CellInfo>(ctx, inverter_name, id_SLG_LUT);
            lut->params[id_INIT] = Property(INVERTER_INIT, LUT_INIT_BITS);
            lut->params[id_LUT_MODE] = Property("LUT5");

            const IdString inverted_net_name = ctx->idf("%s$dinv_o", name.c_str(ctx));
            NetInfo *inverted = ctx->createNet(inverted_net_name);
            lut->addInput(id_I0);
            lut->addOutput(id_O);

            const bool has_data_input = data_input != nullptr;
            if (has_data_input) {
                cell->disconnectPort(id_D);
                lut->connectPort(id_I0, data_input);
            }

            lut->connectPort(id_O, inverted);
            cell->connectPort(id_D, inverted);
            cell->params.erase(id_IS_D_INVERTED);

            new_cells.push_back(std::move(lut));
        }

        cell->params[id_FF_TYPE] = Property(cell->type.str(ctx));
        cell->type = id_SLG_FF;

        const bool has_clock_port = cell->ports.count(id_C) != 0;
        if (has_clock_port)
            cell->renamePort(id_C, id_CLK);

        // Map all set and reset variants to the R pin.
        for (IdString reset_port : {id_S, id_CLR, id_PRE}) {
            const bool has_reset_port = cell->ports.count(reset_port) != 0;
            if (has_reset_port)
                cell->renamePort(reset_port, id_R);
        }

        // Select the constant values locally through MUX_CE and MUX_SR to avoid routing them.
        auto fold_control = [&](IdString port, const char *allowed_level, const char *invalid_level,
                                const char *parameter_name) {
            NetInfo *net = cell->getPort(port);

            const bool has_connection = net != nullptr;
            const CellInfo *driver = has_connection ? net->driver.cell : nullptr;
            const bool has_driver = driver != nullptr;
            if (!has_driver)
                return;

            const bool blocks_operation = driver->type == ctx->id(invalid_level);
            if (blocks_operation)
                log_error("slg47910: %s holds its %s at %s: a flip-flop that "
                          "never runs or is always reset is not supported\n",
                          name.c_str(ctx), port.c_str(ctx), invalid_level);

            const bool can_fold_control = driver->type == ctx->id(allowed_level);
            if (can_fold_control) {
                cell->disconnectPort(port);
                cell->params[ctx->id(parameter_name)] = Property(std::string("$PACKER_") + allowed_level);
            }
        };

        fold_control(id_CE, "VCC", "GND", "CE_CONST");
        fold_control(id_R, "GND", "VCC", "R_CONST");
    }

    for (auto &cell : new_cells) {
        ctx->cells[cell->name] = std::move(cell);
    }
}

static CellInfo *unclustered_lut_driver(const NetInfo *net)
{
    const bool has_no_lut_output = !net || net->driver.port != id_O;
    if (has_no_lut_output)
        return nullptr;

    CellInfo *driver = net->driver.cell;
    const bool is_available = driver && driver->type == id_SLG_LUT && driver->cluster == ClusterId();

    return is_available ? driver : nullptr;
}

// Cluster each FF with its driving LUT to use the dedicated D path.
// Other signals use XI, and a constant D needs its own LUT.
void SlgImpl::pair_ffs()
{
    NewCells new_cells;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_flipflop = cell->type == id_SLG_FF;
        if (!is_flipflop)
            continue;
        NetInfo *data_input = cell->getPort(id_D);

        const bool has_data_input = data_input != nullptr;
        if (!has_data_input)
            continue;

        const CellInfo *driver = data_input->driver.cell;
        const bool is_constant = driver && driver->type.in(id_VCC, id_GND);
        CellInfo *lut = unclustered_lut_driver(data_input);
        const bool needs_routed_data = !is_constant && !lut;
        if (needs_routed_data)
            continue;

        if (is_constant) {
            const IdString buffer_name = ctx->idf("%s$buf", name.c_str(ctx));
            auto buffer_lut = std::make_unique<CellInfo>(ctx, buffer_name, id_SLG_LUT);
            buffer_lut->params[id_INIT] = Property(BUFFER_INIT, LUT_INIT_BITS);
            buffer_lut->params[id_LUT_MODE] = Property("LUT5");

            const IdString buffer_net_name = ctx->idf("%s$buf_o", name.c_str(ctx));
            NetInfo *buffer_output = ctx->createNet(buffer_net_name);
            buffer_lut->addInput(id_I0);
            buffer_lut->addOutput(id_O);
            cell->disconnectPort(id_D);
            buffer_lut->connectPort(id_I0, data_input);
            buffer_lut->connectPort(id_O, buffer_output);
            cell->connectPort(id_D, buffer_output);
            lut = buffer_lut.get();

            new_cells.push_back(std::move(buffer_lut));
        }

        lut->cluster = lut->name;
        lut->constr_abs_z = false;
        lut->constr_z = 0;

        cell->cluster = lut->name;
        cell->constr_abs_z = false;
        cell->constr_z = FF_Z;
        lut->constr_children.push_back(cell.get());
    }

    for (auto &cell : new_cells) {
        ctx->cells[cell->name] = std::move(cell);
    }

    log_info("slg47910: %zu flip-flops hold a constant D in a LUT of their own\n", new_cells.size());
}

// Pack a CARRY4 chain into one column, one SLG_CARRY per slice.
// The LUT drives P from S, and DI drives G through XI or a local constant.
// Cluster the chain with its LUTs and any FFs that exclusively consume a sum.
void SlgImpl::pack_carry()
{
    constexpr int CARRY4_WIDTH = 4;

    auto bus = [&](CellInfo *cell, const char *port, int i) { return cell->getPort(ctx->idf("%s[%d]", port, i)); };

    // Return -1 for a signal and 0 for an unconnected input.
    auto constant = [&](const NetInfo *net) {
        const bool has_connection = net != nullptr;
        if (!has_connection)
            return 0;

        const CellInfo *driver = net->driver.cell;
        const bool is_ground = driver && driver->type == id_GND;
        if (is_ground)
            return 0;

        const bool is_supply = driver && driver->type == id_VCC;
        if (is_supply)
            return 1;

        return -1;
    };

    std::vector<CellInfo *> carry_cells;
    std::map<CellInfo *, CellInfo *> next_carry;
    std::set<CellInfo *> has_predecessor;

    for (auto &[name, cell] : ctx->cells) {
        const bool is_carry4 = cell->type == id_CARRY4;
        if (is_carry4)
            carry_cells.push_back(cell.get());
    }

    for (CellInfo *carry_cell : carry_cells) {
        const NetInfo *carry_input = carry_cell->getPort(id_CI);

        const bool continues_chain = carry_input && carry_input->driver.cell &&
                                     carry_input->driver.cell->type == id_CARRY4 &&
                                     carry_input->driver.port == ctx->id("CO[3]");

        if (continues_chain) {
            next_carry[carry_input->driver.cell] = carry_cell;
            has_predecessor.insert(carry_cell);
        }
    }

    int chain_count = 0;
    for (CellInfo *head : carry_cells) {
        const bool continues_chain = has_predecessor.count(head) != 0;
        if (continues_chain)
            continue;

        // The first carry input is CI OR CYINIT.
        NetInfo *carry_input = head->getPort(id_CI);
        NetInfo *carry_init = head->getPort(id_CYINIT);
        int initial_carry = constant(carry_input);
        int cyinit_value = constant(carry_init);
        NetInfo *carry_in = nullptr;

        const bool is_carry_forced_high = initial_carry == 1 || cyinit_value == 1;
        const bool is_carry_input_routed = initial_carry == -1;
        const bool is_cyinit_routed = cyinit_value == -1;
        const bool has_conflicting_inputs = is_carry_input_routed && is_cyinit_routed;
        const bool has_routed_input = is_carry_input_routed || is_cyinit_routed;

        if (is_carry_forced_high) {
            initial_carry = 1;
        } else if (has_conflicting_inputs) {
            log_error("slg47910: %s takes a carry in on CI and on CYINIT\n", head->name.c_str(ctx));
        } else if (has_routed_input) {
            carry_in = is_carry_input_routed ? carry_input : carry_init;
            initial_carry = 0;
        }

        std::vector<CarryBit> bits;

        // A fabric carry enters the chain through an extra bit with P = 0.
        const bool has_fabric_carry = carry_in != nullptr;
        if (has_fabric_carry)
            bits.push_back({nullptr, carry_in, nullptr, nullptr});

        for (CellInfo *carry_cell = head; carry_cell;) {
            for (int i = 0; i < CARRY4_WIDTH; i++) {
                bits.push_back({bus(carry_cell, "S", i), bus(carry_cell, "DI", i), bus(carry_cell, "O", i),
                                bus(carry_cell, "CO", i)});
            }

            for (auto port : std::vector<IdString>{id_CI, id_CYINIT}) {
                carry_cell->disconnectPort(port);
            }

            for (int i = 0; i < CARRY4_WIDTH; i++)
                for (const char *port : {"S", "DI", "O", "CO"})
                    carry_cell->disconnectPort(ctx->idf("%s[%d]", port, i));

            const bool has_next_cell = next_carry.count(carry_cell) != 0;
            carry_cell = has_next_cell ? next_carry.at(carry_cell) : nullptr;
        }

        // Drop the unused bits at the end of the carry chain.
        auto has_users = [](const NetInfo *net) { return net != nullptr && net->users.entries() > 0; };

        while (!bits.empty() && !has_users(bits.back().sum) && !has_users(bits.back().carry_out))
            bits.pop_back();

        const bool is_unused_chain = bits.empty();
        if (is_unused_chain)
            continue;

        // Sum and carry share one xMUX output.
        // If both feed the fabric, split the chain.
        // Use a P=0 bit to expose CO to the next segment.
        std::vector<CarrySegment> subchains;
        {
            std::vector<CarryBit> current_bits;
            int segment_initial_carry = initial_carry;
            for (size_t i = 0; i < bits.size(); i++) {
                current_bits.push_back(bits[i]);

                const bool needs_split = i + 1 < bits.size() && has_users(bits[i].sum) && has_users(bits[i].carry_out);

                if (needs_split) {
                    NetInfo *split_carry = bits[i].carry_out;
                    current_bits.back().carry_out = nullptr;
                    current_bits.push_back({nullptr, nullptr, split_carry, nullptr});
                    subchains.push_back({std::move(current_bits), segment_initial_carry});

                    current_bits.clear();
                    current_bits.push_back({nullptr, split_carry, nullptr, nullptr});
                    segment_initial_carry = 0;
                }
            }

            const bool has_remaining_bits = !current_bits.empty();
            if (has_remaining_bits) {
                const bool needs_extra_output =
                        has_users(current_bits.back().sum) && has_users(current_bits.back().carry_out);

                if (needs_extra_output) {
                    current_bits.push_back({nullptr, nullptr, current_bits.back().carry_out, nullptr});
                    current_bits[current_bits.size() - 2].carry_out = nullptr;
                }

                subchains.push_back({std::move(current_bits), segment_initial_carry});
            }
        }

        for (auto &segment : subchains) {

            std::vector<CarryBit> &segment_bits = segment.bits;
            int segment_carry = segment.initial_carry;

            const bool exceeds_column_height = segment_bits.size() > MAX_CARRY_BITS;
            if (exceeds_column_height)
                log_error("slg47910: the carry chain from %s is %zu bits "
                          "long: a column holds %d\n",
                          head->name.c_str(ctx), segment_bits.size(), MAX_CARRY_BITS);

            chain_count++;
            CellInfo *root = nullptr;
            NetInfo *carry_net = nullptr;
            std::vector<CellInfo *> luts;
            std::vector<CellInfo *> ffs;
            std::vector<const NetInfo *> generate_inputs;

            auto join = [&](CellInfo *cell, int bit_index, int z) {
                cell->cluster = root->name;
                cell->constr_abs_z = true;
                cell->constr_z = z;
                cell->constr_x = 0;
                cell->constr_y = bit_index / SLICES_PER_SITE;
                const bool is_root = cell == root;
                if (!is_root)
                    root->constr_children.push_back(cell);
            };

            for (int bit_index = 0; bit_index < int(segment_bits.size()); bit_index++) {
                CarryBit &signals = segment_bits[bit_index];
                const IdString bit_name = ctx->idf("%s$c%d$bit%d", head->name.c_str(ctx), chain_count, bit_index);
                CellInfo *bit = ctx->createCell(bit_name, id_SLG_CARRY);

                for (IdString port : {id_P, id_DI, id_CI}) {
                    bit->addInput(port);
                }

                bit->addOutput(id_O);
                bit->addOutput(id_CO);

                const bool needs_root = root == nullptr;
                if (needs_root)
                    root = bit;
                join(bit, bit_index, CARRY_Z + bit_index % SLICES_PER_SITE);

                const bool is_first_bit = bit_index == 0;
                if (is_first_bit)
                    bit->params[id_CI_CONST] = Property(segment_carry);
                else
                    bit->connectPort(id_CI, carry_net);

                carry_net = signals.carry_out;
                const bool needs_internal_carry = !carry_net && bit_index + 1 < int(segment_bits.size());

                if (needs_internal_carry) {
                    const IdString carry_name = ctx->idf("%s$co", bit->name.c_str(ctx));
                    carry_net = ctx->createNet(carry_name);
                }

                const bool has_carry_output = carry_net != nullptr;
                if (has_carry_output)
                    bit->connectPort(id_CO, carry_net);

                const bool has_sum_output = signals.sum != nullptr;
                if (has_sum_output)
                    bit->connectPort(id_O, signals.sum);

                int generate_constant = constant(signals.generate);
                const bool is_constant_generate = generate_constant >= 0;
                if (is_constant_generate)
                    bit->params[id_DI_CONST] = Property(generate_constant);
                else
                    bit->connectPort(id_DI, signals.generate);

                // The LUT driving S can also drive P if it leaves I5 free.
                // Four routed G inputs leave no I5 pin for a six-input LUT.
                CellInfo *lut = unclustered_lut_driver(signals.propagate);
                const bool can_reuse_lut = lut && !lut->getPort(id_I5);
                if (can_reuse_lut) {
                    bit->connectPort(id_P, signals.propagate);
                } else {
                    const IdString propagate_name = ctx->idf("%s$p", bit->name.c_str(ctx));
                    lut = ctx->createCell(propagate_name, id_SLG_LUT);

                    int propagate_constant = constant(signals.propagate);
                    const bool needs_buffer = propagate_constant < 0;
                    const bool is_tied_high = propagate_constant == 1;
                    uint64_t init = needs_buffer ? BUFFER_INIT : (is_tied_high ? LUT_CONST_HIGH_INIT : 0ull);

                    lut->params[id_INIT] = Property(init, LUT_INIT_BITS);
                    lut->params[id_LUT_MODE] = Property("LUT5");
                    lut->addOutput(id_O);

                    if (needs_buffer) {
                        lut->addInput(id_I0);
                        lut->connectPort(id_I0, signals.propagate);
                    }

                    NetInfo *propagate_net = ctx->createNet(propagate_name);
                    lut->connectPort(id_O, propagate_net);
                    bit->connectPort(id_P, propagate_net);
                }

                join(lut, bit_index, bit_index % SLICES_PER_SITE);
                luts.push_back(lut);
                ffs.push_back(nullptr);

                // The sum FF can share this slice only if it is the sole user of the sum.
                const bool has_single_sum_user = signals.sum && signals.sum->users.entries() == 1;

                if (has_single_sum_user) {
                    const PortRef &user = *signals.sum->users.begin();

                    const bool can_pack_sum_ff =
                            user.cell->type == id_SLG_FF && user.port == id_D && user.cell->cluster == ClusterId();

                    if (can_pack_sum_ff)
                        ffs.back() = user.cell;
                }
                generate_inputs.push_back(bit->getPort(id_DI));
            }

            // Route the sums through xMUX if the flip-flops need different control signals
            // or if G, LUT I5, enable and reset need more than the four available I5 pins.
            for (int site_start = 0; site_start < int(segment_bits.size()); site_start += SLICES_PER_SITE) {
                int site_end = std::min(site_start + SLICES_PER_SITE, int(segment_bits.size()));
                std::set<const NetInfo *> inputs;
                std::set<std::tuple<const NetInfo *, const NetInfo *, bool>> controls;

                for (int bit_index = site_start; bit_index < site_end; bit_index++) {
                    inputs.insert(generate_inputs[bit_index]);
                    inputs.insert(luts[bit_index]->getPort(id_I5));
                    const bool has_sum_ff = ffs[bit_index] != nullptr;
                    if (!has_sum_ff)
                        continue;

                    const NetInfo *enable = ffs[bit_index]->getPort(id_CE);
                    const NetInfo *reset = ffs[bit_index]->getPort(id_R);
                    inputs.insert(enable);
                    inputs.insert(reset);
                    controls.emplace(enable, reset, has_async_reset(ffs[bit_index]));
                }

                inputs.erase(nullptr);
                const bool ffs_fit = inputs.size() <= I5_PINS_PER_SITE && controls.size() <= 1;
                if (!ffs_fit)
                    continue;

                for (int bit_index = site_start; bit_index < site_end; bit_index++) {
                    const bool has_sum_ff = ffs[bit_index] != nullptr;
                    if (has_sum_ff)
                        join(ffs[bit_index], bit_index, FF_Z + bit_index % SLICES_PER_SITE);
                }
            }
        }
    }

    for (CellInfo *carry_cell : carry_cells) {
        ctx->cells.erase(carry_cell->name);
    }

    const bool has_carry_chains = chain_count != 0;
    if (has_carry_chains)
        log_info("slg47910: %d carry chains\n", chain_count);
}

// Cluster each wide mux with its input LUTs.
// F7A selects between A and B, F7C between C and D, and F8 between F7A and F7C.
// Insert a buffer LUT if the input is constant or its LUT already belongs to another cluster.
void SlgImpl::pack_muxf()
{
    int mux_count = 0;

    auto lut_for = [&](CellInfo *mux, IdString port) {
        NetInfo *net = mux->getPort(port);
        CellInfo *lut = unclustered_lut_driver(net);
        const bool can_reuse_lut = lut != nullptr;
        if (can_reuse_lut)
            return lut;

        const IdString buffer_name = ctx->idf("%s$%s", mux->name.c_str(ctx), port.c_str(ctx));
        lut = ctx->createCell(buffer_name, id_SLG_LUT);
        const bool has_connection = net != nullptr;
        lut->params[id_INIT] = Property(has_connection ? BUFFER_INIT : 0ull, LUT_INIT_BITS);
        lut->params[id_LUT_MODE] = Property("LUT5");
        lut->addOutput(id_O);

        NetInfo *buffer_output = ctx->createNet(buffer_name);

        if (has_connection) {
            lut->addInput(id_I0);
            mux->disconnectPort(port);
            lut->connectPort(id_I0, net);
        }

        lut->connectPort(id_O, buffer_output);
        mux->connectPort(port, buffer_output);

        return lut;
    };

    auto join = [&](CellInfo *root, CellInfo *cell, int z) {
        cell->cluster = root->name;
        cell->constr_abs_z = true;
        cell->constr_z = z;
        const bool is_root = cell == root;
        if (!is_root)
            root->constr_children.push_back(cell);
    };

    std::vector<CellInfo *> muxf7_cells;
    std::vector<CellInfo *> muxf8_cells;
    for (auto &[name, cell] : ctx->cells) {
        const bool is_wide_mux = cell->type.in(id_MUXF7, id_MUXF8);
        if (is_wide_mux) {

            const NetInfo *select_net = cell->getPort(id_S);
            const bool has_connection = select_net != nullptr;
            const CellInfo *driver = has_connection ? select_net->driver.cell : nullptr;
            const bool is_constant_select = !driver || driver->type.in(id_VCC, id_GND);

            if (is_constant_select)
                log_error("slg47910: %s (%s) has a constant select\n", name.c_str(ctx), cell->type.c_str(ctx));

            const bool is_muxf7 = cell->type == id_MUXF7;
            (is_muxf7 ? muxf7_cells : muxf8_cells).push_back(cell.get());
            cell->type = is_muxf7 ? id_SLG_MUXF7 : id_SLG_MUXF8;
        }
    }

    // Pair each MUXF8 with two unclaimed MUXF7s, F7A on I0 and F7C on I1.
    for (CellInfo *muxf8 : muxf8_cells) {
        join(muxf8, muxf8, MUXF_Z + 2);

        for (auto [port, z] : {std::pair<IdString, int>{id_I0, 0}, {id_I1, 1}}) {
            NetInfo *net = muxf8->getPort(port);
            const bool has_connection = net != nullptr;
            CellInfo *muxf7 = has_connection ? net->driver.cell : nullptr;

            const bool is_muxf7_available = muxf7 && muxf7->type == id_SLG_MUXF7 && muxf7->cluster == ClusterId();

            if (!is_muxf7_available)
                log_error("slg47910: %s takes %s from no MUXF7 of its own\n", muxf8->name.c_str(ctx), port.c_str(ctx));

            join(muxf8, muxf7, MUXF_Z + z);
            join(muxf8, lut_for(muxf7, id_I0), 2 * z);
            join(muxf8, lut_for(muxf7, id_I1), 2 * z + 1);
        }

        mux_count++;
    }

    // Place I0 below I1 on either pair of slices for a standalone MUXF7.
    for (CellInfo *muxf7 : muxf7_cells) {
        const bool is_already_clustered = muxf7->cluster != ClusterId();
        if (is_already_clustered)
            continue;

        muxf7->cluster = muxf7->name;
        muxf7->constr_abs_z = false;

        for (auto [port, z] : {std::pair<IdString, int>{id_I0, 0}, {id_I1, 1}}) {
            CellInfo *lut = lut_for(muxf7, port);
            lut->cluster = muxf7->name;
            lut->constr_abs_z = false;
            lut->constr_z = z;
            muxf7->constr_children.push_back(lut);
        }

        mux_count++;
    }

    const bool has_wide_muxes = mux_count != 0;
    if (has_wide_muxes)
        log_info("slg47910: %zu MUXF7, %zu MUXF8\n", muxf7_cells.size(), muxf8_cells.size());
}

// Check whether the LUT drives only this pad.
static bool is_pad_only_lut(const NetInfo *net)
{
    return net->driver.cell != nullptr && net->driver.cell->type == id_SLG_LUT && net->users.entries() == 1 &&
           (*net->users.begin()).cell->type == id_SLG_IOB;
}

// Give each output pad a dedicated LUT to compensate for pad inversion.
// The bitstream tools also adjust its truth table for inverting level-13 wires.
void SlgImpl::buffer_pads()
{
    NewCells new_cells;
    for (auto &[name, cell] : ctx->cells)
        for (IdString pin : {id_PAD, id_OE}) {
            const bool drives_pad =
                    cell->type == id_SLG_IOB && cell->ports.count(pin) != 0 && cell->ports.at(pin).type == PORT_IN;

            if (!drives_pad)
                continue;

            NetInfo *net = cell->getPort(pin);
            const bool needs_buffer = net && net->driver.cell && !is_pad_only_lut(net);

            if (!needs_buffer)
                continue;

            const IdString buffer_name = ctx->idf("%s$buf_%s", name.c_str(ctx), pin.c_str(ctx));
            auto buffer_lut = std::make_unique<CellInfo>(ctx, buffer_name, id_SLG_LUT);

            buffer_lut->params[id_INIT] = Property(BUFFER_INIT, LUT_INIT_BITS);
            buffer_lut->params[id_LUT_MODE] = Property("LUT5");

            const IdString buffer_net_name = ctx->idf("%s$buf_%s_o", name.c_str(ctx), pin.c_str(ctx));
            NetInfo *buffer_output = ctx->createNet(buffer_net_name);

            buffer_lut->addInput(id_I0);
            buffer_lut->addOutput(id_O);

            cell->disconnectPort(pin);
            buffer_lut->connectPort(id_I0, net);
            buffer_lut->connectPort(id_O, buffer_output);
            cell->connectPort(pin, buffer_output);

            new_cells.push_back(std::move(buffer_lut));
        }

    for (auto &cell : new_cells) {
        ctx->cells[cell->name] = std::move(cell);
    }
}

// Fold the constant inputs into the LUT truth table because constants cannot be routed.
void SlgImpl::fold_constant_inputs()
{
    const IdString inputs[] = {id_I0, id_I1, id_I2, id_I3, id_I4, id_I5};
    for (auto &[name, cell] : ctx->cells) {
        const bool is_lut = cell->type == id_SLG_LUT;
        if (!is_lut)
            continue;
        uint64_t init = uint64_t(param(cell.get(), id_INIT));

        for (int k = 0; k < LUT_INPUTS; k++) {
            const NetInfo *net = cell->getPort(inputs[k]);
            const bool has_connection = net != nullptr;
            const CellInfo *driver = has_connection ? net->driver.cell : nullptr;

            const bool is_constant_input = driver && driver->type.in(id_VCC, id_GND);

            if (!is_constant_input)
                continue;

            bool is_tied_high = driver->type == id_VCC;
            uint64_t folded_init = 0;

            for (int address = 0; address < LUT_INIT_BITS; address++) {
                int source_address = is_tied_high ? (address | (1 << k)) : (address & ~(1 << k));
                folded_init |= ((init >> source_address) & 1) << address;
            }

            init = folded_init;
            cell->disconnectPort(inputs[k]);
        }

        cell->params[id_INIT] = Property(init, LUT_INIT_BITS);
    }
}

// Pair LUTs that use at most five distinct nets.
// Remap both truth tables to use the same inputs.
// When I5 is high, the upper LUT drives the normal output and the lower LUT drives xMUX (OX0)
// or the slice's second flip-flop (OXQ) if the lower LUT drives only that FF.
// Keep the LUTs that drive pads separate.
void SlgImpl::pair_luts()
{
    static const IdString ports[] = {id_I0, id_I1, id_I2, id_I3, id_I4, id_I5};

    auto inputs = [&](CellInfo *cell) {
        std::vector<NetInfo *> nets;
        for (IdString port : ports) {
            NetInfo *net = cell->getPort(port);
            const bool is_new_input = net && std::find(nets.begin(), nets.end(), net) == nets.end();

            if (is_new_input)
                nets.push_back(net);
        }

        return nets;
    };

    auto has_only_own_ff = [&](const CellInfo *cell) {
        const bool is_unclustered = cell->cluster == ClusterId();
        if (is_unclustered)
            return true;
        const bool is_cluster_root = cell->cluster == cell->name;
        if (!is_cluster_root || cell->constr_children.size() > 1)
            return false;

        for (const CellInfo *child : cell->constr_children) {
            const bool is_flipflop = child->type == id_SLG_FF;
            if (!is_flipflop)
                return false;
        }

        return true;
    };

    auto own_ff = [&](const CellInfo *cell) -> CellInfo * {
        const bool is_cluster_root = cell->cluster == cell->name;
        if (!is_cluster_root || cell->constr_children.size() != 1)
            return nullptr;
        CellInfo *child = cell->constr_children.front();
        return child->type == id_SLG_FF ? child : nullptr;
    };

    auto ffs_compatible = [&](const CellInfo *first, const CellInfo *second) {
        const bool same_clock = first->getPort(id_CLK) == second->getPort(id_CLK);
        const bool same_enable = first->getPort(id_CE) == second->getPort(id_CE);
        const bool same_reset = first->getPort(id_R) == second->getPort(id_R);
        const bool same_reset_mode = !first->getPort(id_R) || has_async_reset(first) == has_async_reset(second);
        return same_clock && same_enable && same_reset && same_reset_mode;
    };

    // A lower LUT with its own FF uses MUX_OXQ internally, so OFF.Q takes xMUX
    // and the lower LUT cannot also drive other fabric sinks.
    auto can_be_lower = [&](const CellInfo *cell) {
        const CellInfo *ff = own_ff(cell);
        if (ff == nullptr)
            return true;
        const NetInfo *out = cell->getPort(id_O);
        return out != nullptr && out->users.entries() == 1;
    };

    auto can_share_slice = [&](const CellInfo *first, const CellInfo *second) {
        const CellInfo *first_ff = own_ff(first);
        const CellInfo *second_ff = own_ff(second);
        const bool both_have_ffs = first_ff != nullptr && second_ff != nullptr;
        if (!both_have_ffs)
            return true;
        return ffs_compatible(first_ff, second_ff) && (can_be_lower(first) || can_be_lower(second));
    };

    auto is_pairable = [&](CellInfo *cell) {
        const bool has_incompatible_type_or_cluster = cell->type != id_SLG_LUT || !has_only_own_ff(cell);

        if (has_incompatible_type_or_cluster)
            return false;

        const auto input_count = inputs(cell).size();
        const bool fits_lut5 = input_count > 0 && input_count <= LUT5_INPUTS;
        if (!fits_lut5)
            return false;

        const bool has_fixed_location = cell->attrs.count(id_BEL) != 0;
        if (has_fixed_location)
            return false;

        const NetInfo *out = cell->getPort(id_O);
        const bool is_unused = out == nullptr || out->users.entries() == 0;
        if (is_unused)
            return false;

        for (auto &user : out->users) {
            const bool drives_pad = user.cell->type == id_SLG_IOB;
            if (drives_pad)
                return false;
        }

        return true;
    };

    // Keep the shared input order when remapping each LUT.
    auto rewrite = [&](CellInfo *cell, const std::vector<NetInfo *> &combined_inputs) {
        uint64_t init = uint64_t(param(cell, id_INIT));
        uint64_t remapped_init = 0;
        std::vector<int> input_positions(LUT_INPUTS, -1);

        for (int k = 0; k < LUT_INPUTS; k++) {
            NetInfo *net = cell->getPort(ports[k]);
            const bool has_input = net != nullptr;
            if (has_input) {
                const auto position = std::find(combined_inputs.begin(), combined_inputs.end(), net);
                input_positions[k] = int(position - combined_inputs.begin());
            }
        }

        for (int address = 0; address < LUT_INIT_BITS; address++) {
            int original_address = 0;

            for (int k = 0; k < LUT_INPUTS; k++) {
                const bool is_input_high = input_positions[k] >= 0 && ((address >> input_positions[k]) & 1) != 0;

                if (is_input_high)
                    original_address |= 1 << k;
            }

            remapped_init |= ((init >> original_address) & 1) << address;
        }

        std::vector<NetInfo *> original_inputs;
        for (int k = 0; k < LUT_INPUTS; k++) {
            NetInfo *net = cell->getPort(ports[k]);
            const bool has_input = net != nullptr;
            if (has_input) {
                original_inputs.push_back(net);
                cell->disconnectPort(ports[k]);
            }
        }

        for (int j = 0; j < int(combined_inputs.size()); j++) {
            const bool uses_input = std::find(original_inputs.begin(), original_inputs.end(), combined_inputs[j]) !=
                                    original_inputs.end();

            if (uses_input) {
                const bool needs_port = cell->ports.count(ports[j]) == 0;
                if (needs_port)
                    cell->addInput(ports[j]);
                cell->connectPort(ports[j], combined_inputs[j]);
            }
        }
        cell->params[id_INIT] = Property(remapped_init, LUT_INIT_BITS);
    };

    int pair_count = 0;
    int dual_ff_pair_count = 0;
    std::set<const CellInfo *> paired;
    std::vector<CellInfo *> luts;

    auto commit_pair = [&](CellInfo *first, CellInfo *second) {
        const CellInfo *first_ff = own_ff(first);
        const CellInfo *second_ff = own_ff(second);
        bool keep_first_on_top = true;
        if (first_ff != nullptr && second_ff != nullptr)
            keep_first_on_top = can_be_lower(second);
        else
            keep_first_on_top = (first_ff != nullptr || second_ff == nullptr);

        CellInfo *upper = keep_first_on_top ? first : second;
        CellInfo *lower = keep_first_on_top ? second : first;
        std::vector<NetInfo *> combined_inputs = inputs(upper);

        for (NetInfo *net : inputs(lower)) {
            const bool is_new_input =
                    std::find(combined_inputs.begin(), combined_inputs.end(), net) == combined_inputs.end();

            if (is_new_input)
                combined_inputs.push_back(net);
        }

        rewrite(upper, combined_inputs);
        rewrite(lower, combined_inputs);

        const bool needs_cluster = upper->cluster == ClusterId();
        if (needs_cluster) {
            upper->cluster = upper->name;
            upper->constr_abs_z = false;
            upper->constr_z = 0;
        }

        CellInfo *lower_ff = own_ff(lower);
        lower->constr_children.clear();
        lower->type = id_SLG_LUTL;
        lower->cluster = upper->name;
        lower->constr_abs_z = false;
        lower->constr_z = LUTL_Z;
        upper->constr_children.push_back(lower);

        if (lower_ff != nullptr) {
            lower_ff->cluster = upper->name;
            lower_ff->constr_abs_z = false;
            lower_ff->constr_z = OFF_Z;
            upper->constr_children.push_back(lower_ff);
            dual_ff_pair_count++;
        }

        paired.insert(upper);
        paired.insert(lower);
        pair_count++;
    };

    for (auto &[name, cell] : ctx->cells) {
        const bool can_share = is_pairable(cell.get());
        if (can_share)
            luts.push_back(cell.get());
    }

    // Pass 0: pair LUTs with identical input sets in O(N log N), regardless of net fanout.
    // Sharing 100% of inputs adds zero routing pins to the slice.
    std::map<std::vector<NetInfo *>, std::vector<CellInfo *>> by_exact_inputs;
    for (CellInfo *lut : luts) {
        std::vector<NetInfo *> key = inputs(lut);
        std::sort(key.begin(), key.end());
        by_exact_inputs[std::move(key)].push_back(lut);
    }
    for (auto &[key, group] : by_exact_inputs) {
        for (size_t i = 0; i < group.size(); i++) {
            CellInfo *first = group[i];
            if (paired.count(first) != 0)
                continue;
            CellInfo *best_partner = nullptr;
            for (size_t j = i + 1; j < group.size(); j++) {
                CellInfo *second = group[j];
                if (paired.count(second) != 0 || !can_share_slice(first, second))
                    continue;
                best_partner = second;
                // Prefer pairing two FF-less LUTs or two FF-bearing LUTs together.
                if ((own_ff(first) != nullptr) == (own_ff(second) != nullptr))
                    break;
            }
            if (best_partner != nullptr)
                commit_pair(first, best_partner);
        }
    }

    // Pass 1: pair remaining LUTs that share at least one input net.
    for (CellInfo *lut : luts) {
        const bool is_already_paired = paired.count(lut) != 0;
        if (is_already_paired)
            continue;

        std::vector<NetInfo *> lut_inputs = inputs(lut);
        CellInfo *best_partner = nullptr;
        int most_shared_inputs = 0;
        int fewest_distinct_inputs = LUT5_INPUTS + 1;

        // Maximum net fanout considered when searching for partial-overlap LUT partners.
        constexpr int MAX_PAIRING_FANOUT = 256;
        for (NetInfo *net : lut_inputs) {
            const bool is_high_fanout = net->users.entries() > MAX_PAIRING_FANOUT;
            if (is_high_fanout)
                continue;

            for (auto &user : net->users) {
                CellInfo *partner = user.cell;
                const bool can_pair = partner != lut && paired.count(partner) == 0 && is_pairable(partner) &&
                                      can_share_slice(lut, partner);

                if (!can_pair)
                    continue;

                std::vector<NetInfo *> partner_inputs = inputs(partner);
                int shared_inputs = 0;

                for (NetInfo *partner_net : partner_inputs) {
                    shared_inputs += std::find(lut_inputs.begin(), lut_inputs.end(), partner_net) != lut_inputs.end();
                }

                const int distinct_inputs = int(lut_inputs.size() + partner_inputs.size()) - shared_inputs;
                const bool fits = distinct_inputs <= LUT5_INPUTS && shared_inputs > 0;
                const bool is_better_pair =
                        fits && (shared_inputs > most_shared_inputs ||
                                 (shared_inputs == most_shared_inputs && distinct_inputs < fewest_distinct_inputs));

                if (is_better_pair) {
                    best_partner = partner;
                    most_shared_inputs = shared_inputs;
                    fewest_distinct_inputs = distinct_inputs;
                }
            }
        }

        const bool has_partner = best_partner != nullptr;
        if (!has_partner)
            continue;

        commit_pair(lut, best_partner);
    }

    // Pass 2: if slice demand still approaches device capacity, pack disjoint-input LUTs
    // whose combined inputs fit within the five shared slice pins.
    int total_sites = 0;
    for (BelId bel : ctx->getBels())
        total_sites += ctx->getBelType(bel) == id_SLG_CARRY && ctx->getBelLocation(bel).z == CARRY_Z;

    int lut_count = 0;
    int unpaired_ffs = 0;
    int carry_bits = 0;
    int muxf8_count = 0;
    int ram_sites = 0;
    for (auto &[name, cell] : ctx->cells) {
        carry_bits += cell->type == id_SLG_CARRY;
        muxf8_count += cell->type == id_SLG_MUXF8;
        ram_sites += cell->type == id_SLG_RAM;

        const bool is_in_full_site_cluster =
                cell->cluster != ClusterId() && getClusterRootCell(cell->cluster)->type.in(id_SLG_CARRY, id_SLG_MUXF8);
        if (is_in_full_site_cluster)
            continue;
        lut_count += cell->type == id_SLG_LUT;
        unpaired_ffs += cell->type == id_SLG_FF &&
                        (cell->cluster == ClusterId() || getClusterRootCell(cell->cluster)->type != id_SLG_LUT);
    }

    const int carry_sites = (carry_bits + SLICES_PER_SITE - 1) / SLICES_PER_SITE;
    const int available_sites = std::max(total_sites - carry_sites - muxf8_count - ram_sites, 0);
    const int available_slices = available_sites * SLICES_PER_SITE;
    const int target_slices = (available_slices * 85) / 100;
    int required_slices = lut_count + (unpaired_ffs + 1) / 2;
    int disjoint_pair_count = 0;

    if (required_slices > target_slices) {
        auto distinct_input_count = [&](CellInfo *first, CellInfo *second) {
            std::vector<NetInfo *> first_nets = inputs(first);
            std::vector<NetInfo *> second_nets = inputs(second);
            int shared = 0;
            for (NetInfo *net : second_nets)
                shared += std::find(first_nets.begin(), first_nets.end(), net) != first_nets.end();
            return int(first_nets.size() + second_nets.size()) - shared;
        };

        auto directly_feeds = [&](CellInfo *first, CellInfo *second) {
            const NetInfo *first_out = first->getPort(id_O);
            const NetInfo *second_out = second->getPort(id_O);
            for (NetInfo *net : inputs(second))
                if (net == first_out)
                    return true;
            for (NetInfo *net : inputs(first))
                if (net == second_out)
                    return true;
            return false;
        };

        // First try pairing LUTs that feed the same consumer cell so they stay close in placement.
        std::map<const CellInfo *, std::vector<CellInfo *>> by_consumer;
        for (CellInfo *lut : luts) {
            if (paired.count(lut) != 0)
                continue;
            const int in_count = int(inputs(lut).size());
            if (in_count >= LUT5_INPUTS)
                continue;
            const NetInfo *out = lut->getPort(id_O);
            if (!out)
                continue;
            for (auto &user : out->users) {
                const CellInfo *consumer = user.cell;
                if (consumer->type == id_SLG_FF && own_ff(lut) == consumer)
                    continue;
                by_consumer[consumer].push_back(lut);
            }
        }

        for (auto &[consumer, group] : by_consumer) {
            if (required_slices <= target_slices)
                break;
            for (size_t i = 0; i < group.size() && required_slices > target_slices; i++) {
                CellInfo *first = group[i];
                if (paired.count(first) != 0)
                    continue;
                for (size_t j = i + 1; j < group.size(); j++) {
                    CellInfo *second = group[j];
                    if (paired.count(second) != 0 || second == first)
                        continue;
                    if (distinct_input_count(first, second) > LUT5_INPUTS)
                        continue;
                    if (directly_feeds(first, second) || !can_share_slice(first, second))
                        continue;
                    commit_pair(first, second);
                    disjoint_pair_count++;
                    required_slices--;
                    break;
                }
            }
        }

        // If slice demand still exceeds the target, pair remaining small LUTs by complementary size.
        if (required_slices > target_slices) {
            std::vector<CellInfo *> buckets[LUT5_INPUTS];
            for (CellInfo *lut : luts) {
                if (paired.count(lut) != 0)
                    continue;
                const int in_count = int(inputs(lut).size());
                if (in_count > 0 && in_count < LUT5_INPUTS)
                    buckets[in_count].push_back(lut);
            }

            // Pair largest inputs with their tightest complement first: (4,1), (3,2), (3,1), (2,2), (2,1), (1,1).
            static const std::pair<int, int> size_pairs[] = {{4, 1}, {3, 2}, {3, 1}, {2, 2}, {2, 1}, {1, 1}};
            for (auto [large_size, small_size] : size_pairs) {
                if (required_slices <= target_slices)
                    break;
                auto &large_bucket = buckets[large_size];
                auto &small_bucket = buckets[small_size];
                for (CellInfo *first : large_bucket) {
                    if (required_slices <= target_slices)
                        break;
                    if (paired.count(first) != 0)
                        continue;
                    CellInfo *best_partner = nullptr;
                    for (CellInfo *second : small_bucket) {
                        if (second == first || paired.count(second) != 0)
                            continue;
                        if (directly_feeds(first, second) || !can_share_slice(first, second))
                            continue;
                        best_partner = second;
                        // Prefer pairing two FF-less LUTs or two LUTs with the same FF presence first.
                        const bool same_ff_kind = (own_ff(first) != nullptr) == (own_ff(second) != nullptr);
                        if (same_ff_kind)
                            break;
                    }
                    if (best_partner != nullptr) {
                        commit_pair(first, best_partner);
                        disjoint_pair_count++;
                        required_slices--;
                    }
                }
            }
        }
    }

    const bool has_lut_pairs = pair_count != 0;
    if (has_lut_pairs)
        log_info("slg47910: %d pairs of LUTs share a slice (%d dual-FF, %d disjoint)\n", pair_count, dual_ff_pair_count,
                 disjoint_pair_count);
}

static bool is_lut_memory(IdString type)
{
    return type.in(id_RAM32X1S, id_RAM64X1S, id_RAM128X1S, id_RAM32X1D, id_RAM64X1D, id_RAM32M, id_SRL16E, id_SRLC32E);
}

// Read the contents of the RAM starting with the least significant bit.
// Treat missing or unknown bits as zero.
static std::string prop_to_bits(const CellInfo *cell, IdString key, int bit_count)
{
    std::string bits(bit_count, '0');
    auto parameter = cell->params.find(key);
    const bool has_init = parameter != cell->params.end();
    if (!has_init)
        return bits;

    const Property &value = parameter->second;
    const bool is_bit_vector = !value.is_string;
    if (is_bit_vector) {
        const int available_bits = std::min(bit_count, int(value.str.size()));
        for (int i = 0; i < available_bits; i++) {
            const bool is_set = value.str[i] == Property::S1;
            if (is_set)
                bits[i] = '1';
        }

        return bits;
    }

    std::string hex = value.as_string();
    const bool has_hex_prefix = hex.rfind("0x", 0) == 0 || hex.rfind("0X", 0) == 0;
    if (has_hex_prefix)
        hex.erase(0, 2);

    int bit_index = 0;
    for (int i = int(hex.size()) - 1; i >= 0 && bit_index < bit_count; i--) {
        char hex_char = hex[i];
        int digit;
        const bool is_decimal_digit = hex_char >= '0' && hex_char <= '9';
        const bool is_lowercase_hex = hex_char >= 'a' && hex_char <= 'f';
        const bool is_uppercase_hex = hex_char >= 'A' && hex_char <= 'F';

        if (is_decimal_digit)
            digit = hex_char - '0';
        else if (is_lowercase_hex)
            digit = 10 + hex_char - 'a';
        else if (is_uppercase_hex)
            digit = 10 + hex_char - 'A';
        else
            continue;

        for (int b = 0; b < 4 && bit_index < bit_count; b++, bit_index++) {
            const bool is_set = ((digit >> b) & 1) != 0;
            bits[bit_index] = is_set ? '1' : '0';
        }
    }

    return bits;
}

static std::string bits_to_hex(const std::string &bits)
{
    static const char *HEX = "0123456789ABCDEF";
    std::string hex_string = "0x";

    for (int i = int(bits.size()) - 4; i >= 0; i -= 4) {
        int digit = 0;

        for (int b = 0; b < 4; b++) {
            const bool is_set = bits[i + b] == '1';
            if (is_set)
                digit |= 1 << b;
        }

        hex_string.push_back(HEX[digit]);
    }

    return hex_string;
}

// Pack the distributed RAM and shift registers into the 40 shared L1 memory sites.
void SlgImpl::pack_rams()
{
    std::vector<CellInfo *> rams;

    for (auto &[name, cell] : ctx->cells) {
        const bool is_memory = is_lut_memory(cell->type);
        if (is_memory)
            rams.push_back(cell.get());
    }

    const bool no_memory_cells = rams.empty();
    if (no_memory_cells)
        return;

    NetInfo *constant_nets[2] = {nullptr, nullptr};

    auto get_const = [&](int value) -> NetInfo * {
        const bool needs_constant_lut = constant_nets[value] == nullptr;
        if (needs_constant_lut) {
            const IdString lut_name = ctx->idf("$ram_const%d", value);
            CellInfo *lut = ctx->createCell(lut_name, id_SLG_LUT);
            const bool is_high = value != 0;
            lut->params[id_INIT] = Property(is_high ? LUT_CONST_HIGH_INIT : 0ull, LUT_INIT_BITS);
            lut->params[id_LUT_MODE] = Property("LUT5");
            lut->addOutput(id_O);

            const IdString net_name = ctx->idf("$ram_const%d_o", value);
            constant_nets[value] = ctx->createNet(net_name);
            lut->connectPort(id_O, constant_nets[value]);
        }

        return constant_nets[value];
    };

    auto init_to_hex = [&](const CellInfo *cell, int bit_count) -> std::string {
        return bits_to_hex(prop_to_bits(cell, id_INIT, bit_count));
    };

    static const IdString SLICE_XI[SLICES_PER_SITE] = {id_A_XI, id_B_XI, id_C_XI, id_D_XI};
    static const IdString SLICE_OUTPUTS[SLICES_PER_SITE] = {id_O_A, id_O_B, id_O_C, id_O_D};
    static const IdString SLICE_INPUTS[SLICES_PER_SITE][RAM_ADDRESS_BITS] = {
            {id_A_I0, id_A_I1, id_A_I2, id_A_I3, id_A_I4},
            {id_B_I0, id_B_I1, id_B_I2, id_B_I3, id_B_I4},
            {id_C_I0, id_C_I1, id_C_I2, id_C_I3, id_C_I4},
            {id_D_I0, id_D_I1, id_D_I2, id_D_I3, id_D_I4},
    };

    auto norm_net = [&](NetInfo *net, int default_value = 0) -> NetInfo * {
        const bool has_connection = net != nullptr;
        if (!has_connection)
            return get_const(default_value);

        const bool has_driver = net->driver.cell != nullptr;
        if (has_driver) {
            const bool is_ground = net->driver.cell->type == id_GND;
            if (is_ground)
                return get_const(0);

            const bool is_supply = net->driver.cell->type == id_VCC;
            if (is_supply)
                return get_const(1);
        }

        return net;
    };

    auto wire_in = [&](CellInfo *target_cell, IdString port, NetInfo *net, int default_value = 0) {
        target_cell->addInput(port);
        target_cell->connectPort(port, norm_net(net, default_value));
    };

    auto wire_out = [&](CellInfo *target_cell, IdString port, NetInfo *net) {
        const bool has_output = net != nullptr;
        if (!has_output)
            return;
        target_cell->addOutput(port);
        target_cell->connectPort(port, net);
    };

    int packed_sites = 0;
    std::vector<IdString> erase_cells;

    for (CellInfo *cell : rams) {
        IdString memory_type = cell->type;

        auto take = [&](IdString port) -> NetInfo * {
            NetInfo *net = cell->getPort(port);
            cell->disconnectPort(port);
            return net;
        };

        const bool is_ram32m = memory_type == id_RAM32M;
        if (is_ram32m) {
            NetInfo *write_clock = take(id_WCLK);
            NetInfo *write_enable = take(id_WE);

            const bool has_write_clock = write_clock != nullptr;
            if (!has_write_clock)
                log_error("slg47910: %s has no WCLK connected\n", cell->name.c_str(ctx));

            bool is_write_clock_inverted = param(cell, id_IS_WCLK_INVERTED) != 0;

            static const char *PORT_NAMES[SLICES_PER_SITE] = {"A", "B", "C", "D"};
            static const IdString INIT_PARAMS[SLICES_PER_SITE] = {id_INIT_A, id_INIT_B, id_INIT_C, id_INIT_D};

            NetInfo *address[SLICES_PER_SITE][RAM_ADDRESS_BITS];
            NetInfo *data_in[SLICES_PER_SITE][RAM32M_WORD_BITS];
            NetInfo *data_out[SLICES_PER_SITE][RAM32M_WORD_BITS];
            std::string port_init[SLICES_PER_SITE];

            for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
                port_init[slice_index] = prop_to_bits(cell, INIT_PARAMS[slice_index], RAM32M_PORT_INIT_BITS);

                for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++) {
                    const IdString address_port = ctx->idf("ADDR%s[%d]", PORT_NAMES[slice_index], address_bit);
                    address[slice_index][address_bit] = take(address_port);
                }

                for (int data_bit = 0; data_bit < RAM32M_WORD_BITS; data_bit++) {
                    const IdString input_port = ctx->idf("DI%s[%d]", PORT_NAMES[slice_index], data_bit);
                    data_in[slice_index][data_bit] = take(input_port);

                    const IdString output_port = ctx->idf("DO%s[%d]", PORT_NAMES[slice_index], data_bit);
                    data_out[slice_index][data_bit] = take(output_port);
                }
            }

            // Write enable and the high address bits share four I4 pins.
            NetInfo *enable_net = norm_net(write_enable, 0);
            std::set<NetInfo *> i4_nets;
            i4_nets.insert(enable_net);
            NetInfo *high_address_nets[SLICES_PER_SITE];

            for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
                bool is_port_used = slice_index == RAM32M_WRITE_PORT || data_out[slice_index][0] != nullptr ||
                                    data_out[slice_index][1] != nullptr;

                high_address_nets[slice_index] =
                        is_port_used ? norm_net(address[slice_index][RAM_HIGH_ADDRESS_BIT], 0) : nullptr;
            }

            for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
                const bool has_high_address = high_address_nets[slice_index] != nullptr;
                if (!has_high_address)
                    high_address_nets[slice_index] = high_address_nets[RAM32M_WRITE_PORT];
                i4_nets.insert(high_address_nets[slice_index]);
            }

            const bool exceeds_i4_limit = i4_nets.size() > I4_PINS_PER_SITE;
            if (exceeds_i4_limit)
                log_error("slg47910: %s (RAM32M) uses %zu distinct nets on WE "
                          "and ADDR*[4], but an RBB6M site has only 4 I4 pins (at least two ports must "
                          "share ADDR[4])\n",
                          cell->name.c_str(ctx), i4_nets.size());

            for (int bit_plane = 0; bit_plane < RAM32M_WORD_BITS; bit_plane++) {
                const IdString plane_name = ctx->idf("%s$bp%d", cell->name.c_str(ctx), bit_plane);
                CellInfo *plane_cell = ctx->createCell(plane_name, id_SLG_RAM);
                plane_cell->params[id_RAM_TYPE] = Property("RAM32M_BP");

                if (is_write_clock_inverted)
                    plane_cell->params[id_IS_WCLK_INVERTED] = Property(1);

                // INIT_A through INIT_D interleave the two bits of each word.
                // Each plane stores consecutive bits for slice A, then B, C and D.
                std::string plane_init(RAM32M_PLANE_BITS, '0');
                for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
                    const int slice_offset = slice_index * RAM_WORDS_PER_SLICE;
                    for (int word = 0; word < RAM_WORDS_PER_SLICE; word++) {
                        const int port_bit = word * RAM32M_WORD_BITS + bit_plane;
                        plane_init[slice_offset + word] = port_init[slice_index][port_bit];
                    }
                }

                plane_cell->params[id_INIT] = Property(bits_to_hex(plane_init));
                plane_cell->addInput(id_CLK);
                plane_cell->connectPort(id_CLK, write_clock);
                wire_in(plane_cell, id_WE, enable_net);

                for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++) {
                    for (int address_bit = 0; address_bit < RAM_LOW_ADDRESS_BITS; address_bit++) {
                        wire_in(plane_cell, SLICE_INPUTS[slice_index][address_bit], address[slice_index][address_bit]);
                    }

                    const IdString high_address_pin = SLICE_INPUTS[slice_index][RAM_HIGH_ADDRESS_BIT];
                    wire_in(plane_cell, high_address_pin, high_address_nets[slice_index]);
                    wire_in(plane_cell, SLICE_XI[slice_index], data_in[slice_index][bit_plane]);
                    wire_out(plane_cell, SLICE_OUTPUTS[slice_index], data_out[slice_index][bit_plane]);
                }

                packed_sites++;
            }

            erase_cells.push_back(cell->name);
            continue;
        }

        const bool is_shift_register = memory_type.in(id_SRL16E, id_SRLC32E);
        if (is_shift_register) {
            bool is_srl32 = memory_type == id_SRLC32E;
            bool is_clock_inverted = param(cell, id_IS_CLK_INVERTED) != 0;
            std::string init_hex = init_to_hex(cell, is_srl32 ? 32 : 16);

            NetInfo *clock_net = take(id_CLK);
            NetInfo *clock_enable = take(id_CE);
            NetInfo *data_input = take(id_D);
            NetInfo *data_output = take(id_Q);
            NetInfo *address[RAM_ADDRESS_BITS] = {};

            if (is_srl32) {
                NetInfo *cascade_output = take(id_Q31);

                const bool uses_cascade_output = cascade_output != nullptr && cascade_output->users.entries() > 0;

                if (uses_cascade_output)
                    log_error("slg47910: %s: SRLC32E Q31 output to fabric is "
                              "not supported\n",
                              cell->name.c_str(ctx));

                for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++) {
                    const IdString address_port = ctx->idf("A[%d]", address_bit);
                    address[address_bit] = take(address_port);
                }
            } else {
                address[0] = take(id_A0);
                address[1] = take(id_A1);
                address[2] = take(id_A2);
                address[3] = take(id_A3);
            }

            const bool has_clock = clock_net != nullptr;
            if (!has_clock)
                log_error("slg47910: %s has no CLK connected\n", cell->name.c_str(ctx));

            cell->ports.clear();
            cell->type = id_SLG_RAM;
            cell->params[id_RAM_TYPE] = Property(memory_type.str(ctx));
            cell->params[id_INIT] = Property(init_hex);
            if (is_clock_inverted)
                cell->params[id_IS_CLK_INVERTED] = Property(1);

            cell->addInput(id_CLK);
            cell->connectPort(id_CLK, clock_net);
            wire_in(cell, id_WE, clock_enable, 1);
            wire_in(cell, id_D_XI, data_input);

            if (is_srl32) {
                for (int slice_index : {2, 3}) {
                    for (int address_bit = 0; address_bit < RAM_LOW_ADDRESS_BITS; address_bit++) {
                        wire_in(cell, SLICE_INPUTS[slice_index][address_bit], address[address_bit]);
                    }
                }

                wire_in(cell, id_C_XI, address[RAM_HIGH_ADDRESS_BIT]);
                wire_out(cell, id_OMUX_C, data_output);
            } else {
                for (int address_bit = 0; address_bit < RAM_LOW_ADDRESS_BITS; address_bit++) {
                    wire_in(cell, SLICE_INPUTS[3][address_bit], address[address_bit]);
                }

                wire_out(cell, id_O_D, data_output);
            }

            packed_sites++;
            continue;
        }

        bool is_write_clock_inverted = param(cell, id_IS_WCLK_INVERTED) != 0;
        const bool is_ram128x1s = memory_type == id_RAM128X1S;
        const bool has_64_bits = memory_type.in(id_RAM64X1S, id_RAM64X1D);
        int bit_count = is_ram128x1s ? 128 : (has_64_bits ? 64 : 32);
        std::string init_hex = init_to_hex(cell, bit_count);

        NetInfo *write_clock = take(id_WCLK);
        NetInfo *write_enable = take(id_WE);
        NetInfo *data_input = take(id_D);

        NetInfo *address[7] = {take(id_A0), take(id_A1), take(id_A2), take(id_A3),
                               take(id_A4), take(id_A5), take(id_A6)};

        NetInfo *read_address[6] = {take(id_DPRA0), take(id_DPRA1), take(id_DPRA2),
                                    take(id_DPRA3), take(id_DPRA4), take(id_DPRA5)};

        NetInfo *data_output = take(id_O);
        NetInfo *single_port_output = take(id_SPO);
        NetInfo *dual_port_output = take(id_DPO);

        cell->ports.clear();
        cell->type = id_SLG_RAM;
        cell->params[id_RAM_TYPE] = Property(memory_type.str(ctx));
        cell->params[id_INIT] = Property(init_hex);

        if (is_write_clock_inverted)
            cell->params[id_IS_WCLK_INVERTED] = Property(1);
        const bool has_write_clock = write_clock != nullptr;
        if (!has_write_clock)
            log_error("slg47910: %s has no WCLK connected\n", cell->name.c_str(ctx));

        cell->addInput(id_CLK);
        cell->connectPort(id_CLK, write_clock);

        wire_in(cell, id_WE, write_enable);

        const bool is_ram32x1s = memory_type == id_RAM32X1S;
        const bool is_ram64x1s = memory_type == id_RAM64X1S;
        const bool is_ram32x1d = memory_type == id_RAM32X1D;
        const bool is_ram64x1d = memory_type == id_RAM64X1D;

        if (is_ram32x1s) {
            for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++) {
                wire_in(cell, SLICE_INPUTS[3][address_bit], address[address_bit]);
            }

            wire_in(cell, id_D_XI, data_input);
            wire_out(cell, id_O_D, data_output);
        } else if (is_ram64x1s) {
            for (int slice_index : {2, 3})
                for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++)
                    wire_in(cell, SLICE_INPUTS[slice_index][address_bit], address[address_bit]);

            wire_in(cell, id_C_XI, address[5]);
            wire_in(cell, id_D_XI, data_input);
            wire_out(cell, id_OMUX_C, data_output);
        } else if (is_ram128x1s) {
            for (int slice_index = 0; slice_index < SLICES_PER_SITE; slice_index++)
                for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++)
                    wire_in(cell, SLICE_INPUTS[slice_index][address_bit], address[address_bit]);

            wire_in(cell, id_A_XI, address[5]);
            wire_in(cell, id_B_XI, address[6]);
            wire_in(cell, id_C_XI, address[5]);
            wire_in(cell, id_D_XI, data_input);
            wire_out(cell, id_OMUX_B, data_output);
        } else if (is_ram32x1d) {
            for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++) {
                wire_in(cell, SLICE_INPUTS[3][address_bit], address[address_bit]);
                wire_in(cell, SLICE_INPUTS[2][address_bit], read_address[address_bit]);
            }

            wire_in(cell, id_C_XI, data_input);
            wire_in(cell, id_D_XI, data_input);
            wire_out(cell, id_O_D, single_port_output);
            wire_out(cell, id_O_C, dual_port_output);
        } else if (is_ram64x1d) {
            for (int slice_index : {2, 3})
                for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++)
                    wire_in(cell, SLICE_INPUTS[slice_index][address_bit], address[address_bit]);

            for (int slice_index : {0, 1})
                for (int address_bit = 0; address_bit < RAM_ADDRESS_BITS; address_bit++)
                    wire_in(cell, SLICE_INPUTS[slice_index][address_bit], read_address[address_bit]);

            wire_in(cell, id_A_XI, read_address[5]);
            wire_in(cell, id_B_XI, data_input);
            wire_in(cell, id_C_XI, address[5]);
            wire_in(cell, id_D_XI, data_input);
            wire_out(cell, id_OMUX_C, single_port_output);
            wire_out(cell, id_OMUX_A, dual_port_output);
        }

        packed_sites++;
    }

    for (IdString cell_name : erase_cells) {
        ctx->cells.erase(cell_name);
    }

    const bool exceeds_memory_capacity = packed_sites > int(memory_sites.size());
    if (exceeds_memory_capacity)
        log_error("slg47910: design needs %d memory sites (RAM/SRL), but "
                  "SLG47910 has only %zu\n",
                  packed_sites, memory_sites.size());

    log_info("slg47910: packed %d distributed RAM / SRL memory site(s)\n", packed_sites);
}

void SlgImpl::pack()
{
    for (auto &[name, cell] : ctx->cells) {
        std::string type = cell->type.str(ctx);
        bool is_unsupported_mux = type.rfind("MUXF", 0) == 0 && type != "MUXF7" && type != "MUXF8";

        bool is_memory = type.rfind("RAM", 0) == 0 || type.rfind("SRL", 0) == 0;
        bool is_clock_manager = type.rfind("PLL", 0) == 0 || type.rfind("MMCM", 0) == 0;

        const bool is_unsupported_memory = is_memory && !is_lut_memory(cell->type);
        const bool is_unsupported = is_unsupported_mux || is_unsupported_memory || is_clock_manager;

        if (is_unsupported)
            log_error("slg47910: %s (%s) is not supported yet\n", name.c_str(ctx), type.c_str());
    }

    read_pins();

    pack_io();
    pack_rams();
    pack_luts();
    pack_ffs();
    pack_fabric_clocks();
    pack_inverted_clocks();
    pack_iob_ffs();
    pack_muxf();
    pack_carry();

    pair_ffs();

    buffer_pads();
    fold_constant_inputs();

    helpers.replace_constants(
            CellTypePort(id_SLG_LUT, id_O), CellTypePort(id_SLG_LUT, id_O),
            {{id_INIT, Property(LUT_CONST_HIGH_INIT, LUT_INIT_BITS)}, {id_LUT_MODE, Property("LUT5")}},
            {{id_INIT, Property(0ull, LUT_INIT_BITS)}, {id_LUT_MODE, Property("LUT5")}});

    pair_luts();
    cap_slices();
    time_inverted_clocks();
}

// Limit each site to two slices while demand fits with 20% headroom.
// Allow three or four slices when needed.
// This leaves more routing resources for nearby slices when demand is low.
// Exclude sites reserved for carry chains, MUXF8s and RAM.
void SlgImpl::cap_slices()
{
    int lut_count = 0;
    int unpaired_ffs = 0;
    int carry_bits = 0;
    int muxf8_count = 0;
    int ram_sites = 0;
    int total_sites = 0;

    for (BelId bel : ctx->getBels()) {
        total_sites += ctx->getBelType(bel) == id_SLG_CARRY && ctx->getBelLocation(bel).z == CARRY_Z;
    }

    for (auto &[name, cell] : ctx->cells) {
        carry_bits += cell->type == id_SLG_CARRY;
        muxf8_count += cell->type == id_SLG_MUXF8;
        ram_sites += cell->type == id_SLG_RAM;

        const bool is_in_full_site_cluster =
                cell->cluster != ClusterId() && getClusterRootCell(cell->cluster)->type.in(id_SLG_CARRY, id_SLG_MUXF8);

        if (is_in_full_site_cluster)
            continue;
        lut_count += cell->type == id_SLG_LUT;

        unpaired_ffs += cell->type == id_SLG_FF &&
                        (cell->cluster == ClusterId() || getClusterRootCell(cell->cluster)->type != id_SLG_LUT);
    }

    // A site can use up to 80% of its target density before we raise the limit.
    constexpr int TARGET_UTILIZATION = 4;
    constexpr int FULL_UTILIZATION = 5;
    ram_count = ram_sites;
    int required_slices = lut_count + (unpaired_ffs + 1) / 2;
    const int carry_sites = (carry_bits + SLICES_PER_SITE - 1) / SLICES_PER_SITE;
    int available_sites = total_sites - carry_sites - muxf8_count - ram_sites;
    const int target_density = (FULL_UTILIZATION * required_slices + TARGET_UTILIZATION * available_sites - 1) /
                               (TARGET_UTILIZATION * std::max(available_sites, 1));

    slice_limit = std::clamp(target_density, 2, SLICES_PER_SITE);

    log_info("slg47910: %d slices of logic in %d sites: at most %d slices a site\n", required_slices, available_sites,
             slice_limit);
}

} // namespace slg47910

NEXTPNR_NAMESPACE_END
