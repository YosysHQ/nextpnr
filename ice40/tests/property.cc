/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2026  nextpnr contributors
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

#include "property.h"
#include <cstdint>
#include <limits>
#include <string>
#include "gtest/gtest.h"

USING_NEXTPNR_NAMESPACE

// Property(intval, width) with a width above 64, such as the Property(0, 256) of the iCE40 bitstream writer: the bits
// above bit 63 must not be computed with a shift by 64 or more, which is undefined behaviour. These tests are meant to
// be run with -fsanitize=undefined as well. Property::str holds the bits from the least significant one up.
constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
constexpr int64_t kMin = std::numeric_limits<int64_t>::min();

TEST(PropertyTest, zero_wider_than_64_bits_is_all_zeros)
{
    Property p(0, 256);
    EXPECT_FALSE(p.is_string);
    EXPECT_EQ(p.str, std::string(256, '0'));
    EXPECT_EQ(p.as_int64(), 0);
    EXPECT_FALSE(p.as_bool());
}

TEST(PropertyTest, bits_above_bit_63_of_a_non_negative_value_are_zeros)
{
    EXPECT_EQ(Property(1, 128).str, "1" + std::string(127, '0'));
    EXPECT_EQ(Property(kMax, 65).str, std::string(63, '1') + "00");
}

TEST(PropertyTest, bits_above_bit_63_of_a_negative_value_are_ones)
{
    EXPECT_EQ(Property(-1, 128).str, std::string(128, '1'));
    EXPECT_EQ(Property(-2, 130).str, "0" + std::string(129, '1'));
    EXPECT_EQ(Property(kMin, 66).str, std::string(63, '0') + "111");
}

TEST(PropertyTest, widths_up_to_64_bits_keep_the_low_bits_of_the_value)
{
    EXPECT_EQ(Property(5, 4).str, "1010");
    EXPECT_EQ(Property(-1, 8).str, std::string(8, '1'));
    EXPECT_EQ(Property(kMin, 64).str, std::string(63, '0') + "1");
    EXPECT_EQ(Property(kMax, 64).str, std::string(63, '1') + "0");
}
