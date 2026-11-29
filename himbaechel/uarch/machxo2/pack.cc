/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2026  The Project Trellis Authors.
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

#include "design_utils.h"
#include "log.h"
#include "machxo2.h"
#include "util.h"

#define HIMBAECHEL_CONSTIDS "uarch/machxo2/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace {

class MachXO2Packer
{
public:
    MachXO2Packer(Context *ctx, MachXO2Impl *uarch) : ctx(ctx), uarch(uarch) {};

    void pack();
private:
    void read_lpf();

    Context *ctx;
    MachXO2Impl *uarch;
};

void MachXO2Packer::read_lpf()
{
    const ArchArgs &args = ctx->args;
    if (!args.options.count("lpf"))
        return;
    std::vector<std::string> files = args.options.at("lpf").as<std::vector<std::string>>();
    for (const auto &filename : files) {
        auto in = open_ifstream_and_log_error(filename, "LPF file");
        if (!uarch->apply_lpf(filename, in))
            log_error("failed to parse LPF file '%s'\n", filename.c_str());
    }

    for (auto &cell : ctx->cells) {
        CellInfo *ci = cell.second.get();
        if (ci->type == ctx->id("$nextpnr_ibuf") || ci->type == ctx->id("$nextpnr_obuf") ||
            ci->type == ctx->id("$nextpnr_iobuf")) {
            if (!ci->attrs.count(id_LOC)) {
                if (args.options.count("lpf-allow-unconstrained"))
                    log_warning("IO '%s' is unconstrained in LPF and will be automatically placed\n",
                                cell.first.c_str(ctx));
                else
                    log_error("IO '%s' is unconstrained in LPF (override this error with "
                              "-o lpf-allow-unconstrained)\n",
                              cell.first.c_str(ctx));
            }
        }
    }
}

void MachXO2Packer::pack()
{
    read_lpf();
}

};

void MachXO2Impl::pack()
{
    MachXO2Packer packer(ctx, this);
    packer.pack();
}

NEXTPNR_NAMESPACE_END
