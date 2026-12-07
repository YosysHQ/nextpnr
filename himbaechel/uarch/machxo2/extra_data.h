/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2018  Claire Xenia Wolf <claire@yosyshq.com>
 *  Copyright (C) 2021  William D. Jones <wjones@wdj-consulting.com>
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

#ifndef MACHXO2_EXTRA_DATA_H
#define MACHXO2_EXTRA_DATA_H

#include "nextpnr.h"

NEXTPNR_NAMESPACE_BEGIN

namespace machxo2 {

NPNR_PACKED_STRUCT(struct PackageSupportedPOD {
    RelPtr<char> name;
    RelPtr<char> short_name;
});

NPNR_PACKED_STRUCT(struct SuffixeSupportedPOD { RelPtr<char> suffix; });

NPNR_PACKED_STRUCT(struct SpeedSupportedPOD {
    int16_t speed;
    int16_t index;
});

NPNR_PACKED_STRUCT(struct VariantInfoPOD {
    RelPtr<char> name;
    RelSlice<PackageSupportedPOD> packages;
    RelSlice<SpeedSupportedPOD> speeds;
    RelSlice<SuffixeSupportedPOD> suffixes;
});

NPNR_PACKED_STRUCT(struct MachXO2ChipExtraDataPOD {
    RelSlice<VariantInfoPOD> variants;
    RelSlice<int32_t> spines;
});

NPNR_PACKED_STRUCT(struct TileNamePOD {
    int32_t name;
    int32_t type;
});

NPNR_PACKED_STRUCT(struct MachXO2TileExtraDataPOD { RelSlice<TileNamePOD> tiles; });

inline bool is_lutperm_pip(uint32_t flags) { return flags & 0x4000; }
inline uint8_t lutperm_lut(uint32_t flags) { return (flags >> 4) & 0x7; }
inline uint8_t lutperm_out(uint32_t flags) { return (flags >> 2) & 0x3; }
inline uint8_t lutperm_in(uint32_t flags) { return flags & 0x3; }

static constexpr uint32_t PIP_FLAG_FIXED = 0x10000;
inline bool is_fixed_pip(uint32_t flags) { return flags & PIP_FLAG_FIXED; }

} // namespace machxo2

NEXTPNR_NAMESPACE_END

#endif
