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

#include "extra_data.h"
#include "himbaechel_api.h"
#include "log.h"
#include "nextpnr.h"

#define GEN_INIT_CONSTIDS
#define HIMBAECHEL_CONSTIDS "uarch/mistral/constids.inc"
#define HIMBAECHEL_UARCH mistral
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace {
struct MistralImpl : HimbaechelAPI
{
    ~MistralImpl() {};

    po::options_description getUArchOptions() override
    {
        po::options_description specific("Mistral specific options");
        return specific;
    }

    void init_database(Arch *arch) override
    {
        init_uarch_constids(arch);
        arch->load_partnumber();
    }

    IdString get_bank_name(BelId bel) const
    {
        const PadInfoPOD *pad = ctx->get_bel_package_pin(bel);
        if (!pad)
            return IdString();
        auto extra_data = reinterpret_cast<const MistralChipExtraDataPOD *>(ctx->chip_info->extra_data.get());
        return IdString(extra_data->bank_names[pad->pad_bank]);
    }

    BelBucketId getBelBucketForBel(BelId bel) const override
    {
        IdString bel_type = ctx->getBelType(bel);
        if (bel_type == id_MISTRAL_MCOMB)
            return id_MISTRAL_COMB;
        else
            return bel_type;
    }
};

struct MistralArch : HimbaechelArch
{
    MistralArch() : HimbaechelArch("mistral") {};
    bool match_device(const std::string &device) override { return device.size() > 2 && device.substr(0, 2) == "5C"; }
    std::unique_ptr<HimbaechelAPI> create(const std::string &device) override
    {
        return std::make_unique<MistralImpl>();
    }
} mistralArch;
} // namespace

NEXTPNR_NAMESPACE_END
