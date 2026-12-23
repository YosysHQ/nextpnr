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

#include "log.h"
#include "nextpnr.h"

#define GEN_INIT_CONSTIDS
#define HIMBAECHEL_UARCH mistral
#include "mistral.h"

NEXTPNR_NAMESPACE_BEGIN

po::options_description MistralImpl::getUArchOptions()
{
    po::options_description specific("Mistral specific options");
    specific.add_options()("qsf", po::value<std::string>(), "path to QSF constraints file");
    return specific;
}

void MistralImpl::init_database(Arch *arch)
{
    init_uarch_constids(arch);
    arch->load_partnumber();
}

void MistralImpl::pack()
{
    const ArchArgs &args = ctx->args;
    if (args.options.count("qsf"))
        loadConstraints(args.options.at("qsf").as<std::string>());
}

void MistralImpl::loadConstraints(const std::string &filename)
{
    auto in = open_ifstream_and_log_error(filename, "input QSF file");
    read_qsf(in);
}

IdString MistralImpl::get_bank_name(BelId bel) const
{
    const PadInfoPOD *pad = ctx->get_bel_package_pin(bel);
    if (!pad)
        return IdString();
    auto extra_data = reinterpret_cast<const MistralChipExtraDataPOD *>(ctx->chip_info->extra_data.get());
    return IdString(extra_data->bank_names[pad->pad_bank]);
}

BelBucketId MistralImpl::getBelBucketForBel(BelId bel) const
{
    IdString bel_type = ctx->getBelType(bel);
    if (bel_type == id_MISTRAL_MCOMB)
        return id_MISTRAL_COMB;
    else
        return bel_type;
}

namespace {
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
