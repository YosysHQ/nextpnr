// SPDX-License-Identifier: ISC

#include "gtest/gtest.h"
#include "nextpnr.h"
#include "placer1.h"

USING_NEXTPNR_NAMESPACE

namespace {

struct RegionPlacement
{
    Context ctx{ArchArgs{}};
    BelId left, right;
    CellInfo *restricted, *unrestricted;

    RegionPlacement()
    {
        ctx.settings[ctx.id("timing_driven")] = 0;
        ctx.settings[ctx.id("target_freq")] = 100000000;
        IdString type = ctx.id("TEST_CELL");
        left = ctx.addBel(IdStringList(ctx.id("LEFT")), type, Loc(1, 0, 0), false, false);
        right = ctx.addBel(IdStringList(ctx.id("RIGHT")), type, Loc(2, 0, 0), false, false);
        restricted = ctx.createCell(ctx.id("restricted"), type);
        unrestricted = ctx.createCell(ctx.id("unrestricted"), type);
        ctx.createRectangularRegion(ctx.id("left_only"), 1, 0, 1, 0);
        ctx.constrainCellToRegion(restricted->name, ctx.id("left_only"));
        // Moving unrestricted left shortens this net, but must not push restricted out of its region.
        auto anchor_bel = ctx.addBel(IdStringList(ctx.id("ANCHOR")), type, Loc(0, 0, 0), false, false);
        auto anchor = ctx.createCell(ctx.id("anchor"), type);
        ctx.bindBel(anchor_bel, anchor, STRENGTH_USER);
        unrestricted->addOutput(ctx.id("O"));
        anchor->addInput(ctx.id("I"));
        auto net = ctx.createNet(ctx.id("link"));
        unrestricted->connectPort(ctx.id("O"), net);
        anchor->connectPort(ctx.id("I"), net);
        ctx.assignArchInfo();
    }
};

TEST(PlacerRegions, RefinementDoesNotDisplaceRestrictedCell)
{
    for (unsigned seed = 1; seed <= 16; ++seed) {
        SCOPED_TRACE(seed);
        RegionPlacement design;
        design.ctx.rngseed(seed);
        design.ctx.bindBel(design.left, design.restricted, STRENGTH_WEAK);
        design.ctx.bindBel(design.right, design.unrestricted, STRENGTH_WEAK);
        ASSERT_TRUE(placer1_refine(&design.ctx, Placer1Cfg(&design.ctx)));
        EXPECT_EQ(design.restricted->bel, design.left);
        EXPECT_EQ(design.unrestricted->bel, design.right);
    }
}

TEST(PlacerRegions, UnrestrictedSwapStillImprovesPlacement)
{
    RegionPlacement design;
    design.ctx.rngseed(1);
    design.restricted->region = nullptr;
    design.ctx.bindBel(design.left, design.restricted, STRENGTH_WEAK);
    design.ctx.bindBel(design.right, design.unrestricted, STRENGTH_WEAK);
    ASSERT_TRUE(placer1_refine(&design.ctx, Placer1Cfg(&design.ctx)));
    EXPECT_EQ(design.unrestricted->bel, design.left);
    EXPECT_EQ(design.restricted->bel, design.right);
}

TEST(PlacerRegions, FinalCheckRejectsLockedCellOutsideRegion)
{
    RegionPlacement design;
    design.ctx.bindBel(design.right, design.restricted, STRENGTH_USER);
    design.ctx.bindBel(design.left, design.unrestricted, STRENGTH_USER);
    EXPECT_FALSE(placer1_refine(&design.ctx, Placer1Cfg(&design.ctx)));
}

} // namespace
