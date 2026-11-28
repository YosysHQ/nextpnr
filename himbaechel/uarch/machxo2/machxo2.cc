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

#include <boost/iostreams/device/mapped_file.hpp>
#include <filesystem>
#include <map>
#include <sstream>

#include "command.h"
#include "extra_data.h"
#include "himbaechel_api.h"
#include "log.h"
#include "machxo2_available.h"
#include "nextpnr.h"

#define GEN_INIT_CONSTIDS
#define HIMBAECHEL_CONSTIDS "uarch/machxo2/constids.inc"
#include "himbaechel_constids.h"

NEXTPNR_NAMESPACE_BEGIN

namespace {

const void *get_himbaechel_chipdb(const std::string &filename)
{
    static std::map<std::string, boost::iostreams::mapped_file_source> files;
    if (!files.count(filename)) {
        std::string full_filename = proc_share_dirname() + "himbaechel/" + filename;
        if (std::filesystem::exists(full_filename))
            files[filename].open(full_filename);
    }
    if (files.count(filename))
        return files.at(filename).data();
    return nullptr;
}

const MachXO2ChipExtraDataPOD *get_extra_data(const RelPtr<ChipInfoPOD> *db_ptr)
{
    return reinterpret_cast<const MachXO2ChipExtraDataPOD *>(db_ptr->get()->extra_data.get());
}

static void get_chip_info(std::string device, std::string *chipdb_name, const char **device_name,
                          const char **package_name, int *device_speed)
{
    std::stringstream ss(available_devices);
    std::string name;
    while (getline(ss, name, ';')) {
        std::string chipdb = stringf("machxo2/chipdb-%s.bin", name.c_str());
        auto db_ptr = reinterpret_cast<const RelPtr<ChipInfoPOD> *>(get_himbaechel_chipdb(chipdb));
        if (!db_ptr)
            continue; // chipdb not available
        for (auto &chip : get_extra_data(db_ptr)->variants) {
            for (auto &pkg : chip.packages) {
                for (auto &speedgrade : chip.speeds) {
                    for (auto &rating : chip.suffixes) {
                        std::string devname = stringf("%s-%d%s%s", chip.name.get(), speedgrade.speed,
                                                      pkg.short_name.get(), rating.suffix.get());
                        if (device == devname) {
                            *chipdb_name = chipdb;
                            //*package_info = nullptr;
                            *package_name = pkg.name.get();
                            *device_name = chip.name.get();
                            *device_speed = speedgrade.speed;
                            //*speed_grade = &(db_ptr->get()->speed_grades[speedgrade.index]);
                            //for (auto &pi : db_ptr->get()->package_info) {
                            //    if (pkg.name.get() == pi.name.get()) {
                            //        *package_info = &pi;
                            //        break;
                            //    }
                            //}
                            return;
                        }
                    }
                }
            }
        }
    }
}

static void list_devices()
{
    log("Supported devices: \n");
    std::stringstream ss(available_devices);
    std::string name;
    while (getline(ss, name, ';')) {
        std::string chipdb = stringf("machxo2/chipdb-%s.bin", name.c_str());
        auto db_ptr = reinterpret_cast<const RelPtr<ChipInfoPOD> *>(get_himbaechel_chipdb(chipdb));
        if (!db_ptr)
            continue; // chipdb not available
        for (auto &chip : get_extra_data(db_ptr)->variants) {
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
}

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
        if (arch->args.options.count("list-devices")) {
            list_devices();
            exit(0);
        }
        std::string chipdb;
        get_chip_info(device, &chipdb, &device_name, &package_name, &device_speed);
        if (chipdb.empty())
            log_error("Unsupported MachXO2/XO3 device.\n");
        arch->load_chipdb(chipdb);
        arch->set_speed_grade(std::to_string(device_speed));
        arch->set_package(package_name);
    }

  private:
    std::string device;
    const char *device_name = nullptr;
    const char *package_name = nullptr;
    int device_speed = 0;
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
