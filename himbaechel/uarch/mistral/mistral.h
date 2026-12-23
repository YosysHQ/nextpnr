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

struct MistralImpl : HimbaechelAPI
{
    ~MistralImpl() {};

    po::options_description getUArchOptions() override;
    void init_database(Arch *arch) override;
    void pack() override;

    bool isValidBelForCellType(IdString cell_type, BelId bel) const override;
    BelBucketId getBelBucketForCellType(IdString cell_type) const override;
    BelBucketId getBelBucketForBel(BelId bel) const override;

    void configurePlacerHeap(PlacerHeapCfg &cfg) override;
    std::string getDefaultRouter() const override { return "router2"; }

    std::string getConstraintsFilter() const override { return "*.qsf"; }
    void loadConstraints(const std::string &filename) override;

    IdString get_bank_name(BelId bel) const;
    bool is_io_cell(IdString cell_type) const;

    // List of IO constraints, used by QSF parser
    dict<IdString, dict<IdString, Property>> io_attr;
    void read_qsf(std::istream &in); // qsf.cc
};

NEXTPNR_NAMESPACE_END

#endif
