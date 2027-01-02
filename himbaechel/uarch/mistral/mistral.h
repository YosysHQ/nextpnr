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

#ifndef MISTRAL_H
#define MISTRAL_H

#include "extra_data.h"
#include "himbaechel_api.h"
#include "nextpnr.h"

#define HIMBAECHEL_CONSTIDS "uarch/mistral/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace mistral {

enum CellPinState
{
    PIN_SIG = 0,
    PIN_0 = 1,
    PIN_1 = 2,
    PIN_INV = 3,
};

enum CellPinStyle
{
    PINOPT_NONE = 0x0, // no options, just signal as-is
    PINOPT_LO = 0x1,   // can be tied low
    PINOPT_HI = 0x2,   // can be tied high
    PINOPT_INV = 0x4,  // can be inverted

    PINOPT_LOHI = 0x3,    // can be tied low or high
    PINOPT_LOHIINV = 0x7, // can be tied low or high; or inverted

    PINOPT_MASK = 0x7,

    PINDEF_NONE = 0x00, // leave disconnected
    PINDEF_0 = 0x10,    // connect to 0 if not used
    PINDEF_1 = 0x20,    // connect to 1 if not used

    PINDEF_MASK = 0x30,

    PINGLB_CLK = 0x100, // pin is a 'clock' for global purposes

    PINGLB_MASK = 0x100,

    PINSTYLE_NONE = 0x000, // default

    PINSTYLE_COMB = 0x017, // combinational signal, defaults low, can be inverted and tied
    PINSTYLE_CLK = 0x107,  // CLK type signal, invertible and defaults to disconnected

    PINSTYLE_CE = 0x027,   // CE type signal, invertible and defaults to enabled
    PINSTYLE_RST = 0x017,  // RST type signal, invertible and defaults to not reset
    PINSTYLE_DEDI = 0x000, // dedicated signals, leave alone
    PINSTYLE_INP = 0x001,  // general inputs, no inversion/tieing but defaults low
    PINSTYLE_PU = 0x022,   // signals that float high and default high

    PINSTYLE_CARRY = 0x001, // carry chains can be floating or 0?
};

// Structures for representing how FF control sets are stored and validity-checked
struct ControlSig
{
    const NetInfo *net = nullptr;
    bool inverted = false;

    bool connected() const { return net != nullptr; }
    bool operator==(const ControlSig &other) const { return net == other.net && inverted == other.inverted; }
    bool operator!=(const ControlSig &other) const { return !(*this == other); }

    Hasher hash_into(Hasher h) const
    {
        h.hash32((net ? net->name.index : 0) | (inverted ? (1U << 30U) : 0));
        return h;
    }
};

struct FFControlSet
{
    ControlSig clk, ena, aclr, sclr, sload;

    bool operator==(const FFControlSet &other) const
    {
        return clk == other.clk && ena == other.ena && aclr == other.aclr && sclr == other.sclr && sload == other.sload;
    }
    bool operator!=(const FFControlSet &other) const { return !(*this == other); }
    Hasher hash_into(Hasher h) const
    {
        h.eat(clk);
        h.eat(ena);
        h.eat(aclr);
        h.eat(sclr);
        h.eat(sload);
        return h;
    }
};

struct MistralCellInfo
{
    struct CombInfo
    {
        // Store the nets here for fast validity checking (avoids too many map lookups in a hot path)
        std::array<const NetInfo *, 7> lut_in{};
        const NetInfo *comb_out = nullptr;

        int lut_input_count = 0;
        int used_lut_input_count = 0; // excluding those null/constant
        int lut_bits_count = 0;

        // for the LAB routeability check (see the detailed description in lab.cc); usually the same signal feeding
        // multiple ALMs in a LAB is counted multiple times, due to not knowing which routing resources it will need
        // in each case. But carry chains where we know how things will pack are allowed to share across ALMs as a
        // special case, primarily to support adders/subtractors with a 'B invert' control signal shared across all
        // ALMs.
        int chain_shared_input_count = 0;

        bool is_carry = false, is_shared = false, is_extended = false;
        bool carry_start = false, carry_end = false;

        // MLABs with compatible write ports have this set to the same non-negative integer. -1 means this isn't a
        // MLAB
        int mlab_group = -1;
        ControlSig wclk, we;
    } combInfo;
    struct FFInfo
    {
        FFControlSet ctrlset;
        const NetInfo *sdata = nullptr, *datain = nullptr;
        int32_t ctrl_set_idx;
    } ffInfo;
};

struct ALMInfo
{
    // Wires, so bitstream gen can determine connectivity
    std::array<WireId, 2> comb_out;
    std::array<WireId, 2> sel_ef;
    std::array<WireId, 4> ff_in;
    std::array<WireId, 6> mux_out; // FFT0, FFT1, FFT1L, FFB0, FFB1 and FFB1L
    // Pointers to bels
    std::array<BelId, 2> lut_bels;
    std::array<BelId, 4> ff_bels;

    bool l6_mode = false;
    bool carry_mode = false;

    // Which CLK/ENA and ACLR is chosen for each half
    std::array<int, 2> clk_ena_idx{}, aclr_idx{};

    // For keeping track of how many inputs are currently being used, for the LAB routeability check
    int unique_input_count = 0;
};

struct LABInfo
{
    // LAB or MLAB?
    bool is_mlab = false;
    std::array<ALMInfo, 10> alms;
    // Clock wires, and general routing (DATAIN.0) that can drive them
    std::array<WireId, 3> clk_wires;
    WireId fabric_clk;
    // TODO: LAB configuration (control set etc)
    std::array<bool, 2> aclr_used{};
    // Pips of the LAB tile that can't be used due to control set preallocations, empty if there are none
    std::vector<bool> blocked_pips;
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

inline bool check_assign_sig(ControlSig &sig_set, const ControlSig &sig)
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

// DATAIN mapping rules - which LAB DATAIN signals can be used for ENA and ACLR
static constexpr std::array<int, 3> ena_datain{2, 3, 0};
static constexpr std::array<int, 2> aclr_datain{3, 2};

struct MistralImpl : HimbaechelAPI
{
    ~MistralImpl() {};

    po::options_description getUArchOptions() override;
    void init_database(Arch *arch) override;
    void init(Context *ctx) override;
    void pack() override;
    void preRoute() override;
    void postRoute() override;

    void notifyBelChange(BelId bel, CellInfo *cell) override;
    bool isBelLocationValid(BelId bel, bool explain_invalid = false) const override;
    bool checkPipAvail(PipId pip) const override;

    bool isValidBelForCellType(IdString cell_type, BelId bel) const override;
    BelBucketId getBelBucketForCellType(IdString cell_type) const override;
    BelBucketId getBelBucketForBel(BelId bel) const override;

    delay_t estimateDelay(WireId src, WireId dst) const override;                                      // delay.cc
    delay_t predictDelay(Loc src_loc, IdString src_pin, Loc dst_loc, IdString dst_pin) const override; // delay.cc
    bool getCellDelay(const CellInfo *cell, IdString fromPort, IdString toPort,
                      DelayQuad &delay) const override; // delay.cc
    TimingPortClass getPortTimingClass(const CellInfo *cell, IdString port,
                                       int &clockInfoCount) const override;                                // delay.cc
    TimingClockingInfo getPortClockingInfo(const CellInfo *cell, IdString port, int index) const override; // delay.cc

    bool getClusterPlacement(ClusterId cluster, BelId root_bel,
                             std::vector<std::pair<CellInfo *, BelId>> &placement) const override;

    void configurePlacerStatic(PlacerStaticCfg &cfg) override;
    void configurePlacerHeap(PlacerHeapCfg &cfg) override;
    std::string getDefaultPlacer() const override { return "static"; }
    std::string getDefaultRouter() const override { return "router2"; }

    std::string getConstraintsFilter() const override { return "*.qsf"; }
    void loadConstraints(const std::string &filename) override;

    std::string getBitstreamFilter() const override { return "*.bt"; }
    void writeBitstream(const std::string &filename) override { write_bitstream(filename); }

    void drawBel(std::vector<GraphicElement> &g, GraphicElement::style_t style, IdString bel_type,
                 Loc loc) override; // gfx.cc

    IdString get_bank_name(BelId bel) const;
    bool is_io_cell(IdString cell_type) const;
    bool is_clkbuf_cell(IdString cell_type) const; // globals.cc
    bool is_dsp_cell(IdString cell_type) const;
    bool is_comb_cell(IdString cell_type) const;                                                   // lab.cc
    dict<IdString, IdString> get_mlab_key(const CellInfo *cell, bool include_raddr = false) const; // lab.cc

    typedef dict<IdString, CellPinStyle> CellPinsData;                          // pins.cc
    static const dict<IdString, CellPinsData> cell_pins_db;                     // pins.cc
    CellPinStyle get_cell_pin_style(const CellInfo *cell, IdString port) const; // pins.cc

    // Cell pins that are either tied to implicit constants (rather than explicitly routed constants); or are inverted.
    // Indexed by cell name and port, pins not listed are ordinary signals
    dict<IdString, dict<IdString, CellPinState>> pin_states;
    CellPinState get_pin_state(const CellInfo *cell, IdString port) const;

    // LABs, and mapping of tile to index of LAB in it, or -1 if there is none
    std::vector<LABInfo> labs;
    std::vector<int> tile_to_lab;
    void create_labs(); // lab.cc

    // Indexed by flat_index, empty until cells are packed
    std::vector<MistralCellInfo> cell_info;
    inline const MistralCellInfo::CombInfo &comb_info(const CellInfo *cell) const
    {
        return cell_info.at(cell->flat_index).combInfo;
    }
    inline const MistralCellInfo::FFInfo &ff_info(const CellInfo *cell) const
    {
        return cell_info.at(cell->flat_index).ffInfo;
    }
    idict<dict<IdString, IdString>> mlab_groups;
    bool alm_inputs_assigned = false;

    void assign_cell_info();
    void assign_comb_info(CellInfo *cell); // lab.cc
    void assign_ff_info(CellInfo *cell);   // lab.cc
    void index_control_sets();

    // Used to allow two carry chains in an ALM
    pool<IdString> small_carry_chains;

    ControlSig get_ctrlsig(const CellInfo *cell, IdString port, bool explicit_const = false);
    FFControlSet get_ctrlset(const CellInfo *cell);

    bool is_alm_legal(uint32_t lab, uint8_t alm) const; // lab.cc
    // Change of cell bound to bel is notified before it is done, so that one is given explicitly
    void update_alm_input_count(uint32_t lab, uint8_t alm, BelId changed_bel, const CellInfo *new_cell); // lab.cc
    bool check_lab_input_count(uint32_t lab) const;                                                      // lab.cc
    bool check_mlab_groups(uint32_t lab) const;                                                          // lab.cc
    bool is_lab_ctrlset_legal(uint32_t lab) const;                                                       // lab.cc

    uint64_t compute_lut_mask(uint32_t lab, uint8_t alm); // lab.cc
    void lab_pre_route();                                 // lab.cc
    void assign_control_sets(uint32_t lab);               // lab.cc
    void reassign_alm_inputs(uint32_t lab, uint8_t alm);  // lab.cc
    void reserve_route(uint32_t lab, WireId dst, int index);

    bool wires_connected(WireId src, WireId dst) const;

    void route_globals(); // globals.cc

    void write_bitstream(const std::string &filename); // bitstream.cc

    // List of IO constraints, used by QSF parser
    dict<IdString, dict<IdString, Property>> io_attr;
    void read_qsf(std::istream &in); // qsf.cc
};

} // namespace mistral

NEXTPNR_NAMESPACE_END

#endif
