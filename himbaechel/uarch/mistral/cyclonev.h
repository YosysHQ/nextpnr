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

#ifndef CYCLONEV_H
#define CYCLONEV_H

#include <map>
#include <ostream>
#include <set>
#include <string>

#include "log.h"
#include "nextpnr.h"

NEXTPNR_NAMESPACE_BEGIN

namespace mistral {

// Replacement for part of CycloneV class from Mistral library
struct CycloneV
{
    typedef const char *block_type_t;
    typedef const char *port_type_t;
    typedef const char *bmux_type_t;
    typedef Loc pos_t;
    typedef std::string rnode_t; // empty if there is no such node

    // Blocks
    static constexpr block_type_t LAB = "LAB";
    static constexpr block_type_t MLAB = "MLAB";
    static constexpr block_type_t GPIO = "GPIO";
    static constexpr block_type_t DQS16 = "DQS16";
    static constexpr block_type_t CMUXHG = "CMUXHG";
    static constexpr block_type_t CMUXVG = "CMUXVG";
    static constexpr block_type_t M10K = "M10K";
    static constexpr block_type_t DSP = "DSP";

    // Ports
    static constexpr port_type_t OEIN = "OEIN";

    // Block muxes, options and their values
    static constexpr bmux_type_t ACC_INV = "ACC_INV";
    static constexpr bmux_type_t ACLR0 = "ACLR0";
    static constexpr bmux_type_t ACLR0_INV = "ACLR0_INV";
    static constexpr bmux_type_t ACLR0_SEL = "ACLR0_SEL";
    static constexpr bmux_type_t ACLR1_INV = "ACLR1_INV";
    static constexpr bmux_type_t ACLR1_SEL = "ACLR1_SEL";
    static constexpr bmux_type_t ADDER = "ADDER";
    static constexpr bmux_type_t ARITH_SEL = "ARITH_SEL";
    static constexpr bmux_type_t ASYNC = "ASYNC";
    static constexpr bmux_type_t AX_SIGNED = "AX_SIGNED";
    static constexpr bmux_type_t AY_SIGNED = "AY_SIGNED";
    static constexpr bmux_type_t A_DATA_FLOW_THRU = "A_DATA_FLOW_THRU";
    static constexpr bmux_type_t A_DATA_WIDTH = "A_DATA_WIDTH";
    static constexpr bmux_type_t A_FAST_WRITE = "A_FAST_WRITE";
    static constexpr bmux_type_t A_OUTPUT_SEL = "A_OUTPUT_SEL";
    static constexpr bmux_type_t A_SAEN_DELAY = "A_SAEN_DELAY";
    static constexpr bmux_type_t A_SA_WREN_DELAY = "A_SA_WREN_DELAY";
    static constexpr bmux_type_t A_WL_DELAY = "A_WL_DELAY";
    static constexpr bmux_type_t A_WR_TIMER_PULSE = "A_WR_TIMER_PULSE";
    static constexpr bmux_type_t BCLK_SEL = "BCLK_SEL";
    static constexpr bmux_type_t BCLR_SEL = "BCLR_SEL";
    static constexpr bmux_type_t BDFF0 = "BDFF0";
    static constexpr bmux_type_t BDFF1 = "BDFF1";
    static constexpr bmux_type_t BDFF1L = "BDFF1L";
    static constexpr bmux_type_t BEF_SEL = "BEF_SEL";
    static constexpr bmux_type_t BMODE = "BMODE";
    static constexpr bmux_type_t BOT_CLK_INV = "BOT_CLK_INV";
    static constexpr bmux_type_t BOT_R_SEL = "BOT_R_SEL";
    static constexpr bmux_type_t BOT_W_SEL = "BOT_W_SEL";
    static constexpr bmux_type_t BPKREG0 = "BPKREG0";
    static constexpr bmux_type_t BPKREG1 = "BPKREG1";
    static constexpr bmux_type_t BSCLR_DIS = "BSCLR_DIS";
    static constexpr bmux_type_t BSLOAD_EN = "BSLOAD_EN";
    static constexpr bmux_type_t BTO_DIS = "BTO_DIS";
    static constexpr bmux_type_t BX_SIGNED = "BX_SIGNED";
    static constexpr bmux_type_t BY_SIGNED = "BY_SIGNED";
    static constexpr bmux_type_t B_DATA_FLOW_THRU = "B_DATA_FLOW_THRU";
    static constexpr bmux_type_t B_DATA_WIDTH = "B_DATA_WIDTH";
    static constexpr bmux_type_t B_FAST_WRITE = "B_FAST_WRITE";
    static constexpr bmux_type_t B_OUTPUT_SEL = "B_OUTPUT_SEL";
    static constexpr bmux_type_t B_SAEN_DELAY = "B_SAEN_DELAY";
    static constexpr bmux_type_t B_SA_WREN_DELAY = "B_SA_WREN_DELAY";
    static constexpr bmux_type_t B_WL_DELAY = "B_WL_DELAY";
    static constexpr bmux_type_t B_WR_TIMER_PULSE = "B_WR_TIMER_PULSE";
    static constexpr bmux_type_t CLK0 = "CLK0";
    static constexpr bmux_type_t CLK0_INV = "CLK0_INV";
    static constexpr bmux_type_t CLK0_SEL = "CLK0_SEL";
    static constexpr bmux_type_t CLK1 = "CLK1";
    static constexpr bmux_type_t CLK1_INV = "CLK1_INV";
    static constexpr bmux_type_t CLK1_SEL = "CLK1_SEL";
    static constexpr bmux_type_t CLK2 = "CLK2";
    static constexpr bmux_type_t CLK2_INV = "CLK2_INV";
    static constexpr bmux_type_t CLK2_SEL = "CLK2_SEL";
    static constexpr bmux_type_t CLKA_SEL = "CLKA_SEL";
    static constexpr bmux_type_t COMPRESSION_DIS = "COMPRESSION_DIS";
    static constexpr bmux_type_t C_E = "C_E";
    static constexpr bmux_type_t DATA_INV = "DATA_INV";
    static constexpr bmux_type_t DEC_INV = "DEC_INV";
    static constexpr bmux_type_t DIN0 = "DIN0";
    static constexpr bmux_type_t DIN2 = "DIN2";
    static constexpr bmux_type_t DIN3 = "DIN3";
    static constexpr bmux_type_t DIS = "DIS";
    static constexpr bmux_type_t DISABLE_UNUSED = "DISABLE_UNUSED";
    static constexpr bmux_type_t DRIVE_STRENGTH = "DRIVE_STRENGTH";
    static constexpr bmux_type_t D_E = "D_E";
    static constexpr bmux_type_t EN0_EN = "EN0_EN";
    static constexpr bmux_type_t EN0_NINV = "EN0_NINV";
    static constexpr bmux_type_t EN1_EN = "EN1_EN";
    static constexpr bmux_type_t EN1_NINV = "EN1_NINV";
    static constexpr bmux_type_t EN2_EN = "EN2_EN";
    static constexpr bmux_type_t EN2_NINV = "EN2_NINV";
    static constexpr bmux_type_t E_0 = "E_0";
    static constexpr bmux_type_t E_1 = "E_1";
    static constexpr bmux_type_t F = "F";
    static constexpr bmux_type_t FAST = "FAST";
    static constexpr bmux_type_t GIN2 = "GIN2";
    static constexpr bmux_type_t INPUT_REG4_SEL = "INPUT_REG4_SEL";
    static constexpr bmux_type_t INPUT_SEL = "INPUT_SEL";
    static constexpr bmux_type_t IOCSR_STD = "IOCSR_STD";
    static constexpr bmux_type_t LUT_MASK = "LUT_MASK";
    static constexpr bmux_type_t MCRG_VOLTAGE = "MCRG_VOLTAGE";
    static constexpr bmux_type_t MODE = "MODE";
    static constexpr bmux_type_t NLUT = "NLUT";
    static constexpr bmux_type_t PRE_SYNENB = "PRE_SYNENB";
    static constexpr bmux_type_t PRELOAD_INV = "PRELOAD_INV";
    static constexpr bmux_type_t RAM = "RAM";
    static constexpr bmux_type_t RAM_DIS = "RAM_DIS";
    static constexpr bmux_type_t RB_T9_SEL_EREG_CFF_DELAY = "RB_T9_SEL_EREG_CFF_DELAY";
    static constexpr bmux_type_t SCLR_DIS = "SCLR_DIS";
    static constexpr bmux_type_t SCLR_INV = "SCLR_INV";
    static constexpr bmux_type_t SEL_LOCKED_DPA = "SEL_LOCKED_DPA";
    static constexpr bmux_type_t SLOAD_EN = "SLOAD_EN";
    static constexpr bmux_type_t SLOAD_INV = "SLOAD_INV";
    static constexpr bmux_type_t SLOW = "SLOW";
    static constexpr bmux_type_t SUB_INV = "SUB_INV";
    static constexpr bmux_type_t TCLK_SEL = "TCLK_SEL";
    static constexpr bmux_type_t TCLR_SEL = "TCLR_SEL";
    static constexpr bmux_type_t TDFF0 = "TDFF0";
    static constexpr bmux_type_t TDFF1 = "TDFF1";
    static constexpr bmux_type_t TDFF1L = "TDFF1L";
    static constexpr bmux_type_t TEF_SEL = "TEF_SEL";
    static constexpr bmux_type_t TESTSYN_ENOUT_SELECT = "TESTSYN_ENOUT_SELECT";
    static constexpr bmux_type_t TMODE = "TMODE";
    static constexpr bmux_type_t TOP_CLK_SEL = "TOP_CLK_SEL";
    static constexpr bmux_type_t TOP_W_INV = "TOP_W_INV";
    static constexpr bmux_type_t TOP_W_SEL = "TOP_W_SEL";
    static constexpr bmux_type_t TPKREG0 = "TPKREG0";
    static constexpr bmux_type_t TPKREG1 = "TPKREG1";
    static constexpr bmux_type_t TRUE_DUAL_PORT = "TRUE_DUAL_PORT";
    static constexpr bmux_type_t TSCLR_DIS = "TSCLR_DIS";
    static constexpr bmux_type_t TSLOAD_EN = "TSLOAD_EN";
    static constexpr bmux_type_t TTO_DIS = "TTO_DIS";
    static constexpr bmux_type_t T_FEEDBACK_SEL = "T_FEEDBACK_SEL";
    static constexpr bmux_type_t USE_WEAK_PULLUP = "USE_WEAK_PULLUP";
    static constexpr bmux_type_t V3P3_LVTTL_16MA_LVCMOS_2MA = "V3P3_LVTTL_16MA_LVCMOS_2MA";
    static constexpr bmux_type_t VCCL = "VCCL";
    static constexpr bmux_type_t WRITE_EN = "WRITE_EN";
    static constexpr bmux_type_t WRITE_PULSE_LENGTH = "WRITE_PULSE_LENGTH";

    CycloneV(const std::string &model) : model(model) {};

    static pos_t xy2pos(int x, int y) { return Loc(x, y, 0); }
    static rnode_t rnode(const std::string &type, int x, int y, int z)
    {
        return stringf("%s.%03d.%03d.%04d", type.c_str(), x, y, z);
    }

    void clear()
    {
        opts.clear();
        links.clear();
        bmuxes.clear();
        invs.clear();
    }

    void rnode_link(const rnode_t &n1, const rnode_t &n2) { links.emplace(n1, n2); }

    void opt_b_set(bmux_type_t mux, bool s) { opts[mux] = s ? "1" : "0"; }

    void bmux_m_set(block_type_t btype, pos_t pos, bmux_type_t mux, int midx, bmux_type_t s)
    {
        bmux_set(btype, pos, mux, midx, s);
    }
    void bmux_n_set(block_type_t btype, pos_t pos, bmux_type_t mux, int midx, uint32_t s)
    {
        bmux_set(btype, pos, mux, midx, std::to_string(s));
    }
    void bmux_b_set(block_type_t btype, pos_t pos, bmux_type_t mux, int midx, bool s)
    {
        bmux_set(btype, pos, mux, midx, s ? "1" : "0");
    }
    void bmux_r_set(block_type_t btype, pos_t pos, bmux_type_t mux, int midx, uint64_t s)
    {
        // All bits must be given; other than LUT and M10K contents these are small
        int digits = (mux == std::string(LUT_MASK))   ? 16
                     : (mux == std::string(RAM))      ? 10
                     : (mux == std::string(DATA_INV)) ? 3
                                                      : 2;
        std::string value;
        for (int i = digits - 1; i >= 0; i--)
            value += "0123456789abcdef"[(s >> (4 * i)) & 0xf];
        bmux_set(btype, pos, mux, midx, value);
    }

    void inv_set(const rnode_t &node, bool value)
    {
        if (!node.empty())
            invs[node] = value ? "1" : "0";
    }

    void bt_save(std::ostream &out) const
    {
        out << "m " << model << std::endl;
        for (auto &opt : opts)
            out << "o " << opt.first << " " << opt.second << std::endl;
        for (auto &link : links)
            out << "r " << link.first << " " << link.second << std::endl;
        for (auto &bmux : bmuxes)
            out << "s " << bmux.first << " " << bmux.second << std::endl;
        for (auto &inv : invs)
            out << "i " << inv.first << " " << inv.second << std::endl;
    }

  private:
    void bmux_set(block_type_t btype, pos_t pos, bmux_type_t mux, int midx, const std::string &s)
    {
        bmuxes[stringf("%s.%03d.%03d:%s.%d", btype, pos.x, pos.y, mux, midx)] = s;
    }

    std::string model;
    std::map<std::string, std::string> opts, bmuxes, invs;
    std::set<std::pair<rnode_t, rnode_t>> links;
};

} // namespace mistral

NEXTPNR_NAMESPACE_END

#endif
