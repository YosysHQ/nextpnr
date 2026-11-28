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

#include <regex>

#include "extra_data.h"
#include "himbaechel_api.h"
#include "log.h"
#include "nextpnr.h"

#define GEN_INIT_CONSTIDS
#define HIMBAECHEL_CONSTIDS "uarch/machxo2/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace {

const std::regex device_re("(LCMXO(2|3|3D)-\\d+).*");

struct MachXO2Impl : HimbaechelAPI
{
    MachXO2Impl(const std::string &device) : device(device) {}
    ~MachXO2Impl() {};

    po::options_description getUArchOptions() override
    {
        po::options_description specific("MachXO2 specific options");
        specific.add_options()("list-devices", "list all supported device names");
        //specific.add_options()("textcfg", po::value<std::string>(), "textual configuration in Trellis format to write");

        //specific.add_options()("lpf", po::value<std::vector<std::string>>(), "LPF pin constraint file(s)");
        //specific.add_options()("lpf-allow-unconstrained", "don't require LPF file(s) to constrain all IO");

        //specific.add_options()("disable-router-lutperm", "don't allow the router to permute LUT inputs");

        return specific;
    }

    void init_database(Arch *arch) override
    {
        init_uarch_constids(arch);
        std::smatch m;
        if (!std::regex_match(device, m, device_re))
            log_error("Invalid device '%s'.\n", device.c_str());
        arch->load_chipdb(stringf("machxo2/chipdb-%s.bin", m[1].str().c_str()));
        if (arch->args.options.count("list-devices")) {
            list_devices(arch);
            exit(0);
        }
    }

    void list_devices(Arch *arch)
    {
        log("Supported devices: \n");
        const auto *extra = reinterpret_cast<const MachXO2ChipExtraDataPOD *>(arch->chip_info->extra_data.get());
        for (auto &chip : extra->variants) {
            for (auto &pkg : chip.packages) {
                for (auto &speedgrade : chip.speeds) {
                    for (auto &rating : chip.suffixes) {
                        log("    %s-%d%s%s\n", chip.name.get(), speedgrade.speed, pkg.short_name.get(),
                            rating.suffix.get());
                    }
                }
            }
        }
    }

  private:
    std::string device;
};

struct MachXO2Arch : HimbaechelArch
{
    MachXO2Arch() : HimbaechelArch("machxo2") {};
    bool match_device(const std::string &device) override
    {
        return device.size() > 5 && (device.substr(0, 5) == "LCMXO" || device.substr(0, 5) == "LAMXO");
    }
    std::unique_ptr<HimbaechelAPI> create(const std::string &device) override
    {
        return std::make_unique<MachXO2Impl>(device);
    }
} machXO2Arch;

} // namespace

NEXTPNR_NAMESPACE_END
