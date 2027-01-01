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

// Export the SLG47910 placement and routing as JSON for the ForgeFPGA bitstream tools.
// The placement file records the location and settings of each cell.
// The routing file lists the pips used by each net.

#include <cinttypes>
#include <cstring>
#include <fstream>

#include "json11.hpp"
#include "log.h"
#include "slg47910.h"

NEXTPNR_NAMESPACE_BEGIN

namespace slg47910 {

using json11::Json;

namespace {

struct PlacementClock
{
    std::string token;
    std::string side;
    int domain = 0;
};

} // namespace

// Return the site pin index (SPI or SPO), or -1 for other wires.
int SlgImpl::pin_of(WireId wire, const char *prefix) const
{
    const bool is_missing_wire = wire == WireId();
    if (is_missing_wire)
        return -1;

    std::string type = ctx->getWireType(wire).str(ctx);
    size_t prefix_length = strlen(prefix);

    const bool matches_prefix = type.compare(0, prefix_length, prefix) == 0;
    return matches_prefix ? std::stoi(type.substr(prefix_length)) : -1;
}

WireId SlgImpl::uphill_bound(WireId sink) const
{
    const bool is_missing_sink = sink == WireId();
    if (is_missing_sink)
        return WireId();

    for (PipId pip : ctx->getPipsUphill(sink)) {
        const bool is_routed = ctx->getBoundPipNet(pip) != nullptr;
        if (is_routed)
            return ctx->getPipSrcWire(pip);
    }

    return WireId();
}

WireId SlgImpl::downhill_bound(WireId source) const
{
    const bool is_missing_source = source == WireId();
    if (is_missing_source)
        return WireId();

    for (PipId pip : ctx->getPipsDownhill(source)) {
        const bool is_routed = ctx->getBoundPipNet(pip) != nullptr;
        if (is_routed)
            return ctx->getPipDstWire(pip);
    }

    return WireId();
}

// Trace the BEL input back to its site pin, through XI if needed.
int SlgImpl::in_pin(BelId bel, IdString port) const
{
    const WireId port_wire = ctx->getBelPinWire(bel, port);
    WireId wire = uphill_bound(port_wire);

    const bool uses_xi = wire != WireId() && ctx->getWireType(wire) == id_XI;
    if (uses_xi)
        wire = uphill_bound(wire);

    return pin_of(wire, "SPI_");
}

// Use the constant stored in key when the port has no net.
std::string SlgImpl::net_of(const CellInfo *cell, IdString port, const char *key) const
{
    const NetInfo *net = cell->getPort(port);
    const bool has_local_constant = net == nullptr && key != nullptr;
    if (has_local_constant)
        return text(cell, ctx->id(key));

    const bool has_net = net != nullptr;
    return has_net ? net->name.str(ctx) : "";
}

// Choose the clock domain for the output registers in row 31 based on the flip-flops
// or RAMs that drive them. Prefer domain 1 if both domains drive the output.
// If neither does, use the oscillator (W0) so a stopped clock cannot freeze the output.
int SlgImpl::output_domain(const CellInfo *io_cell, const std::map<std::string, int> &domains) const
{
    std::vector<const NetInfo *> pending_nets{io_cell->getPort(id_PAD)};
    pool<IdString> visited_cells;
    int domain = -1;

    while (!pending_nets.empty()) {
        const NetInfo *net = pending_nets.back();
        pending_nets.pop_back();

        const bool has_net = net != nullptr;
        const CellInfo *cell = has_net ? net->driver.cell : nullptr;
        const bool has_driver = cell != nullptr;
        if (!has_driver)
            continue;

        const bool is_first_visit = visited_cells.insert(cell->name).second;
        if (!is_first_visit)
            continue;

        const bool is_io_cell = cell->type == id_SLG_IOB;
        if (is_io_cell)
            continue;

        const bool is_clocked_cell = cell->type.in(id_SLG_FF, id_SLG_RAM);
        if (is_clocked_cell) {
            auto it = domains.find(net_of(cell, id_CLK));
            const bool is_unknown_domain = it == domains.end();
            domain = std::max(domain, is_unknown_domain ? 0 : it->second);
            continue;
        }

        for (auto &[name, port] : cell->ports) {
            const bool is_input = port.type == PORT_IN;
            if (is_input)
                pending_nets.push_back(port.net);
        }
    }

    const bool needs_default_clock = domain < 0;
    return needs_default_clock ? clock_domain("W0") : domain;
}

void SlgImpl::emit_placement()
{
    const auto &path = ctx->args.options.at("placement").as<std::string>();

    std::ofstream output_file(path);
    const bool failed_to_open = !output_file;
    if (failed_to_open)
        log_error("slg47910: cannot open placement output '%s'\n", path.c_str());

    // Encode the LUT truth tables as hexadecimal strings so json11 preserves all 64 bits.
    auto hex_init = [&](const CellInfo *cell) {
        const uint64_t truth_table = uint64_t(param(cell, id_INIT));
        return stringf("0x%016" PRIx64, truth_table);
    };

    auto pins = [&](BelId bel, std::initializer_list<IdString> ports) {
        Json::array result;
        for (auto port : ports) {
            result.emplace_back(in_pin(bel, port));
        }

        return result;
    };

    std::map<std::string, PlacementClock> clocks;
    std::map<std::string, int> domains;
    Json::array clock_inputs;

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_clock_input = cell->type == id_SLG_CLKIN && cell->bel != BelId();
        if (!is_placed_clock_input)
            continue;

        std::string net = net_of(cell.get(), id_PAD);
        PlacementClock clock{text(cell.get(), id_CLK_TOKEN), text(cell.get(), id_CLK_SIDE),
                             int(param(cell.get(), id_CLK_DOMAIN))};

        clocks[net] = clock;
        domains[net] = clock.domain;

        clock_inputs.emplace_back(Json::object{
                {"name", name.str(ctx)},
                {"port", name.str(ctx).substr(5)},
                {"net", net},
                {"token", clock.token},
                {"side", clock.side},
                {"domain", clock.domain},
                {"inverted", int(param(cell.get(), id_CLK_INV))},
        });
    }

    auto add_clock = [&](Json::object &record, const CellInfo *cell) {
        std::string net = net_of(cell, id_CLK);
        const bool has_clock = clocks.count(net) != 0;
        PlacementClock clock = has_clock ? clocks.at(net) : PlacementClock();

        record["clk_net"] = net;
        record["clk_domain"] = clock.domain;
        record["clk_token"] = clock.token;
        record["clk_side"] = clock.side;
    };

    Json::array luts;
    Json::array ffs;
    Json::array carries;
    Json::array wide_muxes;
    Json::array rams;
    Json::array iobs;

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_lut = cell->type == id_SLG_LUT && cell->bel != BelId();
        if (!is_placed_lut)
            continue;

        Loc location = ctx->getBelLocation(cell->bel);
        Json::object lut{
                {"name", name.str(ctx)},
                {"x", location.x},
                {"y", location.y},
                {"slice", location.z},
                {"init", hex_init(cell.get())},
                {"pins", pins(cell->bel, {id_I0, id_I1, id_I2, id_I3, id_I4, id_I5})},
        };

        // With I5 high, both LUT halves share the same five inputs.
        const CellInfo *lower = bound_at(location, LUTL_Z + location.z);
        const bool has_lower_lut = lower != nullptr;
        if (has_lower_lut) {
            lut["lower"] = lower->name.str(ctx);
            lut["init_lower"] = hex_init(lower);
        }

        luts.emplace_back(std::move(lut));
    }

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_ff = cell->type == id_SLG_FF && cell->bel != BelId();
        if (!is_placed_ff)
            continue;

        Loc location = ctx->getBelLocation(cell->bel);
        const WireId data_pin = ctx->getBelPinWire(cell->bel, id_D);
        WireId data_source = uphill_bound(data_pin);
        const bool is_second_ff = location.z >= OFF_Z;
        const bool is_data_unrouted = data_source == WireId();

        Json::object ff{
                {"name", name.str(ctx)},
                {"x", location.x},
                {"y", location.y},
                {"slice", location.z % SLICES_PER_SITE},
                {"slot", is_second_ff ? "OXQ" : "XQ"},
                {"ff_type", text(cell.get(), id_FF_TYPE)},
                {"init", int(param(cell.get(), id_INIT))},
                {"d_source", is_data_unrouted ? "" : ctx->getWireType(data_source).str(ctx)},
                {"d_pin", in_pin(cell->bel, id_D)},
                {"clk_pin", in_pin(cell->bel, id_CLK)},
                {"ce_pin", in_pin(cell->bel, id_CE)},
                {"sr_pin", in_pin(cell->bel, id_R)},
                {"ce_net", net_of(cell.get(), id_CE, "CE_CONST")},
                {"sr_net", net_of(cell.get(), id_R, "R_CONST")},
                {"is_c_inverted", int(param(cell.get(), id_IS_C_INVERTED))},
                {"is_r_inverted", int(param(cell.get(), id_IS_R_INVERTED))},
                {"is_s_inverted", int(param(cell.get(), id_IS_S_INVERTED))},
                {"is_d_inverted", int(param(cell.get(), id_IS_D_INVERTED))},
        };

        add_clock(ff, cell.get());
        ffs.emplace_back(std::move(ff));
    }

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_carry = cell->type == id_SLG_CARRY && cell->bel != BelId();
        if (!is_placed_carry)
            continue;
        Loc location = ctx->getBelLocation(cell->bel);

        // Check whether the sum or carry drives the xMUX pin.
        auto drives_xmux = [&](IdString port) {
            const WireId port_wire = ctx->getBelPinWire(cell->bel, port);
            const WireId output_wire = downhill_bound(port_wire);
            return pin_of(output_wire, "SPO_") >= 0;
        };

        const bool sum_drives_xmux = drives_xmux(id_O);
        const bool carry_drives_xmux = !sum_drives_xmux && drives_xmux(id_CO);

        carries.emplace_back(Json::object{
                {"name", name.str(ctx)},
                {"x", location.x},
                {"y", location.y},
                {"slice", location.z - CARRY_Z},
                {"ci", int(param(cell.get(), id_CI_CONST, -1))},
                {"di", int(param(cell.get(), id_DI_CONST, -1))},
                {"di_pin", in_pin(cell->bel, id_DI)},
                {"xmux", sum_drives_xmux ? "S" : (carry_drives_xmux ? "C" : "")},
        });
    }

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_mux = cell->type.in(id_SLG_MUXF7, id_SLG_MUXF8) && cell->bel != BelId();

        if (!is_placed_mux)
            continue;

        Loc location = ctx->getBelLocation(cell->bel);
        const WireId output_pin = ctx->getBelPinWire(cell->bel, id_O);
        WireId output_wire = downhill_bound(output_pin);

        wide_muxes.emplace_back(Json::object{
                {"name", name.str(ctx)},
                {"x", location.x},
                {"y", location.y},
                {"slice", MUXF_SLICE[location.z - MUXF_Z]},
                {"sel_pin", in_pin(cell->bel, id_S)},
                {"xmux", int(pin_of(output_wire, "SPO_") >= 0)},
        });
    }

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_ram = cell->type == id_SLG_RAM && cell->bel != BelId();
        if (!is_placed_ram)
            continue;

        Loc location = ctx->getBelLocation(cell->bel);
        Json::object ram{
                {"name", name.str(ctx)},
                {"x", location.x},
                {"y", location.y},
                {"ram_type", text(cell.get(), id_RAM_TYPE)},
                {"init", text(cell.get(), id_INIT)},
                {"we_pin", in_pin(cell->bel, id_WE)},
                {"m5_pins", pins(cell->bel, {id_A_I4, id_B_I4, id_C_I4, id_D_I4})},
                {"xi_pins", pins(cell->bel, {id_A_XI, id_B_XI, id_C_XI, id_D_XI})},
        };

        add_clock(ram, cell.get());
        rams.emplace_back(std::move(ram));
    }

    Json::array held;
    Json::array bram_clocks;
    Json::array gpio;

    for (const auto &control : held_controls) {
        held.emplace_back(Json::object{
                {"x", control.x},
                {"y", control.y},
                {"out", control.out},
                {"value", control.value},
                {"bram", int(is_bram_pad(control.y, control.x))},
        });
    }

    for (const auto &[mux, token] : side_clocks) {
        bram_clocks.emplace_back(Json::object{{"mux", mux}, {"token", token}});
    }

    for (const auto &[index, cfg] : gpio_configs) {
        gpio.emplace_back(Json::object{
                {"gpio", index},
                {"pullup", cfg.pullup},
                {"drive", cfg.drive},
                {"open_drain", cfg.open_drain},
        });
    }

    for (auto &[name, cell] : ctx->cells) {
        const bool is_placed_io = cell->type == id_SLG_IOB && cell->bel != BelId();
        if (!is_placed_io)
            continue;
        Loc location = ctx->getBelLocation(cell->bel);

        // A connection to PAD or OE makes this an output, even for an OE-only control.
        const bool is_output = cell->ports.count(id_PAD) != 0 || cell->ports.count(id_OE) != 0;

        const char *direction = is_output ? "output" : "input";

        const WireId data_pin = ctx->getBelPinWire(cell->bel, id_PAD);
        const WireId enable_pin = ctx->getBelPinWire(cell->bel, id_OE);
        const WireId data_site_pin = uphill_bound(data_pin);
        const WireId enable_site_pin = uphill_bound(enable_pin);
        const WireId data_wire = uphill_bound(data_site_pin);
        const WireId enable_wire = uphill_bound(enable_site_pin);

        bool has_output_ff = param(cell.get(), id_OUT_FF) != 0;
        bool has_input_ff = param(cell.get(), id_IN_FF) != 0;
        int output_clock_domain = 0;
        int input_clock_domain = 0;

        const bool has_registered_output_clock = has_output_ff && output_ff_clocks.count(cell->name) != 0;

        if (has_registered_output_clock) {
            std::string clock_name = output_ff_clocks.at(cell->name)->name.str(ctx);
            const bool has_domain = domains.count(clock_name) != 0;
            output_clock_domain = has_domain ? domains.at(clock_name) : 0;
        } else if (is_output) {
            output_clock_domain = output_domain(cell.get(), domains);
        }

        const bool has_registered_input_clock = has_input_ff && input_ff_clocks.count(cell->name) != 0;

        if (has_registered_input_clock) {
            std::string clock_name = input_ff_clocks.at(cell->name)->name.str(ctx);
            const bool has_domain = domains.count(clock_name) != 0;
            input_clock_domain = has_domain ? domains.at(clock_name) : 0;
        }

        Json::array inputs;
        const bool uses_input0 = cell->getPort(id_IN0) != nullptr;
        if (uses_input0)
            inputs.emplace_back(0);

        const bool uses_input1 = cell->getPort(id_IN1) != nullptr;
        if (uses_input1)
            inputs.emplace_back(1);

        const bool is_data_unrouted = data_wire == WireId();
        const bool is_enable_unrouted = enable_wire == WireId();

        Json::object io_cell{
                {"name", name.str(ctx)},
                {"gx", location.x},
                {"gy", location.y},
                {"dir", direction},
                {"pad_in_pin", in_pin(cell->bel, id_PAD)},
                {"pad_in_sm", is_data_unrouted ? "" : ctx->getWireName(data_wire).str(ctx)},
                {"net", net_of(cell.get(), id_PAD)},
                {"control", int(cell->attrs.count(id_CONTROL))},
                {"bram", int(is_bram_pad(location.y, location.x))},
                {"oe_sm", is_enable_unrouted ? "" : ctx->getWireName(enable_wire).str(ctx)},
                {"oe_net", net_of(cell.get(), id_OE)},
                {"domain", output_clock_domain},
                {"out_ff", int(has_output_ff)},
                {"in_ff", int(has_input_ff)},
                {"in_ff_domain", input_clock_domain},
                {"inputs", std::move(inputs)},
        };

        iobs.emplace_back(std::move(io_cell));
    }

    Json::object placement{
            {"luts", std::move(luts)},
            {"ffs", std::move(ffs)},
            {"carries", std::move(carries)},
            {"muxfs", std::move(wide_muxes)},
            {"rams", std::move(rams)},
            {"clocks", std::move(clock_inputs)},
            {"held_controls", std::move(held)},
            {"bram_clocks", std::move(bram_clocks)},
            {"brams", std::string(bram_blocks.begin(), bram_blocks.end())},
            {"gpio_config", std::move(gpio)},
            {"iobs", std::move(iobs)},
    };

    output_file << Json(std::move(placement)).dump() << '\n';
    output_file.close();

    const bool failed_to_write = !output_file;
    if (failed_to_write)
        log_error("slg47910: failed to write placement output '%s'\n", path.c_str());
}

void SlgImpl::emit_routing()
{
    const auto &path = ctx->args.options.at("routing").as<std::string>();
    std::ofstream output_file(path);
    const bool failed_to_open = !output_file;
    if (failed_to_open)
        log_error("slg47910: cannot open routing output '%s'\n", path.c_str());

    Json::array nets;
    for (auto &[name, net] : ctx->nets) {

        Json::array pips;
        for (const auto &[wire, info] : net->wires) {

            PipId pip = info.pip;
            const bool is_root_wire = pip == PipId();
            if (is_root_wire)
                continue;

            const WireId source_wire = ctx->getPipSrcWire(pip);
            const WireId sink_wire = ctx->getPipDstWire(pip);
            const IdString pip_type(chip_pip_info(ctx->chip_info, pip).type);

            pips.emplace_back(Json::array{
                    ctx->getWireName(source_wire).str(ctx),
                    ctx->getWireName(sink_wire).str(ctx),
                    pip_type.str(ctx),
            });
        }

        const bool is_unrouted = pips.empty();
        if (is_unrouted)
            continue;

        nets.emplace_back(Json::object{
                {"name", name.str(ctx)},
                {"pips", std::move(pips)},
        });
    }

    Json::object routing{{"nets", std::move(nets)}};
    output_file << Json(std::move(routing)).dump() << '\n';
    output_file.close();

    const bool failed_to_write = !output_file;
    if (failed_to_write)
        log_error("slg47910: failed to write routing output '%s'\n", path.c_str());
}

void SlgImpl::postRoute()
{
    const bool should_emit_placement = ctx->args.options.count("placement") != 0;
    if (should_emit_placement)
        emit_placement();

    const bool should_emit_routing = ctx->args.options.count("routing") != 0;
    if (should_emit_routing)
        emit_routing();
    time_other_corners();
}

} // namespace slg47910

NEXTPNR_NAMESPACE_END
