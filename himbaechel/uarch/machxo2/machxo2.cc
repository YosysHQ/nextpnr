/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2018  Claire Xenia Wolf <claire@yosyshq.com>
 *  Copyright (C) 2021  William D. Jones <wjones@wdj-consulting.com>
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

#include <boost/iostreams/device/mapped_file.hpp>
#include <boost/range/adaptor/reversed.hpp>
#include <filesystem>
#include <map>
#include <sstream>

#include "command.h"
#include "extra_data.h"
#include "himbaechel_api.h"
#include "log.h"
#define GEN_INIT_CONSTIDS
#include "machxo2.h"
#include "machxo2_available.h"
#include "nextpnr.h"
#include "placer_heap.h"
#include "util.h"

#define HIMBAECHEL_CONSTIDS "uarch/machxo2/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace machxo2 {

namespace {

const void *get_himbaechel_chipdb(boost::iostreams::mapped_file_source &file, const std::string &filename)
{
    std::string full_filename = proc_share_dirname() + "himbaechel/" + filename;
    if (!std::filesystem::exists(full_filename))
        return nullptr;
    file.open(full_filename);
    if (!file.is_open())
        return nullptr;
    return file.data();
}

const MachXO2ChipExtraDataPOD *get_extra_data(const RelPtr<ChipInfoPOD> *db_ptr)
{
    return reinterpret_cast<const MachXO2ChipExtraDataPOD *>(db_ptr->get()->extra_data.get());
}

static void get_chip_info(std::string device, std::string *chipdb_name, std::string *device_name,
                          std::string *package_name, int *device_speed)
{
    std::stringstream ss(available_devices);
    std::string name;
    while (getline(ss, name, ';')) {
        std::string chipdb = stringf("machxo2/chipdb-%s.bin", name.c_str());
        boost::iostreams::mapped_file_source file;
        auto db_ptr = reinterpret_cast<const RelPtr<ChipInfoPOD> *>(get_himbaechel_chipdb(file, chipdb));
        if (!db_ptr)
            continue; // chipdb not available
        for (auto &chip : get_extra_data(db_ptr)->variants) {
            for (auto &pkg : chip.packages) {
                for (auto &speedgrade : chip.speeds) {
                    for (auto &rating : chip.suffixes) {
                        std::string devname = stringf("%s-%d%s%s", chip.name.get(), speedgrade.speed,
                                                      pkg.short_name.get(), rating.suffix.get());
                        if (device == devname) {
                            *chipdb_name = chipdb;
                            *package_name = pkg.name.get();
                            *device_name = chip.name.get();
                            *device_speed = speedgrade.speed;
                            return;
                        }
                    }
                }
            }
        }
    }
}

static void list_devices()
{
    log("Supported devices: \n");
    std::stringstream ss(available_devices);
    std::string name;
    while (getline(ss, name, ';')) {
        std::string chipdb = stringf("machxo2/chipdb-%s.bin", name.c_str());
        boost::iostreams::mapped_file_source file;
        auto db_ptr = reinterpret_cast<const RelPtr<ChipInfoPOD> *>(get_himbaechel_chipdb(file, chipdb));
        if (!db_ptr)
            continue; // chipdb not available
        for (auto &chip : get_extra_data(db_ptr)->variants) {
            for (auto &pkg : chip.packages) {
                for (auto &speedgrade : chip.speeds) {
                    for (auto &rating : chip.suffixes) {
                        log("    %s-%d%s%s\n", chip.name.get(), speedgrade.speed, pkg.short_name.get(),
                            rating.suffix.get());
                    }
                }
            }
        }
    }
}

} // namespace

po::options_description MachXO2Impl::getUArchOptions()
{
    po::options_description specific("MachXO2 specific options");
    specific.add_options()("list-devices", "list all supported device names");
    specific.add_options()("textcfg", po::value<std::string>(), "textual configuration in Trellis format to write");

    specific.add_options()("lpf", po::value<std::vector<std::string>>(), "LPF pin constraint file(s)");
    specific.add_options()("lpf-allow-unconstrained", "don't require LPF file(s) to constrain all IO");

    specific.add_options()("disable-router-lutperm", "don't allow the router to permute LUT inputs");

    return specific;
}

void MachXO2Impl::init_database(Arch *arch)
{
    init_uarch_constids(arch);
    if (arch->args.options.count("list-devices")) {
        list_devices();
        exit(0);
    }
    std::string chipdb;
    get_chip_info(device, &chipdb, &device_name, &package_name, &device_speed);
    if (chipdb.empty())
        log_error("Unsupported MachXO2/XO3 device.\n");
    arch->load_chipdb(chipdb);
    arch->set_speed_grade(std::to_string(device_speed));
    arch->set_package(package_name);
}

void MachXO2Impl::init(Context *ctx)
{
    HimbaechelAPI::init(ctx);
    ctx->ripup_penalty = 400;
    tile_status.resize(ctx->chip_info->tile_insts.size());
    for (auto bel : ctx->getBels()) {
        auto &ts = tile_status.at(bel.tile);
        if (ts.lts == nullptr && ctx->getBelType(bel) == id_TRELLIS_COMB) {
            // Is a logic tile
            ts.lts = new LogicTileStatus();
        }
    }
    lutperm_allowed.resize(ctx->chip_info->width * ctx->chip_info->height * 4);
}

void MachXO2Impl::preRoute()
{
    disable_router_lutperm = ctx->args.options.count("disable-router-lutperm");
    setup_wire_locations();

    assignArchInfo();
    route_globals();
}

void MachXO2Impl::postRoute()
{
    const ArchArgs &args = ctx->args;
    if (args.options.count("textcfg"))
        write_bitstream(args.options.at("textcfg").as<std::string>());
}

const MachXO2TileExtraDataPOD *tile_extra_data(const ChipInfoPOD *chip, int tile)
{
    return reinterpret_cast<const MachXO2TileExtraDataPOD *>(chip->tile_insts[tile].extra_data.get());
}

std::string MachXO2Impl::get_tile_by_type_loc(int row, int col, const std::string &type) const
{
    IdString type_id = ctx->id(type);
    auto tileloc = tile_extra_data(ctx->chip_info, tile_by_xy(ctx->chip_info, col, row));
    for (auto &tn : tileloc->tiles) {
        if (tn.type == type_id.index)
            return IdString(tn.name).str(ctx);
    }
    NPNR_ASSERT_FALSE_STR("no tile at (" + std::to_string(col) + ", " + std::to_string(row) + ") with type " + type);
}

std::string MachXO2Impl::get_tile_by_type_loc(int row, int col, const std::set<std::string> &type) const
{
    auto tileloc = tile_extra_data(ctx->chip_info, tile_by_xy(ctx->chip_info, col, row));
    for (auto &tn : tileloc->tiles) {
        if (type.count(IdString(tn.type).str(ctx)))
            return IdString(tn.name).str(ctx);
    }
    NPNR_ASSERT_FALSE_STR("no tile at (" + std::to_string(col) + ", " + std::to_string(row) + ") with type in set");
}

std::string MachXO2Impl::get_tile_by_type(const std::string &type) const
{
    IdString type_id = ctx->id(type);
    for (int i = 0; i < ctx->chip_info->tile_insts.ssize(); i++) {
        auto tileloc = tile_extra_data(ctx->chip_info, i);
        for (auto &tn : tileloc->tiles)
            if (tn.type == type_id.index)
                return IdString(tn.name).str(ctx);
    }
    NPNR_ASSERT_FALSE_STR("no tile with type " + type);
}

std::string MachXO2Impl::get_pip_tilename(PipId pip) const
{
    auto tileloc = tile_extra_data(ctx->chip_info, pip.tile);
    for (auto &tn : tileloc->tiles) {
        if (tn.type == int32_t(chip_pip_info(ctx->chip_info, pip).type))
            return IdString(tn.name).str(ctx);
    }
    NPNR_ASSERT_FALSE("failed to find Pip tile");
}

bool MachXO2Impl::is_spine_row(int row) const
{
    const auto &spines = reinterpret_cast<const MachXO2ChipExtraDataPOD *>(ctx->chip_info->extra_data.get())->spines;
    for (auto spine : spines) {
        if (row == spine)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------

delay_t MachXO2Impl::estimateDelay(WireId src, WireId dst) const
{
    int num_uh = 0;
    for (auto uh : ctx->getPipsUphill(dst)) {
        if (++num_uh >= 6)
            break;
        if (ctx->getPipSrcWire(uh) == src)
            return ctx->getPipDelay(uh).maxDelay();
    }

    auto est_location = [&](WireId w) -> std::pair<int, int> {
        auto bel_pins = ctx->getWireBelPins(w);
        auto pips_downhill = ctx->getPipsDownhill(w);
        auto pips_uphill = ctx->getPipsUphill(w);
        Loc loc;
        if (w == gsrclk_wire) {
            auto phys_wire = ctx->getPipSrcWire(*(pips_uphill.begin()));
            tile_xy(ctx->chip_info, phys_wire.tile, loc.x, loc.y);
        } else if (bel_pins.begin() != bel_pins.end()) {
            loc = ctx->getBelLocation((*bel_pins.begin()).bel);
        } else if (pips_downhill.begin() != pips_downhill.end()) {
            loc = ctx->getPipLocation(*pips_downhill.begin());
        } else if (pips_uphill.begin() != pips_uphill.end()) {
            loc = ctx->getPipLocation(*pips_uphill.begin());
        } else {
            tile_xy(ctx->chip_info, w.tile, loc.x, loc.y);
        }
        return std::make_pair(loc.x, loc.y);
    };

    auto src_loc = est_location(src);
    std::pair<int, int> dst_loc;
    if (wire_loc_overrides.count(dst)) {
        dst_loc = wire_loc_overrides.at(dst);
    } else {
        dst_loc = est_location(dst);
    }

    int dx = abs(src_loc.first - dst_loc.first), dy = abs(src_loc.second - dst_loc.second);

    return (500 - 22 * device_speed) *
           (6 + std::max(dx - 5, 0) + std::max(dy - 5, 0) + 2 * (std::min(dx, 5) + std::min(dy, 5)));
}

BoundingBox MachXO2Impl::getRouteBoundingBox(WireId src, WireId dst) const
{
    BoundingBox bb;

    Loc src_l, dst_l;
    tile_xy(ctx->chip_info, src.tile, src_l.x, src_l.y);
    tile_xy(ctx->chip_info, dst.tile, dst_l.x, dst_l.y);
    bb.x0 = src_l.x;
    bb.y0 = src_l.y;
    bb.x1 = src_l.x;
    bb.y1 = src_l.y;

    auto extend = [&](int x, int y) {
        bb.x0 = std::min(bb.x0, x);
        bb.x1 = std::max(bb.x1, x);
        bb.y0 = std::min(bb.y0, y);
        bb.y1 = std::max(bb.y1, y);
    };

    auto est_location = [&](WireId w) -> std::pair<int, int> {
        auto bel_pins = ctx->getWireBelPins(w);
        auto pips_downhill = ctx->getPipsDownhill(w);
        auto pips_uphill = ctx->getPipsUphill(w);
        Loc loc;
        if (w == gsrclk_wire) {
            auto phys_wire = ctx->getPipSrcWire(*(pips_uphill.begin()));
            tile_xy(ctx->chip_info, phys_wire.tile, loc.x, loc.y);
        } else if (bel_pins.begin() != bel_pins.end()) {
            loc = ctx->getBelLocation((*bel_pins.begin()).bel);
        } else if (pips_downhill.begin() != pips_downhill.end()) {
            loc = ctx->getPipLocation(*pips_downhill.begin());
        } else if (pips_uphill.begin() != pips_uphill.end()) {
            loc = ctx->getPipLocation(*pips_uphill.begin());
        } else {
            tile_xy(ctx->chip_info, w.tile, loc.x, loc.y);
        }
        return std::make_pair(loc.x, loc.y);
    };

    auto src_loc = est_location(src);
    extend(src_loc.first, src_loc.second);
    if (wire_loc_overrides.count(src)) {
        extend(wire_loc_overrides.at(src).first, wire_loc_overrides.at(src).second);
    }
    std::pair<int, int> dst_loc;
    extend(dst_l.x, dst_l.y);
    if (wire_loc_overrides.count(dst)) {
        dst_loc = wire_loc_overrides.at(dst);
    } else {
        dst_loc = est_location(dst);
    }
    extend(dst_loc.first, dst_loc.second);
    return bb;
}

delay_t MachXO2Impl::predictDelay(BelId src_bel, IdString src_pin, BelId dst_bel, IdString dst_pin) const
{
    if ((src_pin == id_FCO && dst_pin == id_FCI) || dst_pin.in(id_FXA, id_FXB) || (src_pin == id_F && dst_pin == id_DI))
        return 0;
    auto driver_loc = ctx->getBelLocation(src_bel);
    auto sink_loc = ctx->getBelLocation(dst_bel);
    // Encourage use of direct interconnect
    //   exact LUT input doesn't matter as they can be permuted by the router...
    if (driver_loc.x == sink_loc.x && driver_loc.y == sink_loc.y) {
        if (dst_pin.in(id_A, id_B, id_C, id_D) && src_pin == id_Q) {
            int lut = (sink_loc.z >> lc_idx_shift), ff = (driver_loc.z >> lc_idx_shift);
            if (lut == ff)
                return 0;
        }
        if (dst_pin.in(id_A, id_B, id_C, id_D) && src_pin == id_F) {
            int l0 = (driver_loc.z >> lc_idx_shift);
            if (l0 != 1 && l0 != 6)
                return 0;
        }
    }

    int dx = abs(driver_loc.x - sink_loc.x), dy = abs(driver_loc.y - sink_loc.y);

    return (250 - 22 * device_speed) *
           (3 + std::max(dx - 5, 0) + std::max(dy - 5, 0) + 2 * (std::min(dx, 5) + std::min(dy, 5)));
}

void MachXO2Impl::configurePlacerHeap(PlacerHeapCfg &cfg)
{
    cfg.criticalityExponent = 4;
    cfg.ioBufTypes.insert(id_TRELLIS_IO);

    cfg.cellGroups.emplace_back();
    cfg.cellGroups.back().insert(id_TRELLIS_COMB);
    cfg.cellGroups.back().insert(id_TRELLIS_FF);
    cfg.cellGroups.back().insert(id_TRELLIS_RAMW);
    cfg.placeAllAtOnce = true;

    cfg.beta = 0.75;
}

// -----------------------------------------------------------------------

bool MachXO2Impl::get_delay_from_tmg_db(IdString tctype, IdString from, IdString to, DelayQuad &delay) const
{
    auto fnd_dk = celldelay_cache.find({tctype, from, to});
    if (fnd_dk != celldelay_cache.end()) {
        delay = fnd_dk->second.second;
        return fnd_dk->second.first;
    }
    int type_idx = ctx->get_cell_timing_idx(tctype);
    if (type_idx != -1) {
        if (ctx->lookup_cell_delay(type_idx, from, to, delay)) {
            celldelay_cache[{tctype, from, to}] = std::make_pair(true, delay);
            return true;
        }
        celldelay_cache[{tctype, from, to}] = std::make_pair(false, DelayQuad());
        return false;
    }
    NPNR_ASSERT_FALSE("failed to find timing cell in db");
}

void MachXO2Impl::get_setuphold_from_tmg_db(IdString tctype, IdString clock, IdString port, DelayPair &setup,
                                            DelayPair &hold) const
{
    int type_idx = ctx->get_cell_timing_idx(tctype);
    if (type_idx != -1) {
        auto reg_arcs = ctx->lookup_cell_seq_timings(type_idx, port);
        if (reg_arcs != nullptr) {
            for (auto &sh : *reg_arcs) {
                if (sh.clock == clock.index) {
                    setup.max_delay = sh.setup.slow_max;
                    setup.min_delay = sh.setup.fast_min;
                    hold.max_delay = sh.hold.slow_max;
                    hold.min_delay = sh.hold.fast_min;
                    return;
                }
            }
        }
    }
    NPNR_ASSERT_FALSE("failed to find timing cell in db");
}

bool MachXO2Impl::getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort, DelayQuad &delay) const
{
    // Data for -8 grade
    if (cell->type == id_TRELLIS_COMB) {
        bool has_carry = cell_info.at(cell->flat_index).combInfo.flags & MachXO2CellInfo::COMB_CARRY;
        IdString tmg_type =
                has_carry ? (((cell->constr_z >> lc_idx_shift) % 2) ? id_TRELLIS_COMB_CARRY1 : id_TRELLIS_COMB_CARRY0)
                          : id_TRELLIS_COMB;
        if (fromPort.in(id_A, id_B, id_C, id_D, id_M, id_F1, id_FXA, id_FXB, id_FCI))
            return get_delay_from_tmg_db(tmg_type, fromPort, toPort, delay);
        else
            return false;
    } else if (cell->type == id_TRELLIS_FF) {
        return false;
    } else if (cell->type == id_TRELLIS_RAMW) {
        if ((fromPort == id_A0 && toPort == id_WADO0) || (fromPort == id_A1 && toPort == id_WDO0) ||
            (fromPort == id_B0 && toPort == id_WADO1) || (fromPort == id_B1 && toPort == id_WDO1) ||
            (fromPort == id_C0 && toPort == id_WADO2) || (fromPort == id_C1 && toPort == id_WDO2) ||
            (fromPort == id_D0 && toPort == id_WADO3) || (fromPort == id_D1 && toPort == id_WDO3)) {
            delay = DelayQuad(0);
            return true;
        }
        return false;
    } else if (cell->type == id_DCCA) {
        if (fromPort == id_CLKI && toPort == id_CLKO) {
            delay = DelayQuad(0);
            return true;
        }
        return false;
    } else if (cell->type == id_DP8KC) {
        return false;
    } else {
        return false;
    }
}

TimingPortClass MachXO2Impl::getPortTimingClass(const CellInfo *cell, IdString port, int &clockInfoCount) const
{
    auto disconnected = [cell](IdString p) { return !cell->ports.count(p) || cell->ports.at(p).net == nullptr; };
    clockInfoCount = 0;
    if (cell->type == id_TRELLIS_COMB) {
        if (port == id_WCK)
            return TMG_CLOCK_INPUT;
        if (port.in(id_A, id_B, id_C, id_D, id_FCI, id_FXA, id_FXB, id_F1))
            return TMG_COMB_INPUT;
        if (port == id_F && disconnected(id_A) && disconnected(id_B) && disconnected(id_C) && disconnected(id_D) &&
            disconnected(id_FCI))
            return TMG_IGNORE; // LUT with no inputs is a constant
        if (port.in(id_F, id_FCO, id_OFX))
            return TMG_COMB_OUTPUT;
        if (port == id_M)
            return TMG_COMB_INPUT;
        if (port.in(id_WD, id_WAD0, id_WAD1, id_WAD2, id_WAD3, id_WRE)) {
            clockInfoCount = 1;
            return TMG_REGISTER_INPUT;
        }
        return TMG_IGNORE;
    } else if (cell->type == id_TRELLIS_FF) {
        bool using_m = (cell_info.at(cell->flat_index).ffInfo.flags & MachXO2CellInfo::FF_M_USED);
        if (port == id_CLK)
            return TMG_CLOCK_INPUT;
        if (port == id_DI || (using_m && (port == id_M)) || port.in(id_CE, id_LSR)) {
            clockInfoCount = 1;
            return TMG_REGISTER_INPUT;
        }
        if (port == id_Q) {
            clockInfoCount = 1;
            return TMG_REGISTER_OUTPUT;
        }
        return TMG_IGNORE;
    } else if (cell->type == id_TRELLIS_RAMW) {
        if (port.in(id_A0, id_A1, id_B0, id_B1, id_C0, id_C1, id_D0, id_D1))
            return TMG_COMB_INPUT;
        if (port.in(id_WDO0, id_WDO1, id_WDO2, id_WDO3, id_WADO0, id_WADO1, id_WADO2, id_WADO3))
            return TMG_COMB_OUTPUT;
        return TMG_IGNORE;
    } else if (cell->type == id_TRELLIS_IO) {
        if (port.in(id_T, id_I))
            return TMG_ENDPOINT;
        if (port == id_O)
            return TMG_STARTPOINT;
        return TMG_IGNORE;
    } else if (cell->type == id_DCCA) {
        if (port == id_CLKI)
            return TMG_COMB_INPUT;
        if (port == id_CLKO)
            return TMG_COMB_OUTPUT;
        return TMG_IGNORE;
    } else if (cell->type == id_DP8KC) {
        if (port.in(id_CLKA, id_CLKB))
            return TMG_CLOCK_INPUT;
        std::string port_name = port.str(ctx);
        for (auto c : boost::adaptors::reverse(port_name)) {
            if (std::isdigit(c))
                continue;
            if (c == 'A' || c == 'B')
                clockInfoCount = 1;
            else
                NPNR_ASSERT_FALSE_STR("bad ram port");
            return (cell->ports.at(port).type == PORT_OUT) ? TMG_REGISTER_OUTPUT : TMG_REGISTER_INPUT;
        }
        NPNR_ASSERT_FALSE_STR("no timing type for RAM port '" + port.str(ctx) + "'");
    } else if (cell->type == id_EHXPLLJ) {
        return TMG_IGNORE;
    } else if (cell->type.in(id_SEDFA, id_GSR, id_JTAGF)) {
        return (cell->ports.at(port).type == PORT_OUT) ? TMG_STARTPOINT : TMG_ENDPOINT;
    } else if (cell->type.in(id_OSCH, id_OSCJ)) {
        if (port == id_OSC)
            return TMG_GEN_CLOCK;
        else
            return TMG_IGNORE;
    } else if (cell->type == id_CLKDIVC) {
        if (port == id_CLKI)
            return TMG_CLOCK_INPUT;
        else if (port.in(id_RST, id_ALIGNWD))
            return TMG_ENDPOINT;
        else if (port == id_CDIVX)
            return TMG_GEN_CLOCK;
        else
            NPNR_ASSERT_FALSE("bad clkdiv port");
    } else {
        log_error("cell type '%s' is unsupported (instantiated as '%s')\n", cell->type.c_str(ctx),
                  cell->name.c_str(ctx));
    }
}

TimingClockingInfo MachXO2Impl::getPortClockingInfo(const CellInfo *cell, IdString port, int index) const
{
    TimingClockingInfo info;
    info.setup = DelayPair(0);
    info.hold = DelayPair(0);
    info.clockToQ = DelayQuad(0);
    if (cell->type == id_TRELLIS_COMB) {
        if (port.in(id_WD, id_WAD0, id_WAD1, id_WAD2, id_WAD3, id_WRE)) {
            if (port == id_WD)
                port = id_WD0;
            info.edge = (cell_info.at(cell->flat_index).combInfo.flags & MachXO2CellInfo::COMB_RAM_WCKINV)
                                ? FALLING_EDGE
                                : RISING_EDGE;
            info.clock_port = id_WCK;
            get_setuphold_from_tmg_db(id_TRELLIS_SLICE, id_WCK, port, info.setup, info.hold);
        }
    } else if (cell->type == id_TRELLIS_FF) {
        bool using_m = (cell_info.at(cell->flat_index).ffInfo.flags & MachXO2CellInfo::FF_M_USED);
        if (port.in(id_DI, id_CE, id_LSR) || (using_m && port == id_M)) {
            if (port == id_DI)
                port = id_DI0;
            if (port == id_M)
                port = id_M0;
            info.edge = (cell_info.at(cell->flat_index).ffInfo.flags & MachXO2CellInfo::FF_CLKINV) ? FALLING_EDGE
                                                                                                   : RISING_EDGE;
            info.clock_port = id_CLK;
            get_setuphold_from_tmg_db(id_TRELLIS_SLICE, id_CLK, port, info.setup, info.hold);
        } else {
            NPNR_ASSERT(port == id_Q);
            port = id_Q0;
            info.edge = (cell_info.at(cell->flat_index).ffInfo.flags & MachXO2CellInfo::FF_CLKINV) ? FALLING_EDGE
                                                                                                   : RISING_EDGE;
            info.clock_port = id_CLK;
            bool is_path = get_delay_from_tmg_db(id_TRELLIS_SLICE, id_CLK, port, info.clockToQ);
            NPNR_ASSERT(is_path);
        }
    } else if (cell->type == id_DP8KC) {
        std::string port_name = port.str(ctx);
        IdString half_clock;
        for (auto c : boost::adaptors::reverse(port_name)) {
            if (std::isdigit(c))
                continue;
            if (c == 'A') {
                half_clock = id_CLKA;
                break;
            } else if (c == 'B') {
                half_clock = id_CLKB;
                break;
            } else
                NPNR_ASSERT_FALSE_STR("bad ram port " + port.str(ctx));
        }
        if (cell_info.at(cell->flat_index).ramInfo.is_pdp) {
            bool is_output = cell->ports.at(port).type == PORT_OUT;
            // In PDP mode, all read signals are in CLKB domain and write signals in CLKA domain
            if (is_output ||
                port.in(id_OCEB, id_CEB, id_ADB5, id_ADB6, id_ADB7, id_ADB8, id_ADB9, id_ADB10, id_ADB11, id_ADB12))
                info.clock_port = id_CLKB;
            else
                info.clock_port = id_CLKA;
        } else {
            info.clock_port = half_clock;
        }
        info.edge = (str_or_default(cell->params, info.clock_port == id_CLKB ? id_CLKBMUX : id_CLKAMUX, "CLK") == "INV")
                            ? FALLING_EDGE
                            : RISING_EDGE;
        if (cell->ports.at(port).type == PORT_OUT) {
            bool is_path = get_delay_from_tmg_db(cell_info.at(cell->flat_index).ramInfo.regmode_timing_id, half_clock,
                                                 port, info.clockToQ);
            NPNR_ASSERT(is_path);
        } else {
            get_setuphold_from_tmg_db(cell_info.at(cell->flat_index).ramInfo.regmode_timing_id, half_clock, port,
                                      info.setup, info.hold);
        }
    }
    return info;
}

bool MachXO2Impl::slices_compatible(LogicTileStatus *lts) const
{
    if (lts == nullptr)
        return true;
    for (int sl = 0; sl < 4; sl++) {
        if (!lts->slices[sl].dirty) {
            if (!lts->slices[sl].valid)
                return false;
            continue;
        }
        lts->slices[sl].dirty = false;
        lts->slices[sl].valid = false;
        bool found_ff = false;
        uint8_t last_ff_flags = 0;
        IdString last_ce_sig;
        bool ramw_used = false;
        if (sl == 2 && lts->cells[((sl * 2) << lc_idx_shift) | BEL_RAMW] != nullptr)
            ramw_used = true;
        for (int l = 0; l < 2; l++) {
            bool comb_m_used = false;
            const MachXO2CellInfo *comb = lts->cells[((sl * 2 + l) << lc_idx_shift) | BEL_COMB];
            if (comb != nullptr) {
                uint8_t flags = comb->combInfo.flags;
                if (ramw_used && !(flags & MachXO2CellInfo::COMB_RAMW_BLOCK))
                    return false;
                if (flags & MachXO2CellInfo::COMB_MUX5) {
                    // MUX5 uses M signal and must be in LC 0
                    comb_m_used = true;
                    if (l != 0)
                        return false;
                }
                if (flags & MachXO2CellInfo::COMB_MUX6) {
                    // MUX6+ uses M signal and must be in LC 1
                    comb_m_used = true;
                    if (l != 1)
                        return false;
                    if (comb->combInfo.mux_fxad != nullptr &&
                        (comb->combInfo.mux_fxad->combInfo.flags & MachXO2CellInfo::COMB_MUX5)) {
                        // LUT6 structure must be rooted at SLICE 0 or 2
                        if (sl != 0 && sl != 2)
                            return false;
                    }
                }
                // LUTRAM must be in bottom two SLICEs only
                if ((flags & MachXO2CellInfo::COMB_LUTRAM) && (sl > 1))
                    return false;
                if (l == 1) {
                    // Carry usage must be the same for LCs 0 and 1 in a SLICE
                    const MachXO2CellInfo *comb0 = lts->cells[((sl * 2 + 0) << lc_idx_shift) | BEL_COMB];
                    if (comb0 && ((comb0->combInfo.flags & MachXO2CellInfo::COMB_CARRY) !=
                                  (flags & MachXO2CellInfo::COMB_CARRY)))
                        return false;
                }
            }

            const MachXO2CellInfo *ff = lts->cells[((sl * 2 + l) << lc_idx_shift) | BEL_FF];
            if (ff != nullptr) {
                uint8_t flags = ff->ffInfo.flags;
                if (comb_m_used && (flags & MachXO2CellInfo::FF_M_USED))
                    return false;
                if (found_ff) {
                    if ((flags & MachXO2CellInfo::FF_GSREN) != (last_ff_flags & MachXO2CellInfo::FF_GSREN))
                        return false;
                    if ((flags & MachXO2CellInfo::FF_CECONST) != (last_ff_flags & MachXO2CellInfo::FF_CECONST))
                        return false;
                    if ((flags & MachXO2CellInfo::FF_CEINV) != (last_ff_flags & MachXO2CellInfo::FF_CEINV))
                        return false;
                    if (ff->ffInfo.ce_sig != last_ce_sig)
                        return false;
                } else {
                    found_ff = true;
                    last_ff_flags = flags;
                    last_ce_sig = ff->ffInfo.ce_sig;
                }
            }
        }

        lts->slices[sl].valid = true;
    }
    if (lts->tile_dirty) {
        bool found_global_ff = false;
        bool found_global_dpram = false;
        bool global_lsrinv = false;
        bool global_clkinv = false;
        bool global_async = false;

        IdString clk_sig, lsr_sig;

        lts->tile_dirty = false;
        lts->tile_valid = false;

#define CHECK_EQUAL(x, y)                                                                                              \
    do {                                                                                                               \
        if ((x) != (y))                                                                                                \
            return false;                                                                                              \
    } while (0)
        for (int i = 0; i < 8; i++) {
            if (i < 4) {
                // DPRAM
                const MachXO2CellInfo *comb = lts->cells[(i << lc_idx_shift) | BEL_COMB];
                if (comb != nullptr && (comb->combInfo.flags & MachXO2CellInfo::COMB_LUTRAM)) {
                    if (found_global_dpram) {
                        CHECK_EQUAL(bool(comb->combInfo.flags & MachXO2CellInfo::COMB_RAM_WCKINV), global_clkinv);
                        CHECK_EQUAL(bool(comb->combInfo.flags & MachXO2CellInfo::COMB_RAM_WREINV), global_lsrinv);
                    } else {
                        global_clkinv = bool(comb->combInfo.flags & MachXO2CellInfo::COMB_RAM_WCKINV);
                        global_lsrinv = bool(comb->combInfo.flags & MachXO2CellInfo::COMB_RAM_WREINV);
                        found_global_dpram = true;
                    }
                }
            }
            // FF
            const MachXO2CellInfo *ff = lts->cells[(i << lc_idx_shift) | BEL_FF];
            if (ff != nullptr) {
                if (found_global_dpram) {
                    // Do not allow SLICEC to have FF if there is already RAMW in it
                    if (i == 4 || i == 5)
                        return false;
                    CHECK_EQUAL(bool(ff->ffInfo.flags & MachXO2CellInfo::FF_CLKINV), global_clkinv);
                    CHECK_EQUAL(bool(ff->ffInfo.flags & MachXO2CellInfo::FF_LSRINV), global_lsrinv);
                }
                if (found_global_ff) {
                    CHECK_EQUAL(ff->ffInfo.clk_sig, clk_sig);
                    CHECK_EQUAL(ff->ffInfo.lsr_sig, lsr_sig);
                    CHECK_EQUAL(bool(ff->ffInfo.flags & MachXO2CellInfo::FF_CLKINV), global_clkinv);
                    CHECK_EQUAL(bool(ff->ffInfo.flags & MachXO2CellInfo::FF_LSRINV), global_lsrinv);
                    CHECK_EQUAL(bool(ff->ffInfo.flags & MachXO2CellInfo::FF_ASYNC), global_async);

                } else {
                    clk_sig = ff->ffInfo.clk_sig;
                    lsr_sig = ff->ffInfo.lsr_sig;
                    global_clkinv = bool(ff->ffInfo.flags & MachXO2CellInfo::FF_CLKINV);
                    global_lsrinv = bool(ff->ffInfo.flags & MachXO2CellInfo::FF_LSRINV);
                    global_async = bool(ff->ffInfo.flags & MachXO2CellInfo::FF_ASYNC);
                    found_global_ff = true;
                }
            }
        }
#undef CHECK_EQUAL
        lts->tile_valid = true;
    } else {
        if (!lts->tile_valid)
            return false;
    }

    return true;
}

bool MachXO2Impl::isBelLocationValid(BelId bel, bool explain_invalid) const
{
    IdString bel_type = ctx->getBelType(bel);
    if (bel_type.in(id_TRELLIS_COMB, id_TRELLIS_FF, id_TRELLIS_RAMW)) {
        return slices_compatible(tile_status.at(bel.tile).lts);
    }
    return true;
}

void MachXO2Impl::prePlace()
{
    assignArchInfo();
    // Account for cells placed before placement started
    for (auto &cell : ctx->cells)
        if (cell.second->bel != BelId())
            notifyBelChange(cell.second->bel, cell.second.get());
}

void MachXO2Impl::setup_wire_locations()
{
    wire_loc_overrides.clear();
    for (auto &cell : ctx->cells) {
        CellInfo *ci = cell.second.get();
        if (ci->bel == BelId())
            continue;
        if (ci->type.in(/*id_ALU54B, id_MULT18X18D, id_DCUA, id_DDRDLL, id_DQSBUFM,*/ id_EHXPLLJ)) {
            for (auto &port : ci->ports) {
                if (port.second.net == nullptr)
                    continue;
                WireId pw = ctx->getBelPinWire(ci->bel, port.first);
                if (pw == WireId())
                    continue;
                if (port.second.type == PORT_OUT) {
                    for (auto dh : ctx->getPipsDownhill(pw)) {
                        WireId pip_dst = ctx->getPipDstWire(dh);
                        int x, y;
                        tile_xy(ctx->chip_info, pip_dst.tile, x, y);
                        wire_loc_overrides[pw] = std::make_pair(x, y);
                        break;
                    }
                } else {
                    for (auto uh : ctx->getPipsUphill(pw)) {
                        WireId pip_src = ctx->getPipSrcWire(uh);
                        int x, y;
                        tile_xy(ctx->chip_info, pip_src.tile, x, y);
                        wire_loc_overrides[pw] = std::make_pair(x, y);
                        break;
                    }
                }
            }
        }
    }
}

struct MachXO2Arch : HimbaechelArch
{
    MachXO2Arch() : HimbaechelArch("machxo2") {};
    bool match_device(const std::string &device) override
    {
        return device.size() > 5 && (device.substr(0, 5) == "LCMXO" || device.substr(0, 5) == "LAMXO");
    }
    std::unique_ptr<HimbaechelAPI> create(const std::string &device) override
    {
        return std::make_unique<MachXO2Impl>(device);
    }
} machXO2Arch;

} // namespace machxo2

NEXTPNR_NAMESPACE_END
