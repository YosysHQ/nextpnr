/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2026  Miodrag Milanovic <micko@yosyshq.com>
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

#include "mistral.h"

NEXTPNR_NAMESPACE_BEGIN

namespace mistral {

void MistralImpl::drawBel(std::vector<GraphicElement> &g, GraphicElement::style_t style, IdString bel_type, Loc loc)
{
    GraphicElement el;
    el.type = GraphicElement::TYPE_BOX;
    el.style = style;

    float alm_y2 = loc.y + 0.99 - (loc.z / 6) * 0.10;

    switch (bel_type.index) {
    case id_MISTRAL_COMB.index:
    case id_MISTRAL_MCOMB.index:
        el.x2 = loc.x + 0.70;
        el.x1 = el.x2 - (bel_type == id_MISTRAL_MCOMB ? 0.20 : 0.10);
        el.y2 = alm_y2 - (loc.z % 6) * 0.04;
        el.y1 = el.y2 - 0.035;
        g.push_back(el);
        break;
    case id_MISTRAL_FF.index:
    case id_MISTRAL_UNUSABLE_FF.index:
        el.x1 = loc.x + 0.80;
        el.x2 = el.x1 + 0.10;
        el.y2 = alm_y2 - (loc.z % 6 - 2) * 0.02;
        el.y1 = el.y2 - 0.015;
        g.push_back(el);
        break;
    case id_MISTRAL_M10K.index:
        el.x1 = loc.x + 0.20;
        el.x2 = loc.x + 0.80;
        el.y1 = loc.y + 0.05;
        el.y2 = loc.y + 0.95;
        g.push_back(el);
        break;
    case id_MISTRAL_IO.index:
        if (loc.x == 0 || loc.x == ctx->getGridDimX() - 1) {
            // Left and right
            el.x1 = loc.x + 0.20;
            el.x2 = loc.x + 0.80;
            el.y2 = loc.y + 1 - 0.05 - loc.z * 0.235;
            el.y1 = el.y2 - 0.195;
        } else {
            // Top and bottom side
            el.x1 = loc.x + 0.05 + loc.z * 0.235;
            el.x2 = el.x1 + 0.195;
            el.y1 = loc.y + 0.20;
            el.y2 = loc.y + 0.80;
        }
        g.push_back(el);
        break;
    case id_MISTRAL_CLKENA.index:
        el.x1 = loc.x + 0.125 + loc.z * 0.20;
        el.x2 = el.x1 + 0.15;
        el.y1 = loc.y + 0.35;
        el.y2 = loc.y + 0.65;
        g.push_back(el);
        break;
    case id_cyclonev_oscillator.index:
    case id_cyclonev_hps_interface_mpu_general_purpose.index:
        el.x1 = loc.x + 0.20;
        el.x2 = loc.x + 0.80;
        el.y1 = loc.y + 0.20;
        el.y2 = loc.y + 0.80;
        g.push_back(el);
        break;
    default:
        break;
    }
}

} // namespace mistral

NEXTPNR_NAMESPACE_END
