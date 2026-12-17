/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2021-23  gatecat <gatecat@ds0.me>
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

#include "himbaechel_api.h"
#include <algorithm>
#include <boost/iostreams/device/mapped_file.hpp>
#include <filesystem>
#include "chipdb.h"
#include "command.h"
#include "log.h"
#include "nextpnr.h"

NEXTPNR_NAMESPACE_BEGIN

void HimbaechelAPI::init(Context *ctx) { this->ctx = ctx; }

BelBucketId HimbaechelAPI::getBelBucketForBel(BelId bel) const { return ctx->getBelType(bel); }

BelBucketId HimbaechelAPI::getBelBucketForCellType(IdString cell_type) const { return cell_type; }

bool HimbaechelAPI::isValidBelForCellType(IdString cell_type, BelId bel) const
{
    return ctx->getBelType(bel) == cell_type;
}

delay_t HimbaechelAPI::estimateDelay(WireId src, WireId dst) const
{
    // TODO: configurable lookahead
    int sx, sy, dx, dy;
    tile_xy(ctx->chip_info, src.tile, sx, sy);
    tile_xy(ctx->chip_info, dst.tile, dx, dy);
    return 100 * (std::abs(dx - sx) + std::abs(dy - sy) + 2);
}

delay_t HimbaechelAPI::predictDelay(Loc src_loc, IdString src_pin, Loc dst_loc, IdString dst_pin) const
{
    return 100 * (std::abs(dst_loc.x - src_loc.x) + std::abs(dst_loc.y - src_loc.y));
}

BoundingBox HimbaechelAPI::getRouteBoundingBox(WireId src, WireId dst) const
{
    BoundingBox bb;
    int sx, sy, dx, dy;
    tile_xy(ctx->chip_info, src.tile, sx, sy);
    tile_xy(ctx->chip_info, dst.tile, dx, dy);
    bb.x0 = std::min(sx, dx);
    bb.y0 = std::min(sy, dy);
    bb.x1 = std::max(sx, dx);
    bb.y1 = std::max(sy, dy);
    return bb;
}

CellInfo *HimbaechelAPI::getClusterRootCell(ClusterId cluster) const
{
    return ctx->BaseArch::getClusterRootCell(cluster);
}
BoundingBox HimbaechelAPI::getClusterBounds(ClusterId cluster) const
{
    return ctx->BaseArch::getClusterBounds(cluster);
}
Loc HimbaechelAPI::getClusterOffset(const CellInfo *cell) const { return ctx->BaseArch::getClusterOffset(cell); }
bool HimbaechelAPI::isClusterStrict(const CellInfo *cell) const { return ctx->BaseArch::isClusterStrict(cell); }
bool HimbaechelAPI::getClusterPlacement(ClusterId cluster, BelId root_bel,
                                        std::vector<std::pair<CellInfo *, BelId>> &placement) const
{
    return ctx->BaseArch::getClusterPlacement(cluster, root_bel, placement);
}

void HimbaechelAPI::expandBoundingBox(BoundingBox &bb) const { ctx->BaseArch::expandBoundingBox(bb); }

bool HimbaechelAPI::getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort, DelayQuad &delay) const
{
    return ctx->get_cell_delay_default(cell, fromPort, toPort, delay);
}

TimingPortClass HimbaechelAPI::getPortTimingClass(const CellInfo *cell, IdString port, int &clockInfoCount) const
{
    return ctx->get_port_timing_class_default(cell, port, clockInfoCount);
}

TimingClockingInfo HimbaechelAPI::getPortClockingInfo(const CellInfo *cell, IdString port, int index) const
{
    return ctx->get_port_clocking_info_default(cell, port, index);
}

void HimbaechelAPI::configurePlacerStatic(PlacerStaticCfg &)
{
    log_error("This uarch does not support the 'static' placer.\n");
}

HimbaechelArch *HimbaechelArch::list_head;
HimbaechelArch::HimbaechelArch(const std::string &name) : name(name)
{
    list_next = HimbaechelArch::list_head;
    HimbaechelArch::list_head = this;
}
std::string HimbaechelArch::list()
{
    std::string result;
    HimbaechelArch *cursor = HimbaechelArch::list_head;
    while (cursor) {
        if (!result.empty())
            result += ", ";
        result += cursor->name;
        cursor = cursor->list_next;
    }
    return result;
}

HimbaechelArch *HimbaechelArch::find_match(const std::string &device)
{
    HimbaechelArch *cursor = HimbaechelArch::list_head;
    while (cursor) {
        if (!cursor->match_device(device)) {
            cursor = cursor->list_next;
            continue;
        }
        return cursor;
    }
    return nullptr;
}

void for_each_chipdb(const std::string &uarch,
                     std::function<void(const std::string &filename, const ChipInfoPOD *chip)> func)
{
    // ignore missing directory and missing files
    std::error_code ec;
    std::vector<std::filesystem::path> paths;
    for (const auto &entry : std::filesystem::directory_iterator(proc_share_dirname() + "himbaechel/" + uarch, ec))
        if (entry.path().extension() == ".bin")
            paths.push_back(entry.path());
    std::sort(paths.begin(), paths.end());
    for (const auto &path : paths) {
        boost::iostreams::mapped_file_source file;
        try {
            file.open(path.string());
        } catch (...) {
            continue;
        }
        if (!file.is_open() || file.size() < sizeof(RelPtr<ChipInfoPOD>))
            continue;
        const ChipInfoPOD *chip = reinterpret_cast<const RelPtr<ChipInfoPOD> *>(file.data())->get();
        if (chip->magic != 0x00ca7ca7)
            continue;
        if (chip->version != database_version) {
            log_warning("Skipping chipdb %s with db version %d, nextpnr is expecting version %d (did you forget a "
                        "database rebuild?).\n",
                        path.string().c_str(), chip->version, database_version);
            continue;
        }
        if (uarch != chip->uarch.get())
            continue;
        func(uarch + "/" + path.filename().string(), chip);
    }
}

std::map<std::string, std::string> find_partnumber(const std::string &uarch, const std::string &partnumber)
{
    std::map<std::string, std::string> result;
    for_each_chipdb(uarch, [&](const std::string &filename, const ChipInfoPOD *chip) {
        for (const auto &part : chip->partnumbers)
            if (partnumber == part.name.get())
                result.emplace(filename, chip->name.get());
    });
    return result;
}

std::set<std::string> HimbaechelArch::getDevices() const
{
    std::set<std::string> result;
    for_each_chipdb(name, [&](const std::string &, const ChipInfoPOD *chip) {
        for (const auto &part : chip->partnumbers)
            result.insert(part.name.get());
    });
    return result;
}

NEXTPNR_NAMESPACE_END
