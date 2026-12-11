/*
 *  nextpnr -- Next Generation Place and Route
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

#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "gtest/gtest.h"
#include "nextpnr.h"
#include "timing.h"

USING_NEXTPNR_NAMESPACE

namespace {

CellInfo *make_placed_cell(Context *ctx, const char *name, const char *type, int x, int z,
                           const std::vector<const char *> &inputs, const std::vector<const char *> &outputs)
{
    IdString cid = ctx->id(name);
    IdString tid = ctx->id(type);
    IdStringList bel_name(cid);
    BelId bel = ctx->addBel(bel_name, tid, Loc(x, 0, z), false, false);

    auto cell = std::make_unique<CellInfo>(ctx, cid, tid);
    CellInfo *ptr = cell.get();
    for (const char *in_p : inputs) {
        IdString pid = ctx->id(in_p);
        WireId w = ctx->addWire(IdStringList::concat(cid, pid), pid, x, 0);
        ctx->addBelInput(bel, pid, w);
        ptr->addInput(pid);
    }
    for (const char *out_p : outputs) {
        IdString pid = ctx->id(out_p);
        WireId w = ctx->addWire(IdStringList::concat(cid, pid), pid, x, 0);
        ctx->addBelOutput(bel, pid, w);
        ptr->addOutput(pid);
    }
    ctx->cells[cid] = std::move(cell);
    ctx->bindBel(bel, ptr, STRENGTH_FIXED);
    return ptr;
}

NetInfo *connect_ports(Context *ctx, const char *net_name, CellInfo *drv, const char *drv_port,
                       const std::vector<std::pair<CellInfo *, const char *>> &sinks)
{
    IdString nid = ctx->id(net_name);
    auto net = std::make_unique<NetInfo>(nid);
    NetInfo *ptr = net.get();
    ctx->nets[nid] = std::move(net);
    drv->connectPort(ctx->id(drv_port), ptr);
    for (auto &s : sinks)
        s.first->connectPort(ctx->id(s.second), ptr);
    return ptr;
}

delay_t sum_report_segments(const CriticalPath &path)
{
    delay_t total = 0;
    for (const auto &seg : path.segments)
        total += seg.delay;
    return total;
}

} // namespace

TEST(TimingDualPinTest, DualRegisterAndCombinationalInputDoesNotTruncateCriticalPath)
{
    ArchArgs args;
    args.delayScale = 0.0;
    args.delayOffset = 0.0;
    Context ctx(args);
    ctx.settings[ctx.id("target_freq")] = std::to_string(100e6); // 10 ns period

    CellInfo *clk_drv = make_placed_cell(&ctx, "clk_src", "CLK_SRC", 0, 0, {}, {"CLK_OUT"});
    CellInfo *ff_src = make_placed_cell(&ctx, "ff_src", "FF_CELL", 0, 1, {"CLK", "D"}, {"Q"});
    // Fractured BEL: input A0 drives both an internal register (setup = 0.5 ns)
    // and a combinational output Y (delay = 7.0 ns) feeding ff_far.D.
    CellInfo *bel_mid = make_placed_cell(&ctx, "bel_mid", "FRACTURED_BEL", 0, 2, {"CLK", "A0"}, {"Y", "Q0"});
    CellInfo *ff_far = make_placed_cell(&ctx, "ff_far", "FF_CELL", 0, 3, {"CLK", "D"}, {"Q"});

    IdString clk_id = ctx.id("clk");
    connect_ports(&ctx, "clk", clk_drv, "CLK_OUT", {{ff_src, "CLK"}, {bel_mid, "CLK"}, {ff_far, "CLK"}});
    connect_ports(&ctx, "n_src_mid", ff_src, "Q", {{bel_mid, "A0"}});
    connect_ports(&ctx, "n_mid_far", bel_mid, "Y", {{ff_far, "D"}});
    ctx.assignArchInfo();

    ctx.addCellTimingClock(ff_src->name, ctx.id("CLK"));
    ctx.addCellTimingClockToOut(ff_src->name, ctx.id("Q"), ctx.id("CLK"), 1.0f);

    ctx.addCellTimingClock(bel_mid->name, ctx.id("CLK"));
    ctx.addCellTimingSetupHold(bel_mid->name, ctx.id("A0"), ctx.id("CLK"), 0.5f, 0.1f);
    ctx.addCellTimingDelay(bel_mid->name, ctx.id("A0"), ctx.id("Y"), 7.0f);

    ctx.addCellTimingClock(ff_far->name, ctx.id("CLK"));
    ctx.addCellTimingSetupHold(ff_far->name, ctx.id("D"), ctx.id("CLK"), 1.5f, 0.1f);

    // True paths:
    //   ff_src.Q (1.0) -> bel_mid.A0 setup (0.5) = 1.5 ns (slack = 8500 ps)
    //   ff_src.Q (1.0) -> bel_mid.A0->Y (7.0) -> ff_far.D setup (1.5) = 9.5 ns (slack = 500 ps)
    TimingAnalyser tmg(&ctx);
    tmg.setup_only = false;
    tmg.with_clock_skew = true;
    tmg.setup(false, true, true);

    const auto &res = tmg.get_timing_result();
    ASSERT_TRUE(res.clock_fmax.count(clk_id));
    EXPECT_NEAR(res.clock_fmax.at(clk_id).achieved, 1000.0 / 9.5, 1e-3);

    ASSERT_TRUE(res.clock_paths.count(clk_id));
    const auto &cp = res.clock_paths.at(clk_id);
    ASSERT_FALSE(cp.segments.empty());
    EXPECT_EQ(cp.segments.back().to.first, ff_far->name);
    EXPECT_EQ(cp.segments.back().to.second, ctx.id("D"));
    EXPECT_NEAR(ctx.getDelayNS(sum_report_segments(cp)), 9.5, 1e-4);

    // Slack histogram must record two distinct endpoint slacks (500 ps and 8500 ps),
    // rather than binning bel_mid.A0 at ff_far.D's 500 ps slack.
    EXPECT_EQ(res.slack_histogram.size(), 2u);
    EXPECT_EQ(res.slack_histogram.at(500), 1u);
    EXPECT_EQ(res.slack_histogram.at(8500), 1u);
}

TEST(TimingDualPinTest, MultiArcSetupOnSamePortDeduplicatesClockSkewAndPicksWorstSetup)
{
    ArchArgs args;
    args.delayScale = 1.0; // 1.0 ns per unit X Manhattan distance
    args.delayOffset = 0.0;
    Context ctx(args);
    ctx.settings[ctx.id("target_freq")] = std::to_string(100e6); // 10 ns period

    // clk_src at X=0 -> ff_src at X=1 (1.0 ns launch clk delay),
    // dual_ff at X=3 (3.0 ns capture clk delay -> -2.0 ns skew)
    CellInfo *clk_drv = make_placed_cell(&ctx, "clk_src", "CLK_SRC", 0, 0, {}, {"CLK_OUT"});
    CellInfo *ff_src = make_placed_cell(&ctx, "ff_src", "FF_CELL", 1, 0, {"CLK"}, {"Q"});
    CellInfo *dual_ff = make_placed_cell(&ctx, "dual_ff", "DUAL_FF_BEL", 3, 0, {"CLK", "EN"}, {"Q0", "Q1"});

    IdString clk_id = ctx.id("clk");
    connect_ports(&ctx, "clk", clk_drv, "CLK_OUT", {{ff_src, "CLK"}, {dual_ff, "CLK"}});
    // Route delay from ff_src (X=1) to dual_ff (X=3) is |3 - 1| * 1.0 = 2.0 ns
    connect_ports(&ctx, "en_net", ff_src, "Q", {{dual_ff, "EN"}});
    ctx.assignArchInfo();

    ctx.addCellTimingClock(ff_src->name, ctx.id("CLK"));
    ctx.addCellTimingClockToOut(ff_src->name, ctx.id("Q"), ctx.id("CLK"), 1.0f);

    // Register two SetupHold arcs on (dual_ff, EN, CLK) representing ff0 (0.3 ns) and ff1 (0.8 ns)
    ctx.addCellTimingClock(dual_ff->name, ctx.id("CLK"));
    ctx.addCellTimingSetupHold(dual_ff->name, ctx.id("EN"), ctx.id("CLK"), 0.3f, 0.1f);
    ctx.addCellTimingSetupHold(dual_ff->name, ctx.id("EN"), ctx.id("CLK"), 0.8f, 0.2f);

    // Exact path delay with single clock-skew credit:
    //   launch_clk (1.0) + clk2q (1.0) + data_route (2.0) + max_setup (0.8) - capture_clk (3.0) = 1.8 ns
    TimingAnalyser tmg(&ctx);
    tmg.setup_only = false;
    tmg.with_clock_skew = true;
    tmg.setup(false, true, true);

    const auto &res = tmg.get_timing_result();
    ASSERT_TRUE(res.clock_fmax.count(clk_id));
    EXPECT_NEAR(res.clock_fmax.at(clk_id).achieved, 1000.0 / 1.8, 1e-2);

    ASSERT_TRUE(res.clock_paths.count(clk_id));
    const auto &cp = res.clock_paths.at(clk_id);
    ASSERT_FALSE(cp.segments.empty());
    EXPECT_EQ(cp.segments.back().type, CriticalPath::Segment::Type::SETUP);
    EXPECT_NEAR(ctx.getDelayNS(cp.segments.back().delay), 0.8, 1e-4);
    EXPECT_NEAR(ctx.getDelayNS(sum_report_segments(cp)), 1.8, 1e-4);
}

TEST(TimingDualPinTest, OppositeEdgeMultiArcCancelsCaptureClockDelayOnce)
{
    ArchArgs args;
    args.delayScale = 1.0;
    args.delayOffset = 0.0;
    Context ctx(args);
    ctx.settings[ctx.id("target_freq")] = std::to_string(50e6); // 20 ns period

    CellInfo *clk_drv = make_placed_cell(&ctx, "clk_src", "CLK_SRC", 0, 0, {}, {"CLK_OUT"});
    CellInfo *ff_src = make_placed_cell(&ctx, "ff_src", "FF_CELL", 1, 0, {"CLK"}, {"Q"});
    CellInfo *dual_ff = make_placed_cell(&ctx, "dual_ff", "DUAL_FF_BEL", 4, 0, {"CLK", "EN"}, {"Q0", "Q1"});

    IdString clk_id = ctx.id("clk");
    connect_ports(&ctx, "clk", clk_drv, "CLK_OUT", {{ff_src, "CLK"}, {dual_ff, "CLK"}});
    // Route delay from ff_src (X=1) to dual_ff (X=4) is 3.0 ns; capture clock delay is 4.0 ns
    connect_ports(&ctx, "en_net", ff_src, "Q", {{dual_ff, "EN"}});
    ctx.assignArchInfo();

    ctx.addCellTimingClock(ff_src->name, ctx.id("CLK"));
    ctx.addCellTimingClockToOut(ff_src->name, ctx.id("Q"), ctx.id("CLK"), 1.0f);

    ctx.addCellTimingClock(dual_ff->name, ctx.id("CLK"));
    for (float setup_ns : {0.4f, 0.9f}) {
        TimingClockingInfo ci;
        ci.clock_port = ctx.id("CLK");
        ci.edge = FALLING_EDGE;
        ci.setup = DelayPair(setup_ns);
        ci.hold = DelayPair(0.1f);
        ctx.cellTiming[dual_ff->name].clockingInfo[ctx.id("EN")].push_back(ci);
    }
    ctx.cellTiming[dual_ff->name].portClasses[ctx.id("EN")] = TMG_REGISTER_INPUT;

    // In max_delay_by_domain_pairs(), RISING_EDGE -> FALLING_EDGE has launch_id != capture_id,
    // so launch and capture clock route delays are cancelled once each:
    //   clk2q (1.0) + data_route (3.0) + max_setup (0.9) = 4.9 ns -> Fmax = 500.0 / 4.9 MHz
    TimingAnalyser tmg(&ctx);
    tmg.setup_only = false;
    tmg.with_clock_skew = true;
    tmg.setup(false, false, true);

    const auto &res = tmg.get_timing_result();
    ASSERT_TRUE(res.clock_fmax.count(clk_id));
    EXPECT_NEAR(res.clock_fmax.at(clk_id).achieved, 500.0 / 4.9, 1e-2);
}
