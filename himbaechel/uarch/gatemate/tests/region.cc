/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2024  The Project Peppercorn Authors.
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

#include <sstream>
#include <vector>
#include "log.h"
#include "testing.h"

#define HIMBAECHEL_CONSTIDS "uarch/gatemate/constids.inc"
#include "himbaechel_constids.h"

USING_NEXTPNR_NAMESPACE

class GateMateRegionTest : public GateMateTest
{
  protected:
    // Place flip-flops in the given regions; all of them cover the same 2x2 CPEs, which have 8 flip-flops
    std::string place_ffs(const std::vector<int> &ffs_per_region)
    {
        std::stringstream log;
        log_streams.clear();
        log_streams.emplace_back(&log, LogLevel::ERROR_MSG);
        // Clock, enable and chain the flip-flops, so none of them is removed as unused
        NetInfo *clk = ctx->createNet(ctx->id("clk"));
        create_cell_ptr(id_CC_IBUF, "clk_ibuf")->connectPort(id_Y, clk);
        CellInfo *prev = create_cell_ptr(id_CC_IBUF, "ibuf");
        IdString prev_port = id_Y;
        for (int i = 0; i < int(ffs_per_region.size()); i++) {
            IdString region = ctx->idf("region%d", i);
            ctx->createRectangularRegion(region, 42, 42, 43, 43);
            for (int j = 0; j < ffs_per_region.at(i); j++) {
                CellInfo *ff = create_cell_ptr(id_CC_DFF, stringf("ff%d_%d", i, j));
                ctx->constrainCellToRegion(ff->name, region);
                ff->params[id_EN_INV] = Property(1, 1);
                ff->connectPort(id_CLK, clk);
                direct_connect(prev, prev_port, ff, id_D);
                prev = ff;
                prev_port = id_Q;
            }
        }
        direct_connect(prev, prev_port, create_cell_ptr(id_CC_OBUF, "obuf"), id_A);
        ctx->settings[ctx->id("placer")] = std::string("static");
        ctx->settings[ctx->id("target_freq")] = std::to_string(12e6);
        ctx->settings[ctx->id("timing_driven")] = false;
        ctx->uarch->pack();
        ctx->assignArchInfo();
        try {
            ctx->place();
        } catch (log_execution_error_exception &) {
        }
        log_streams.clear();
        return log.str();
    }
};

TEST_F(GateMateRegionTest, region_fits)
{
    ASSERT_EQ(place_ffs({3, 3}), "");
    ASSERT_NE(ctx->cells.at(ctx->id("ff1_2"))->bel, BelId());
}

TEST_F(GateMateRegionTest, region_too_small)
{
    ASSERT_NE(place_ffs({9}).find("Region 'region0' is too small: 9 CPE_FF cells"), std::string::npos);
}

TEST_F(GateMateRegionTest, overlapping_regions_too_small)
{
    ASSERT_NE(place_ffs({5, 4}).find("is too small: 9 CPE_FF cells"), std::string::npos);
}
