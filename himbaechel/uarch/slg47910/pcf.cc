/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2026  Jonas Karg <jonas.karg@hotmail.com>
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

// Read the pin and clock constraints for the SLG47910 from a PCF file.
// Resolve the pin names to pads and check for conflicting assignments.

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "log.h"
#include "slg47910.h"

NEXTPNR_NAMESPACE_BEGIN

namespace slg47910 {

// Map each GPIO name to its pad coordinates (RBB_<row>_<col>).
static const std::map<std::string, std::pair<int, int>> &gpio_names()
{
    static const std::map<std::string, std::pair<int, int>> gpio_locations = {
            {"GPIO0", {0, 6}},    {"GPIO1", {0, 7}},    {"GPIO2", {0, 8}},    {"GPIO3", {0, 9}},    {"GPIO4", {0, 10}},
            {"GPIO5", {0, 22}},   {"GPIO6", {0, 23}},   {"GPIO7", {0, 24}},   {"GPIO8", {31, 27}},  {"GPIO9", {31, 26}},
            {"GPIO10", {31, 25}}, {"GPIO11", {31, 24}}, {"GPIO12", {31, 23}}, {"GPIO13", {31, 22}}, {"GPIO14", {31, 9}},
            {"GPIO15", {31, 8}},  {"GPIO16", {31, 6}},  {"GPIO17", {31, 5}},  {"GPIO18", {31, 4}},
    };
    return gpio_locations;
}

int gpio_index(int row, int col)
{
    static const std::map<std::pair<int, int>, int> gpio_by_location = [] {
        std::map<std::pair<int, int>, int> entries;
        for (auto &[name, coordinates] : gpio_names()) {
            entries[coordinates] = std::stoi(name.substr(4));
        }

        return entries;
    }();

    auto gpio = gpio_by_location.find({row, col});
    const bool is_unknown_gpio = gpio == gpio_by_location.end();
    return is_unknown_gpio ? -1 : gpio->second;
}

const std::map<std::string, Control> &control_names()
{
    static const std::map<std::string, Control> control_pins = [] {
        std::map<std::string, Control> entries = {
                {"PLL_REF_CLK_SELECTION", {0, 11, 0}}, {"PLL_CTRL_BYPASS", {0, 11, 1}},
                {"PLL_CTRL_EN", {0, 18, 0}},           {"PLL_CTRL_POSTDIV1[0]", {0, 19, 0}},
                {"PLL_CTRL_POSTDIV1[1]", {0, 19, 1}},  {"PLL_CTRL_POSTDIV1[2]", {0, 20, 0}},
                {"PLL_CTRL_POSTDIV2[0]", {0, 20, 1}},  {"PLL_CTRL_POSTDIV2[1]", {0, 21, 0}},
                {"PLL_CTRL_POSTDIV2[2]", {0, 21, 1}},
        };

        for (int k = 0; k < PLL_FBDIV_BITS; k++) {
            entries["PLL_CTRL_FBDIV[" + std::to_string(k) + "]"] = {0, 12 + k / 2, k % 2};
        }

        for (int k = 0; k < PLL_REFDIV_BITS; k++) {
            entries["PLL_CTRL_REFDIV[" + std::to_string(k) + "]"] = {31, 19 + k / 2, k % 2};
        }

        for (auto &[name, pin] : bram_pins()) {
            const bool is_control_pin = name.find("RDATA") == std::string::npos;
            if (is_control_pin)
                entries[name] = pin;
        }

        return entries;
    }();
    return control_pins;
}

// Map each status signal to its fixed pad input (AN-FG-019).
const std::map<std::string, Control> &status_names()
{
    static const std::map<std::string, Control> status_pins = [] {
        std::map<std::string, Control> entries = {{"PLL_LOCK", {0, 12, 1}}, {"OSC_READY", {0, 25, 0}}};

        for (auto &[name, pin] : bram_pins()) {
            const bool is_read_data = name.find("RDATA") != std::string::npos;
            if (is_read_data)
                entries[name] = pin;
        }

        return entries;
    }();
    return status_pins;
}

// Map each BRAM pin to its fixed pad (datasheet Table 12).
// The south slices 4-7 use the same rows and pin indices as north slices 0-3,
// with column = 31 - column.
const std::map<std::string, Control> &bram_pins()
{
    static const std::map<std::string, Control> bram_pin_map = [] {
        // Each of these blocks lists the pins of one slice in this format:
        //     {RBB row,   RBB column,   pin index}
        //
        // Index 0/1 selects PAD/OE for signals going to BRAM and IN0/IN1 for RDATA.
        // Entries follow the order of names below, with bit 0 first on each bus.
        //
        //   0-3    NWEN, NWCLKEN, NREN, NRCLKEN
        //   4-5    RATIO[0..1]
        //   6-13   WDATA[0..7]
        //  14-22   WADDR[0..8]
        //  23-31   RADDR[0..8]
        //  32-39   RDATA[0..7]
        constexpr int PLANNER_PINS = 40;
        static const int north_pins[BRAM_SLICES_PER_SIDE][PLANNER_PINS][3] = {
                {
                        // BRAM0 (mirrored for BRAM4)
                        {0, 26, 0}, {0, 26, 1}, {0, 27, 0}, {0, 27, 1}, {0, 28, 0}, {0, 28, 1}, {1, 31, 1}, {1, 31, 0},
                        {1, 30, 1}, {1, 30, 0}, {0, 31, 1}, {0, 31, 0}, {0, 30, 1}, {0, 30, 0}, {4, 30, 0}, {3, 31, 1},
                        {3, 31, 0}, {3, 30, 1}, {3, 30, 0}, {2, 31, 1}, {2, 31, 0}, {2, 30, 1}, {2, 30, 0}, {6, 30, 1},
                        {6, 30, 0}, {5, 31, 1}, {5, 31, 0}, {5, 30, 1}, {5, 30, 0}, {4, 31, 1}, {4, 31, 0}, {4, 30, 1},
                        {1, 31, 1}, {1, 31, 0}, {1, 30, 1}, {1, 30, 0}, {0, 31, 1}, {0, 31, 0}, {0, 30, 1}, {0, 30, 0},
                },
                {
                        // BRAM1 (mirrored for BRAM5)
                        {7, 30, 0},  {7, 30, 1},  {7, 31, 0},  {7, 31, 1},  {8, 30, 1},  {8, 30, 0},  {10, 31, 1},
                        {10, 31, 0}, {10, 30, 1}, {10, 30, 0}, {9, 31, 1},  {9, 31, 0},  {9, 30, 1},  {9, 30, 0},
                        {13, 30, 0}, {12, 31, 1}, {12, 31, 0}, {12, 30, 1}, {12, 30, 0}, {11, 31, 1}, {11, 31, 0},
                        {11, 30, 1}, {11, 30, 0}, {15, 30, 1}, {15, 30, 0}, {14, 31, 1}, {14, 31, 0}, {14, 30, 1},
                        {14, 30, 0}, {13, 31, 1}, {13, 31, 0}, {13, 30, 1}, {8, 31, 1},  {8, 31, 0},  {8, 30, 1},
                        {8, 30, 0},  {7, 31, 1},  {7, 31, 0},  {6, 31, 1},  {6, 31, 0},
                },
                {
                        // BRAM2 (mirrored for BRAM6)
                        {15, 31, 0}, {15, 31, 1}, {16, 30, 0}, {16, 30, 1}, {16, 31, 1}, {16, 31, 0}, {19, 30, 1},
                        {19, 30, 0}, {18, 31, 1}, {18, 31, 0}, {18, 30, 1}, {18, 30, 0}, {17, 31, 1}, {17, 31, 0},
                        {21, 31, 0}, {21, 30, 1}, {21, 30, 0}, {20, 31, 1}, {20, 31, 0}, {20, 30, 1}, {20, 30, 0},
                        {19, 31, 1}, {19, 31, 0}, {23, 31, 1}, {23, 31, 0}, {23, 30, 1}, {23, 30, 0}, {22, 31, 1},
                        {22, 31, 0}, {22, 30, 1}, {22, 30, 0}, {21, 31, 1}, {15, 30, 1}, {15, 30, 0}, {14, 31, 1},
                        {14, 31, 0}, {14, 30, 1}, {14, 30, 0}, {13, 31, 1}, {13, 31, 0},
                },
                {
                        // BRAM3 (mirrored for BRAM7)
                        {24, 31, 0}, {24, 31, 1}, {25, 30, 0}, {25, 30, 1}, {25, 31, 1}, {25, 31, 0}, {28, 30, 1},
                        {28, 30, 0}, {27, 31, 1}, {27, 31, 0}, {27, 30, 1}, {27, 30, 0}, {26, 31, 1}, {26, 31, 0},
                        {30, 31, 0}, {30, 30, 1}, {30, 30, 0}, {29, 31, 1}, {29, 31, 0}, {29, 30, 1}, {29, 30, 0},
                        {28, 31, 1}, {28, 31, 0}, {31, 28, 1}, {31, 28, 0}, {31, 29, 1}, {31, 29, 0}, {31, 31, 1},
                        {31, 31, 0}, {31, 30, 1}, {31, 30, 0}, {30, 31, 1}, {22, 30, 1}, {22, 30, 0}, {21, 31, 1},
                        {21, 31, 0}, {21, 30, 1}, {21, 30, 0}, {20, 31, 1}, {20, 31, 0},
                },
        };

        std::vector<std::string> pin_names = {"NWEN", "NWCLKEN", "NREN", "NRCLKEN"};
        const std::vector<std::pair<std::string, int>> buses = {
                {"RATIO", 2}, {"WDATA", 8}, {"WADDR", 9}, {"RADDR", 9}, {"RDATA", 8},
        };

        for (const auto &[bus, width] : buses) {
            for (int i = 0; i < width; i++) {
                pin_names.push_back(bus + "[" + std::to_string(i) + "]");
            }
        }

        // Entries 40-42 are WCLKINV, RCLKINV and PD, one row per north slice.
        // The I/O planner omits these pins, so their offsets come from EFLX1K_T40ULP_2P4KB.ram_def.
        // Each pair of slices uses the two outputs of one PD pad.
        static const int extra_pins[BRAM_SLICES_PER_SIDE][3][3] = {
                {{0, 29, 0}, {0, 29, 1}, {6, 31, 0}},
                {{8, 31, 0}, {8, 31, 1}, {6, 31, 1}},
                {{17, 30, 0}, {17, 30, 1}, {24, 30, 0}},
                {{26, 30, 0}, {26, 30, 1}, {24, 30, 1}},
        };

        for (const char *name : {"WCLKINV", "RCLKINV", "PD"}) {
            pin_names.push_back(name);
        }

        std::map<std::string, Control> entries;
        for (int slice_index = 0; slice_index < BRAM_SLICES; slice_index++) {
            for (size_t pin_index = 0; pin_index < pin_names.size(); pin_index++) {
                const int north_slice = slice_index % BRAM_SLICES_PER_SIDE;
                const bool is_planner_pin = pin_index < PLANNER_PINS;
                const int *coordinates = is_planner_pin ? north_pins[north_slice][pin_index]
                                                        : extra_pins[north_slice][pin_index - PLANNER_PINS];

                const bool is_north_slice = slice_index < BRAM_SLICES_PER_SIDE;
                const int column = is_north_slice ? coordinates[1] : GRID_SIZE - 1 - coordinates[1];

                const std::string pin_name = "BRAM" + std::to_string(slice_index) + "_" + pin_names[pin_index];
                entries[pin_name] = {coordinates[0], column, coordinates[2]};
            }
        }

        return entries;
    }();

    return bram_pin_map;
}

// Check whether the pad uses the separate BRAM bit layout in emit_sdc.py.
bool is_bram_pad(int row, int col)
{
    static const std::set<std::pair<int, int>> pads = [] {
        std::set<std::pair<int, int>> locations;
        for (auto &[name, pin] : bram_pins()) {
            locations.insert({pin.row, pin.col});
        }

        return locations;
    }();

    return pads.count({row, col}) != 0;
}

// Map each BRAM clock name to its read or write mux (datasheet Table 10).
static const std::map<std::string, int> &bram_clock_names()
{
    static const std::map<std::string, int> clock_muxes = {
            {"BRAM_N_WCLK", BRAM_NORTH_WCLK},
            {"BRAM_N_RCLK", BRAM_NORTH_RCLK},
            {"BRAM_S_WCLK", BRAM_SOUTH_WCLK},
            {"BRAM_S_RCLK", BRAM_SOUTH_RCLK},
    };

    return clock_muxes;
}

const std::map<std::string, ClockToken> &clock_tokens()
{
    static const std::map<std::string, ClockToken> clock_inputs = {
            {"W0", {0, 0, "W"}}, {"N0", {1, 0, "N"}}, {"N1", {2, 1, "N"}},
            {"W1", {3, 0, "W"}}, {"E0", {4, 1, "E"}}, {"E1", {5, 1, "E"}},
    };

    return clock_inputs;
}

BelId SlgImpl::iob_at(int row, int col, const std::string &source_location)
{
    // RBB names use (row, column), while Loc uses (column, row).
    BelId bel = ctx->getBelByLocation(Loc(col, row, 0));

    const bool is_invalid_pad = bel == BelId() || ctx->getBelType(bel) != id_SLG_IOB;
    if (is_invalid_pad)
        log_error("slg47910: %s: (%d,%d) is not a pad\n", source_location.c_str(), row, col);

    return bel;
}

static int parse_strength(const std::vector<std::string> &words, size_t &i, const std::string &source_location)
{
    const std::string &option = words[i];
    bool is_pullup_option = option == "-pullup";
    const char *choices = is_pullup_option ? "no|yes|1x|2x" : "1x|2x";

    i++;
    const bool is_missing_argument = i == words.size();
    if (is_missing_argument)
        log_error("slg47910: %s: %s needs an argument (%s)\n", source_location.c_str(), option.c_str(), choices);

    std::string value = words[i];
    for (char &character : value) {
        character = std::tolower(static_cast<unsigned char>(character));
    }

    const bool is_single_strength = value == "1x" || value == "1";
    if (is_single_strength)
        return 1;
    const bool is_double_strength = value == "2x" || (!is_pullup_option && value == "2");
    if (is_double_strength)
        return 2;

    if (is_pullup_option) {
        const bool enables_pullup = value == "yes";
        if (enables_pullup)
            return 1;

        const bool disables_pullup =
                value == "no" || value == "0" || value == "off" || value == "none" || value == "hiz" || value == "hi-z";

        if (disables_pullup)
            return 0;
    }

    log_error("slg47910: %s: unknown %s value %s (expected %s)\n", source_location.c_str(), option.c_str(),
              words[i].c_str(), choices);
}

// Read the pin constraints and warn about unused ports unless set_io specifies -nowarn.
void SlgImpl::read_pins()
{
    const bool has_pin_file = ctx->args.options.count("pins") != 0;
    if (!has_pin_file)
        return;

    std::string path = ctx->args.options.at("pins").as<std::string>();
    std::ifstream pin_file(path);

    const bool failed_to_open = !pin_file;
    if (failed_to_open)
        log_error("slg47910: cannot open the pin file %s\n", path.c_str());

    std::string line;
    int line_number = 0;
    std::set<std::tuple<int, int, int>> claimed_pins; // (row, col, output): -1 a whole pad
    std::set<std::string> constrained_ports;

    while (std::getline(pin_file, line)) {
        line_number++;
        line = line.substr(0, line.find('#'));

        std::istringstream line_stream(line);
        std::vector<std::string> words;
        for (std::string word; line_stream >> word;) {
            words.push_back(word);
        }

        const bool is_blank_line = words.empty();
        if (is_blank_line)
            continue;

        std::string source_location = path + ":" + std::to_string(line_number);
        const std::string &command = words[0];

        const bool is_frequency_constraint = command == "set_frequency";
        if (is_frequency_constraint) {
            char *parse_end = nullptr;
            const bool has_net_and_frequency = words.size() == 3;
            float mhz = has_net_and_frequency ? strtof(words[2].c_str(), &parse_end) : 0;
            const bool is_number = has_net_and_frequency && parse_end != words[2].c_str() && *parse_end == 0;

            const bool is_valid_frequency = is_number && std::isfinite(mhz) && mhz > 0;

            if (!is_valid_frequency) {
                log_error("slg47910: %s: expected `set_frequency <net> <MHz>`\n", source_location.c_str());
            }

            ctx->addClock(ctx->id(words[1]), mhz);
            continue;
        }

        const bool has_clock_token = words.size() > 2;
        const bool is_legacy_clock_command = command == "set_clk";
        if (is_legacy_clock_command)
            log_error("slg47910: %s: set_clk is `set_io <port> %s` now "
                      "(PCF)\n",
                      source_location.c_str(), has_clock_token ? words[2].c_str() : "W0");

        const bool is_io_constraint = command == "set_io";
        if (!is_io_constraint)
            log_error("slg47910: %s: expected set_io or set_frequency\n", source_location.c_str());

        IoConfig io_config;
        std::vector<std::string> arguments;
        bool should_suppress_warnings = false;
        int pullup_strength = -1;

        for (size_t i = 1; i < words.size(); i++) {
            const std::string &option = words[i];
            const bool is_argument = option[0] != '-';
            const bool suppresses_warnings = option == "-nowarn";
            const bool selects_open_drain = option == "-open_drain";
            const bool selects_push_pull = option == "-push_pull";
            const bool sets_pullup = option == "-pullup";
            const bool sets_pullup_strength = option == "-pullup_resistor";
            const bool sets_drive = option == "-drive";

            if (is_argument)
                arguments.push_back(option);
            else if (suppresses_warnings)
                should_suppress_warnings = true;
            else if (selects_open_drain)
                io_config.open_drain = 1;
            else if (selects_push_pull)
                io_config.open_drain = 0;
            else if (sets_pullup)
                io_config.pullup = parse_strength(words, i, source_location);
            else if (sets_pullup_strength)
                pullup_strength = parse_strength(words, i, source_location);
            else if (sets_drive)
                io_config.drive = parse_strength(words, i, source_location) - 1;
            else
                log_warning("slg47910: %s: ignoring %s\n", source_location.c_str(), words[i].c_str());
        }

        const bool has_pullup_strength = pullup_strength >= 0;
        if (has_pullup_strength) {
            const bool is_pullup_disabled = io_config.pullup == 0;
            if (is_pullup_disabled)
                log_error("slg47910: %s: -pullup_resistor cannot be combined "
                          "with -pullup no\n",
                          source_location.c_str());

            io_config.pullup = pullup_strength;
        }

        const bool uses_legacy_coordinates = arguments.size() == 3 &&
                                             std::isdigit(static_cast<unsigned char>(arguments[1][0])) != 0 &&
                                             std::isdigit(static_cast<unsigned char>(arguments[2][0])) != 0;

        if (uses_legacy_coordinates)
            log_error("slg47910: %s: a pad by its row and column is "
                      "RBB_%s_%s now\n",
                      source_location.c_str(), arguments[1].c_str(), arguments[2].c_str());

        const bool has_port_and_pin = arguments.size() == 2;
        if (!has_port_and_pin)
            log_error("slg47910: %s: expected `set_io [options] <port> <pin>`\n", source_location.c_str());

        std::string port = arguments[0];
        std::string pin_name = arguments[1];
        for (auto &character : pin_name) {
            character = std::toupper(static_cast<unsigned char>(character));
        }

        auto design_port = ctx->ports.find(ctx->id(port));
        const bool is_connected = design_port != ctx->ports.end() && design_port->second.net;
        if (!is_connected) {
            if (!should_suppress_warnings)
                log_warning("slg47910: %s: the design has no port %s\n", source_location.c_str(), port.c_str());

            continue;
        }

        const bool is_first_constraint = constrained_ports.insert(port).second;
        if (!is_first_constraint)
            log_error("slg47910: %s: %s is constrained twice\n", source_location.c_str(), port.c_str());

        auto check_no_iocfg = [&]() {
            const bool has_electrical_options = io_config.any();
            if (has_electrical_options)
                log_error("slg47910: %s: electrical options "
                          "(-pullup/-drive/-open_drain) only apply to GPIO0-18, not %s\n",
                          source_location.c_str(), pin_name.c_str());
        };

        const bool is_clock_input = clock_tokens().count(pin_name) != 0;
        if (is_clock_input) {
            check_no_iocfg();

            // E0 and E1 are reserved for fabric clocks
            const bool is_fabric_clock = pin_name[0] == 'E';
            if (is_fabric_clock)
                log_error("slg47910: %s: no clock input %s (W0, W1, N0 or N1)\n", source_location.c_str(),
                          pin_name.c_str());

            clock_ports[port] = pin_name;
            continue;
        }

        auto record_bram_usage = [&](const std::string &bram_pin_name) {
            if (bram_pin_name.rfind("BRAM", 0) != 0 || bram_pin_name.size() < 5)
                return;
            if (bram_pin_name[4] == '_' && bram_pin_name.size() >= 6) {
                bram_blocks.insert(bram_pin_name[5]);
            } else if (std::isdigit(static_cast<unsigned char>(bram_pin_name[4])) != 0) {
                const int slice_number = bram_pin_name[4] - '0';
                bram_slices.insert(slice_number);
                bram_blocks.insert(slice_number < BRAM_SLICES_PER_SIDE ? 'N' : 'S');
            }
        };

        auto bram_clock = bram_clock_names().find(pin_name);
        const bool is_bram_clock = bram_clock != bram_clock_names().end();
        if (is_bram_clock) {
            check_no_iocfg();

            const bool is_clock_taken = !claimed_pins.insert({-1, bram_clock->second, 0}).second;
            if (is_clock_taken)
                log_error("slg47910: %s: %s taken twice\n", source_location.c_str(), pin_name.c_str());

            record_bram_usage(pin_name);
            bram_clock_ports.push_back({port, bram_clock->second});
            continue;
        }

        auto gpio = gpio_names().find(pin_name);
        auto control = control_names().find(pin_name);
        int row;
        int col;

        const bool is_control_pin = control != control_names().end();
        if (is_control_pin) {
            check_no_iocfg();
            const Control &pin = control->second;

            const bool is_output_taken = !claimed_pins.insert({pin.row, pin.col, pin.out}).second;
            const bool is_whole_pad_taken = claimed_pins.count({pin.row, pin.col, -1}) != 0;
            const bool has_control_conflict = is_output_taken || is_whole_pad_taken;
            if (has_control_conflict)
                log_error("slg47910: %s: %s taken twice\n", source_location.c_str(), pin_name.c_str());

            record_bram_usage(pin_name);
            control_ports[port] = pin;
            continue;
        }

        auto status = status_names().find(pin_name);
        const bool is_status_pin = status != status_names().end();
        if (is_status_pin) {
            check_no_iocfg();

            // The control outputs use indices 0 and 1, so status inputs start at 2.
            const Control &pin = status->second;
            const bool is_input_taken = !claimed_pins.insert({pin.row, pin.col, 2 + pin.out}).second;
            if (is_input_taken)
                log_error("slg47910: %s: %s taken twice\n", source_location.c_str(), pin_name.c_str());

            record_bram_usage(pin_name);
            status_ports[port] = pin;

            continue;
        }

        const bool is_oscillator_enable = pin_name == "OSC_CTRL_EN";
        const bool is_named_gpio = gpio != gpio_names().end();
        if (is_oscillator_enable) {
            row = 0;
            col = 25;
        } else if (is_named_gpio)
            std::tie(row, col) = gpio->second;
        else {
            char extra;
            const bool has_invalid_coordinates = sscanf(pin_name.c_str(), "RBB_%d_%d%c", &row, &col, &extra) != 2;

            if (has_invalid_coordinates)
                log_error("slg47910: %s: no pin %s (GPIO<n>, "
                          "RBB_<row>_<col>, W0, ...)\n",
                          source_location.c_str(), pin_name.c_str());
        }

        const bool is_pad_taken = !claimed_pins.insert({row, col, -1}).second;
        const bool is_output_taken = claimed_pins.count({row, col, 0}) != 0 || claimed_pins.count({row, col, 1}) != 0;

        const bool has_pad_conflict = is_pad_taken || is_output_taken;
        if (has_pad_conflict) {
            log_error("slg47910: %s: pad (%d,%d) taken twice\n", source_location.c_str(), row, col);
        }

        const bool has_electrical_options = io_config.any();
        if (has_electrical_options) {
            int gpio_number = gpio_index(row, col);
            const bool is_gpio = gpio_number >= 0;
            if (!is_gpio)
                log_error("slg47910: %s: electrical options only apply to GPIO0-18, not "
                          "%s\n",
                          source_location.c_str(), pin_name.c_str());

            gpio_configs[gpio_number] = io_config;
        }

        io_bels[port] = iob_at(row, col, source_location);
    }
}

} // namespace slg47910

NEXTPNR_NAMESPACE_END
