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

#ifndef HIMBAECHEL_API_H
#define HIMBAECHEL_API_H

#include <boost/program_options.hpp>
#include <functional>
#include <map>
#include <set>
#include "nextpnr_namespaces.h"
#include "nextpnr_types.h"

NEXTPNR_NAMESPACE_BEGIN

/*
Himbaechel -- a series of bigger arches

Himbaechel extends on the existing Viaduct API in nextpnr-generic for smaller, lower-impact architectures by a
deduplicated BBA chipdb format as well as API hooks more suited to such size and complexity devices.

It allows an arch to programmatically build a set of bels (placement locations) and a routing graph at compile time into
a space-efficient (both disk and runtime RAM) deduplicated database with fast lookups; and then hook into nextpnr's flow
and validity checking rules at runtime with custom C++ code.

To create a Himbaechel 'uarch', the following are required:
 - an implementation of HimbaechelAPI. This should define things like rules for how LUTs and FFs can be placed together
in a SLICE.
 - "ahead-of-time" Python scripts to programmatically build a routing graph for the device as well as list of placement
locations, in a way that will become space-efficient
 - an instance of a struct deriving from HimbaechelArch - this is how the uarch is discovered. Override create(args) to
create an instance of your HimabaechelAPI implementation.
 - these should be within C++ files in a new subfolder of 'himbaechel/uarches/'. Add the name of this subfolder to the
list of HIMBAECHEL_UARCHES in family.cmake if building in-tree.

For an example of how these pieces fit together; see 'himbaechel/uarches/example' which implements a small synthetic
architecture using this framework.

*/

struct Arch;
struct Context;

struct PlacerHeapCfg;
struct PlacerStaticCfg;
struct Router2Cfg;

namespace po = boost::program_options;

struct HimbaechelAPI
{
    // Architecture specific context initialization
    virtual void init(Context *ctx);
    // Called after context is initialized, but before any commands are executed
    virtual void setupArchContext() {}
    // If constids are being used, this is used to set them up early
    // then it is responsible for loading the db blob, usually with arch->load_partnumber()
    virtual void init_database(Arch *arch) = 0;
    // Return uarch specific options description
    virtual po::options_description getUArchOptions() = 0;
    Context *ctx;
    bool with_gui = false;

    // --- Bel functions ---
    // Called when a bel is placed/unplaced (with cell=nullptr for a unbind)
    virtual void notifyBelChange(BelId bel, CellInfo *cell) {}
    // This only needs to return false if a bel is disabled for a microarch-specific reason and not just because it's
    // bound (which the base generic will deal with)
    virtual bool checkBelAvail(BelId bel) const { return true; }
    // Mirror the ArchAPI functions - see archapi.md
    virtual BelBucketId getBelBucketForBel(BelId bel) const;
    virtual BelBucketId getBelBucketForCellType(IdString cell_type) const;
    virtual bool isValidBelForCellType(IdString cell_type, BelId bel) const;
    virtual bool isBelLocationValid(BelId bel, bool explain_invalid = false) const { return true; }

    // --- Wire and pip functions ---
    // Called when a wire/pip is placed/unplaced (with net=nullptr for a unbind)
    virtual void notifyWireChange(WireId wire, NetInfo *net) {}
    virtual void notifyPipChange(PipId pip, NetInfo *net) {}
    // These only need to return false if a wire/pip is disabled for a microarch-specific reason and not just because
    // it's bound (which the base arch will deal with)
    virtual bool checkWireAvail(WireId wire) const { return true; }
    virtual bool checkPipAvail(PipId pip) const { return true; }
    virtual bool checkPipAvailForNet(PipId pip, const NetInfo *net) const { return checkPipAvail(pip); };
    virtual bool isPipInverting(PipId pip) const { return false; }

    // --- Route lookahead ---
    virtual delay_t estimateDelay(WireId src, WireId dst) const;
    virtual delay_t predictDelay(Loc src_loc, IdString src_pin, Loc dst_loc, IdString dst_pin) const;
    virtual BoundingBox getRouteBoundingBox(WireId src, WireId dst) const;

    // Cell->bel pin mapping
    virtual bool map_cell_bel_pins(CellInfo *cell) const { return false; }

    // Cluster
    virtual CellInfo *getClusterRootCell(ClusterId cluster) const;
    virtual BoundingBox getClusterBounds(ClusterId cluster) const;
    virtual Loc getClusterOffset(const CellInfo *cell) const;
    virtual bool isClusterStrict(const CellInfo *cell) const;
    virtual bool getClusterPlacement(ClusterId cluster, BelId root_bel,
                                     std::vector<std::pair<CellInfo *, BelId>> &placement) const;

    // Graphics
    virtual void drawBel(std::vector<GraphicElement> &g, GraphicElement::style_t style, IdString bel_type, Loc loc) {};

    virtual void drawWire(std::vector<GraphicElement> &g, GraphicElement::style_t style, Loc loc, IdString wire_type,
                          int32_t tilewire, IdString tile_type) {};

    virtual void drawPip(std::vector<GraphicElement> &g, GraphicElement::style_t style, Loc loc, WireId src,
                         IdString src_type, int32_t src_id, WireId dst, IdString dst_type, int32_t dst_id) {};

    virtual void drawGroup(std::vector<GraphicElement> &g, GroupId group, Loc loc) {};

    // Cell delay
    virtual bool getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort, DelayQuad &delay) const;
    virtual TimingPortClass getPortTimingClass(const CellInfo *cell, IdString port, int &clockInfoCount) const;
    virtual TimingClockingInfo getPortClockingInfo(const CellInfo *cell, IdString port, int index) const;

    // Routing methods
    virtual void expandBoundingBox(BoundingBox &bb) const;

    // Resource methods
    virtual GroupId getResourceKeyForPip(PipId pip) const { return GroupId(); };
    virtual int getResourceValueForPip(PipId pip) const { return 0; }
    virtual bool isGroupResource(GroupId /*group*/) const { return false; }

    // --- Flow hooks ---
    virtual void pack() {}; // replaces the pack function
    // Called before and after main placement and routing
    virtual void prePlace() {};
    virtual void postPlace() {};
    virtual void preRoute() {};
    virtual void postRoute() {};

    // For custom placer configuration
    virtual void configurePlacerHeap(PlacerHeapCfg &cfg) {};
    virtual void configurePlacerStatic(PlacerStaticCfg &cfg);
    virtual void configureRouter2(Router2Cfg &cfg) {};

    virtual std::string getDefaultPlacer() const { return "heap"; };
    virtual std::string getDefaultRouter() const { return "router1"; };

    virtual ~HimbaechelAPI() {};

    // --- GUI only related section ---
    // Constraints
    virtual std::string getConstraintsFilter() const { return ""; }
    virtual void loadConstraints(const std::string &filename) {}
    // Bitstream
    virtual std::string getBitstreamFilter() const { return ""; }
    virtual void writeBitstream(const std::string &filename) {}
};

struct HimbaechelArch
{
    static HimbaechelArch *list_head;
    HimbaechelArch *list_next = nullptr;

    std::string name;
    HimbaechelArch(const std::string &name);
    ~HimbaechelArch() {};
    virtual bool match_device(const std::string &device) = 0;
    virtual std::unique_ptr<HimbaechelAPI> create(const std::string &device) = 0;
    virtual std::set<std::string> getDevices() const;

    static std::string list();
    static HimbaechelArch *find_match(const std::string &device);
};

struct ChipInfoPOD;

void for_each_chipdb(const std::string &uarch,
                     std::function<void(const std::string &filename, const ChipInfoPOD *chip)> func);

std::map<std::string, std::string> find_partnumber(const std::string &uarch, const std::string &partnumber);

NEXTPNR_NAMESPACE_END

#endif
