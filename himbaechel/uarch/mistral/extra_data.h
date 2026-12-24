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

#ifndef MISTRAL_EXTRA_DATA_H
#define MISTRAL_EXTRA_DATA_H

#include "nextpnr.h"

NEXTPNR_NAMESPACE_BEGIN

namespace mistral {

// Flags of tile wires
enum MistralWireFlags
{
    WIRE_ROUTING_NODE = 1,
};

NPNR_PACKED_STRUCT(struct MistralNodeRefPOD {
    int16_t x, y;
    int32_t wire; // -1 if not connected
});

NPNR_PACKED_STRUCT(struct MistralGpioDataPOD {
    int16_t x, y, bi;
    int16_t dqs_x, dqs_y, dqs_bi;
    MistralNodeRefPOD oein[2];
});

NPNR_PACKED_STRUCT(struct MistralChipExtraDataPOD {
    RelSlice<int32_t> bank_names;
    RelSlice<MistralGpioDataPOD> gpios;
});

} // namespace mistral

NEXTPNR_NAMESPACE_END

#endif
