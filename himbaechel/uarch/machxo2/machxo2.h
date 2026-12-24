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

#ifndef HIMBAECHEL_MACHXO2_H
#define HIMBAECHEL_MACHXO2_H

#include <array>
#include <istream>
#include <set>

#include "extra_data.h"
#include "himbaechel_api.h"
#include "log.h"
#include "nextpnr.h"

#define HIMBAECHEL_CONSTIDS "uarch/machxo2/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace machxo2 {

struct MachXO2CellInfo
{
    enum CombFlags : uint8_t
    {
        COMB_NONE = 0x00,
        COMB_CARRY = 0x01,
        COMB_LUTRAM = 0x02,
        COMB_MUX5 = 0x04,
        COMB_MUX6 = 0x08,
        COMB_RAM_WCKINV = 0x10,
        COMB_RAM_WREINV = 0x20,
        COMB_RAMW_BLOCK = 0x40,
    };

    enum FFFlags : uint8_t
    {
        FF_NONE = 0x00,
        FF_CLKINV = 0x01,
        FF_CEINV = 0x02,
        FF_CECONST = 0x04,
        FF_LSRINV = 0x08,
        FF_GSREN = 0x10,
        FF_ASYNC = 0x20,
        FF_M_USED = 0x40,
    };

    struct
    {
        uint8_t flags;
        IdString ram_wck, ram_wre;
        const MachXO2CellInfo *mux_fxad;
    } combInfo;
    struct
    {
        uint8_t flags;
        IdString clk_sig, lsr_sig, ce_sig, di_sig;
    } ffInfo;
    struct
    {
        bool is_pdp;
        // Are the outputs from a DP16KD registered (OUTREG)
        // or non-registered (NOREG)
        bool is_output_a_registered;
        bool is_output_b_registered;
        // Which timing information to use for a DP16KD. Depends on registering
        // configuration.
        IdString regmode_timing_id;
    } ramInfo;
    struct
    {
        bool is_clocked;
        IdString timing_id;
    } multInfo;
};

struct DelayKey
{
    IdString celltype, from, to;
    inline bool operator==(const DelayKey &other) const
    {
        return celltype == other.celltype && from == other.from && to == other.to;
    }
    inline Hasher hash_into(Hasher h) const
    {
        h.hash32(celltype.index);
        h.hash32(from.index);
        h.hash32(to.index);
        return h;
    }
};

struct MachXO2Impl : HimbaechelAPI
{
    MachXO2Impl(const std::string &device) : device(device) {}
    ~MachXO2Impl() {};

    po::options_description getUArchOptions() override;
    void init_database(Arch *arch) override;

    void init(Context *ctx) override;

    void pack() override;

    void prePlace() override;
    void configurePlacerHeap(PlacerHeapCfg &cfg) override;
    void preRoute() override;
    void postRoute() override;

    std::string getConstraintsFilter() const override { return "*.lpf"; }
    void loadConstraints(const std::string &filename) override;

    std::string getBitstreamFilter() const override { return "*.config"; }
    void writeBitstream(const std::string &filename) override { write_bitstream(filename); }

    // LPF constraints
    bool apply_lpf(const std::string &filename, std::istream &in);

    // Global clock routing
    void route_globals();

    // Bitstream
    void write_bitstream(const std::string &text_config_file);

    std::string get_tile_by_type_loc(int row, int col, const std::string &type) const;
    std::string get_tile_by_type_loc(int row, int col, const std::set<std::string> &type) const;
    std::string get_tile_by_type(const std::string &type) const;
    std::string get_pip_tilename(PipId pip) const;

    bool is_spine_row(int row) const;

    // Graphics
    void drawBel(std::vector<GraphicElement> &g, GraphicElement::style_t style, IdString bel_type, Loc loc) override;
    void drawWire(std::vector<GraphicElement> &g, GraphicElement::style_t style, Loc loc, IdString wire_type,
                  int32_t tilewire, IdString tile_type) override;
    void drawPip(std::vector<GraphicElement> &g, GraphicElement::style_t style, Loc loc, WireId src, IdString src_type,
                 int32_t src_id, WireId dst, IdString dst_type, int32_t dst_id) override;

    std::string device;
    std::string device_name;
    std::string package_name;
    int device_speed = 0;

    enum class LutPermRule
    {
        NONE,
        CARRY,
        ALL,
    };
    std::vector<LutPermRule> lutperm_allowed;
    bool disable_router_lutperm = false;

    // For fast, incremental validity checking of split SLICE

    // BEL z-position lookup, x-ored with (index in tile) << 2
    enum LogicBELType
    {
        BEL_COMB = 0,
        BEL_FF = 1,
        BEL_RAMW = 2
    };
    static const int lc_idx_shift = 2;

    struct LogicTileStatus
    {
        // Per-SLICE valid and dirty bits
        struct SliceStatus
        {
            bool valid = true, dirty = true;
        } slices[4];
        // Per-tile legality check for control set legality
        bool tile_valid = true;
        bool tile_dirty = true;
        // Fast index from z-pos to cell
        std::array<const MachXO2CellInfo *, 8 * (1 << lc_idx_shift)> cells;
    };

    struct TileStatus
    {
        LogicTileStatus *lts = nullptr;
        // TODO: use similar mechanism for DSP legality checking
        ~TileStatus() { delete lts; }
    };

    void update_bel(BelId bel, CellInfo *old_cell, CellInfo *new_cell)
    {
        CellInfo *act_cell = (old_cell == nullptr) ? new_cell : old_cell;
        if (act_cell->type.in(id_TRELLIS_FF, id_TRELLIS_COMB, id_TRELLIS_RAMW)) {
            LogicTileStatus *lts = tile_status.at(bel.tile).lts;
            NPNR_ASSERT(lts != nullptr);
            int z = ctx->getBelLocation(bel).z;
            lts->slices[(z >> lc_idx_shift) / 2].dirty = true;
            if (act_cell->type == id_TRELLIS_FF)
                lts->tile_dirty = true; // because FF CLK/LSR signals are tile-wide
            if (act_cell->type == id_TRELLIS_COMB &&
                (cell_info.at(act_cell->flat_index).combInfo.flags & MachXO2CellInfo::COMB_LUTRAM))
                lts->tile_dirty = true; // because RAM shares CLK/LSR signals with FFs
            lts->cells[z] = new_cell ? &cell_info.at(new_cell->flat_index) : nullptr;
        }
    }

    void notifyBelChange(BelId bel, CellInfo *cell) override
    {
        if (cell_info.empty())
            return;
        if (cell != nullptr && ctx->getBelType(bel) == id_TRELLIS_COMB) {
            int flags = cell_info.at(cell->flat_index).combInfo.flags;
            Loc loc = ctx->getBelLocation(bel);
            lutperm_allowed.at(get_slice_index(loc.x, loc.y, (loc.z >> lc_idx_shift) / 2)) =
                    (((flags & MachXO2CellInfo::COMB_LUTRAM) || (flags & MachXO2CellInfo::COMB_RAMW_BLOCK))
                             ? LutPermRule::NONE
                             : ((flags & MachXO2CellInfo::COMB_CARRY) ? LutPermRule::CARRY : LutPermRule::ALL));
        }
        // called before the actual bind/unbind, so bound cell is the old one
        update_bel(bel, ctx->getBoundBelCell(bel), cell);
    }

    // -------------------------------------------------
    // Placement validity checks
    bool isBelLocationValid(BelId bel, bool explain_invalid = false) const override;

    // Helper function for above
    bool slices_compatible(LogicTileStatus *lts) const;

    void assign_arch_info_for_cell(CellInfo *ci, MachXO2CellInfo &info) const;
    void assignArchInfo();

    // indexed by flat_index
    std::vector<MachXO2CellInfo> cell_info;

    mutable std::vector<TileStatus> tile_status;

    int get_slice_index(int x, int y, int slice) const
    {
        NPNR_ASSERT(slice >= 0 && slice < 4);
        return (y * ctx->chip_info->width + x) * 4 + slice;
    }

    bool is_pip_blocked(PipId pip) const
    {
        uint32_t lp = chip_pip_info(ctx->chip_info, pip).flags;
        if (is_lutperm_pip(lp)) {
            if (disable_router_lutperm)
                return true;
            Loc loc = ctx->getPipLocation(pip);
            auto rule = lutperm_allowed.at(get_slice_index(loc.x, loc.y, lutperm_lut(lp) / 2));
            if (rule == LutPermRule::NONE) {
                // Permutation not allowed
                return true;
            } else if (rule == LutPermRule::CARRY) {
                // Can swap A/B and C/D only
                int i = lutperm_out(lp), j = lutperm_in(lp);
                if ((i / 2) != (j / 2))
                    return true;
            }
        }
        return false;
    }
    // bound pip/net checks are done by base arch
    bool checkPipAvail(PipId pip) const override { return !is_pip_blocked(pip); }
    bool checkPipAvailForNet(PipId pip, const NetInfo *net) const override { return !is_pip_blocked(pip); }

    // Special case for delay estimates due to its physical location
    // being far from the logical location of its primitive
    WireId gsrclk_wire;

    // Improves directivity of routing to DSP inputs, avoids issues
    // with different routes to the same physical reset wire causing
    // conflicts and slow routing
    dict<WireId, std::pair<int, int>> wire_loc_overrides;
    void setup_wire_locations();

    mutable dict<DelayKey, std::pair<bool, DelayQuad>> celldelay_cache;

    // -------------------------------------------------
    // Delay estimates
    delay_t estimateDelay(WireId src, WireId dst) const override;
    BoundingBox getRouteBoundingBox(WireId src, WireId dst) const override;
    delay_t predictDelay(Loc src_loc, IdString src_pin, Loc dst_loc, IdString dst_pin) const override;

    // -------------------------------------------------
    // Cell timing
    bool get_delay_from_tmg_db(IdString tctype, IdString from, IdString to, DelayQuad &delay) const;
    void get_setuphold_from_tmg_db(IdString tctype, IdString clock, IdString port, DelayPair &setup,
                                   DelayPair &hold) const;
    bool getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort, DelayQuad &delay) const override;
    TimingPortClass getPortTimingClass(const CellInfo *cell, IdString port, int &clockInfoCount) const override;
    TimingClockingInfo getPortClockingInfo(const CellInfo *cell, IdString port, int index) const override;
};

} // namespace machxo2

NEXTPNR_NAMESPACE_END

#endif
