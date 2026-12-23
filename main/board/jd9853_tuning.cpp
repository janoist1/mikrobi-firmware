/*
 * SPDX-FileCopyrightText: 2022-2023 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Modified for Mikrobi in 2026: only the controller-specific entries of the default table of
 * esp_lcd_jd9853.c are left, as C++ data. The standard commands, the window and the delays are
 * gone, because components/board/panel.cpp sends its own. License text: LICENSE-Apache-2.0.txt.
 */

// The voltages, line timing and gamma belong to another glass with 172 x 320 pixels. They are NOT
// confirmed for the glass of this board. The owner decides before the first flash.

#include "board/jd9853_tuning.hpp"

namespace mikrobi::board {
namespace {
constexpr std::uint8_t unlock[]{0x98, 0x53};
constexpr std::uint8_t page_0[]{0x00};
constexpr std::uint8_t page_1[]{0x01};
constexpr std::uint8_t page_2[]{0x02};

constexpr std::uint8_t p0_b2[]{0x23};
constexpr std::uint8_t p0_b7[]{0x00, 0x47, 0x00, 0x6f};
constexpr std::uint8_t p0_bb[]{0x1c, 0x1a, 0x55, 0x73, 0x63, 0xf0};
constexpr std::uint8_t p0_c0[]{0x44, 0xa4};
constexpr std::uint8_t p0_c1[]{0x16};
constexpr std::uint8_t p0_c3[]{0x7d, 0x07, 0x14, 0x06, 0xcf, 0x71, 0x72, 0x77};
constexpr std::uint8_t p0_c4[]{0x00, 0x00, 0xa0, 0x79, 0x0b, 0x0a,
                               0x16, 0x79, 0x0b, 0x0a, 0x16, 0x82};
constexpr std::uint8_t p0_c8[]{0x3f, 0x32, 0x29, 0x29, 0x27, 0x2b, 0x27, 0x28, 0x28, 0x26, 0x25,
                               0x17, 0x12, 0x0d, 0x04, 0x00, 0x3f, 0x32, 0x29, 0x29, 0x27, 0x2b,
                               0x27, 0x28, 0x28, 0x26, 0x25, 0x17, 0x12, 0x0d, 0x04, 0x00};
constexpr std::uint8_t p0_d0[]{0x04, 0x06, 0x6b, 0x0f, 0x00};
constexpr std::uint8_t p0_d7[]{0x00, 0x30};
constexpr std::uint8_t p0_e6[]{0x14};

constexpr std::uint8_t p1_b7[]{0x03, 0x13, 0xef, 0x35, 0x35};
constexpr std::uint8_t p1_c1[]{0x14, 0x15, 0xc0};
constexpr std::uint8_t p1_c2[]{0x06, 0x3a};
constexpr std::uint8_t p1_c4[]{0x72, 0x12};
constexpr std::uint8_t p1_be[]{0x00};

constexpr std::uint8_t p2_e5_first[]{0x00, 0x02, 0x00};
constexpr std::uint8_t p2_e5_second[]{0x01, 0x02, 0x00};

template <std::size_t Count>
constexpr TuningCommand entry(std::uint8_t code, const std::uint8_t (&data)[Count]) {
    return {code, static_cast<std::uint8_t>(Count), data};
}

// In the order of the source, repetitions included.
constexpr TuningCommand commands[]{
    entry(0xdf, unlock),      entry(0xdf, unlock),       entry(0xb2, p0_b2),  entry(0xb7, p0_b7),
    entry(0xbb, p0_bb),       entry(0xc0, p0_c0),        entry(0xc1, p0_c1),  entry(0xc3, p0_c3),
    entry(0xc4, p0_c4),       entry(0xc8, p0_c8),        entry(0xd0, p0_d0),  entry(0xd7, p0_d7),
    entry(0xe6, p0_e6),       entry(0xde, page_1),       entry(0xb7, p1_b7),  entry(0xc1, p1_c1),
    entry(0xc2, p1_c2),       entry(0xc4, p1_c4),        entry(0xbe, p1_be),  entry(0xde, page_2),
    entry(0xe5, p2_e5_first), entry(0xe5, p2_e5_second), entry(0xde, page_0), entry(0xde, page_2),
    entry(0xe5, p2_e5_first), entry(0xde, page_0),
};
} // namespace

const Tuning jd9853_tuning{commands, sizeof commands / sizeof commands[0]};

} // namespace mikrobi::board
