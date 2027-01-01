#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "OledFramebuffer.hpp"

namespace arranger::display {

namespace detail {

static constexpr uint8_t kLargeFontHeight = 14u;
static constexpr uint8_t kLargeFontMaxWidth = 10u;

struct Glyph14 {
    uint8_t width = 0u;
    std::array<uint16_t, kLargeFontMaxWidth> cols{};
};

constexpr Glyph14 make_glyph14(const char* const (&rows)[kLargeFontHeight]) noexcept {
    Glyph14 g{};
    std::size_t w = 0u;
    while (rows[0][w] != '\0' && w < kLargeFontMaxWidth) {
        ++w;
    }
    g.width = static_cast<uint8_t>(w);
    for (std::size_t r = 0u; r < kLargeFontHeight; ++r) {
        for (std::size_t c = 0u; c < w && rows[r][c] != '\0'; ++c) {
            if (rows[r][c] == '#') {
                g.cols[c] = static_cast<uint16_t>(g.cols[c] | static_cast<uint16_t>(1u << r));
            }
        }
    }
    return g;
}

} // namespace detail

/**
 * @brief Native high-resolution 14 px tall OLED bitmap font for chords and BPM.
 *
 * Designed specifically for crisp 1:1 pixel rendering on the 128x64 SSD1309 without
 * blocky 2x scaling artifacts:
 * - Tabular 9x12 digits ('0'-'9') so BPM values never shift horizontally.
 * - Proportional 12 px caps ('A'-'G'), 8 px lowercase ('a','d','m','s','u'),
 *   ascenders ('b'), and true descenders ('g','j') within a 14 px line height.
 * - Musical symbols ('#', '/', '-', ':', '.', ' ').
 *
 * All glyph bitmaps are compiled at build time into Flash RODATA (zero RAM/heap).
 */
class BitmapFontLarge14 {
public:
    static constexpr uint8_t kLineHeight = detail::kLargeFontHeight;
    static constexpr uint8_t kMaxGlyphWidth = detail::kLargeFontMaxWidth;
    static constexpr uint8_t kSpacing = 2u;

    using Glyph = detail::Glyph14;

    static constexpr const Glyph& glyph(char c) noexcept {
        switch (c) {
            case '0': return kDigit0;
            case '1': return kDigit1;
            case '2': return kDigit2;
            case '3': return kDigit3;
            case '4': return kDigit4;
            case '5': return kDigit5;
            case '6': return kDigit6;
            case '7': return kDigit7;
            case '8': return kDigit8;
            case '9': return kDigit9;
            case 'A': return kUpperA;
            case 'B': return kUpperB;
            case 'C': return kUpperC;
            case 'D': return kUpperD;
            case 'E': return kUpperE;
            case 'F': return kUpperF;
            case 'G': return kUpperG;
            case 'a': return kLowerA;
            case 'b': return kLowerB;
            case 'd': return kLowerD;
            case 'g': return kLowerG;
            case 'i': return kLowerI;
            case 'j': return kLowerJ;
            case 'm': return kLowerM;
            case 's': return kLowerS;
            case 'u': return kLowerU;
            case '#': return kSymSharp;
            case '/': return kSymSlash;
            case '-': return kSymDash;
            case ':': return kSymColon;
            case '.': return kSymDot;
            case ' ':
            default:  return kSymSpace;
        }
    }

    static uint8_t draw_char(
        OledFramebuffer& fb,
        uint8_t x,
        uint8_t y,
        char c,
        bool on = true,
        uint8_t clip_right_x = OledFramebuffer::kWidth) noexcept {
        const Glyph& g = glyph(c);
        for (uint8_t cx = 0u; cx < g.width; ++cx) {
            const uint16_t px = static_cast<uint16_t>(x) + static_cast<uint16_t>(cx);
            if (px >= clip_right_x || px >= OledFramebuffer::kWidth) {
                break;
            }
            const uint16_t col = g.cols[cx];
            for (uint8_t cy = 0u; cy < kLineHeight; ++cy) {
                if ((col & static_cast<uint16_t>(1u << cy)) != 0u) {
                    const uint16_t py = static_cast<uint16_t>(y) + static_cast<uint16_t>(cy);
                    if (py < OledFramebuffer::kHeight) {
                        fb.set_pixel(static_cast<uint8_t>(px), static_cast<uint8_t>(py), on);
                    }
                }
            }
        }
        return g.width;
    }

    static uint8_t draw_text(
        OledFramebuffer& fb,
        uint8_t x,
        uint8_t y,
        const char* text,
        bool on = true,
        std::size_t max_chars = 12u,
        uint8_t clip_right_x = OledFramebuffer::kWidth) noexcept {
        if (text == nullptr) {
            return x;
        }
        uint16_t cur_x = x;
        std::size_t drawn = 0u;
        while (*text != '\0' && drawn < max_chars &&
               cur_x < clip_right_x && cur_x < OledFramebuffer::kWidth) {
            const uint8_t w = draw_char(fb, static_cast<uint8_t>(cur_x), y, *text, on, clip_right_x);
            cur_x = static_cast<uint16_t>(cur_x + w + kSpacing);
            ++text;
            ++drawn;
        }
        return (cur_x < OledFramebuffer::kWidth) ? static_cast<uint8_t>(cur_x) : OledFramebuffer::kWidth;
    }

    static uint8_t measure_width(const char* text, std::size_t max_chars = 12u) noexcept {
        if (text == nullptr || text[0] == '\0') {
            return 0u;
        }
        uint16_t width = 0u;
        std::size_t n = 0u;
        while (text[n] != '\0' && n < max_chars) {
            if (n > 0u) {
                width = static_cast<uint16_t>(width + kSpacing);
            }
            width = static_cast<uint16_t>(width + glyph(text[n]).width);
            ++n;
        }
        return (width > 255u) ? 255u : static_cast<uint8_t>(width);
    }

private:
    // -------------------------------------------------------------------------
    // Tabular 9x12 digits (baseline at row 11, crisp 2 px strokes & rounded corners)
    // -------------------------------------------------------------------------
    static constexpr Glyph kDigit0 = detail::make_glyph14({
        "..#####..",
        ".#######.",
        "##.....##",
        "##....###",
        "##...####",
        "##..##.##",
        "##.##..##",
        "####...##",
        "###....##",
        "##.....##",
        ".#######.",
        "..#####..",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit1 = detail::make_glyph14({
        "....###..",
        "...####..",
        "..#####..",
        ".###.##..",
        "....###..",
        "....###..",
        "....###..",
        "....###..",
        "....###..",
        "....###..",
        ".#######.",
        ".#######.",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit2 = detail::make_glyph14({
        ".#######.",
        "#########",
        "##.....##",
        ".......##",
        "......##.",
        "....###..",
        "..###....",
        ".##......",
        "##.......",
        "##.......",
        "#########",
        "#########",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit3 = detail::make_glyph14({
        ".#######.",
        "#########",
        "##.....##",
        ".......##",
        "......##.",
        "...####..",
        "...####..",
        "......##.",
        ".......##",
        "##.....##",
        "#########",
        ".#######.",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit4 = detail::make_glyph14({
        ".....###.",
        "....####.",
        "...##.##.",
        "..##..##.",
        ".##...##.",
        "##....##.",
        "#########",
        "#########",
        "......##.",
        "......##.",
        "......##.",
        "......##.",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit5 = detail::make_glyph14({
        "#########",
        "#########",
        "##.......",
        "##.......",
        "########.",
        "#########",
        ".......##",
        ".......##",
        ".......##",
        "##.....##",
        "#########",
        ".#######.",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit6 = detail::make_glyph14({
        "..######.",
        ".#######.",
        "##.......",
        "##.......",
        "########.",
        "#########",
        "##.....##",
        "##.....##",
        "##.....##",
        "##.....##",
        ".#######.",
        "..#####..",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit7 = detail::make_glyph14({
        "#########",
        "#########",
        ".......##",
        "......##.",
        ".....##..",
        "....##...",
        "...##....",
        "...##....",
        "..##.....",
        "..##.....",
        "..##.....",
        "..##.....",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit8 = detail::make_glyph14({
        "..#####..",
        ".#######.",
        "##.....##",
        "##.....##",
        ".#######.",
        "..#####..",
        ".#######.",
        "##.....##",
        "##.....##",
        "##.....##",
        ".#######.",
        "..#####..",
        ".........",
        "........."
    });

    static constexpr Glyph kDigit9 = detail::make_glyph14({
        "..#####..",
        ".#######.",
        "##.....##",
        "##.....##",
        "##.....##",
        ".########",
        "..#######",
        ".......##",
        ".......##",
        "##.....##",
        ".#######.",
        "..#####..",
        ".........",
        "........."
    });

    // -------------------------------------------------------------------------
    // Chord root uppercase letters A..G (9x12, baseline at row 11)
    // -------------------------------------------------------------------------
    static constexpr Glyph kUpperA = detail::make_glyph14({
        "...###...",
        "..#####..",
        ".##...##.",
        "##.....##",
        "##.....##",
        "##.....##",
        "#########",
        "#########",
        "##.....##",
        "##.....##",
        "##.....##",
        "##.....##",
        ".........",
        "........."
    });

    static constexpr Glyph kUpperB = detail::make_glyph14({
        "#######..",
        "########.",
        "##.....##",
        "##.....##",
        "##....##.",
        "#######..",
        "########.",
        "##.....##",
        "##.....##",
        "##.....##",
        "########.",
        "#######..",
        ".........",
        "........."
    });

    static constexpr Glyph kUpperC = detail::make_glyph14({
        "..######.",
        ".########",
        "##.....##",
        "##.......",
        "##.......",
        "##.......",
        "##.......",
        "##.......",
        "##.......",
        "##.....##",
        ".########",
        "..######.",
        ".........",
        "........."
    });

    static constexpr Glyph kUpperD = detail::make_glyph14({
        "######...",
        "#######..",
        "##....##.",
        "##.....##",
        "##.....##",
        "##.....##",
        "##.....##",
        "##.....##",
        "##.....##",
        "##....##.",
        "#######..",
        "######...",
        ".........",
        "........."
    });

    static constexpr Glyph kUpperE = detail::make_glyph14({
        "########.",
        "########.",
        "##.......",
        "##.......",
        "##.......",
        "#######..",
        "#######..",
        "##.......",
        "##.......",
        "##.......",
        "########.",
        "########.",
        ".........",
        "........."
    });

    static constexpr Glyph kUpperF = detail::make_glyph14({
        "########.",
        "########.",
        "##.......",
        "##.......",
        "##.......",
        "#######..",
        "#######..",
        "##.......",
        "##.......",
        "##.......",
        "##.......",
        "##.......",
        ".........",
        "........."
    });

    static constexpr Glyph kUpperG = detail::make_glyph14({
        "..######.",
        ".########",
        "##.....##",
        "##.......",
        "##.......",
        "##...####",
        "##...####",
        "##.....##",
        "##.....##",
        "##.....##",
        ".########",
        "..######.",
        ".........",
        "........."
    });

    // -------------------------------------------------------------------------
    // Chord quality lowercase letters (x-height rows 4..11, descenders 12..13)
    // -------------------------------------------------------------------------
    static constexpr Glyph kLowerA = detail::make_glyph14({
        "........",
        "........",
        "........",
        "........",
        ".######.",
        "#######.",
        "......##",
        ".#######",
        "##....##",
        "##....##",
        "########",
        ".#####.#",
        "........",
        "........"
    });

    static constexpr Glyph kLowerB = detail::make_glyph14({
        "##......",
        "##......",
        "##......",
        "##......",
        "#######.",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        "#######.",
        "........",
        "........"
    });

    static constexpr Glyph kLowerD = detail::make_glyph14({
        "......##",
        "......##",
        "......##",
        "......##",
        ".#######",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".#######",
        "........",
        "........"
    });

    static constexpr Glyph kLowerG = detail::make_glyph14({
        "........",
        "........",
        "........",
        "........",
        ".#######",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".#######",
        "......##",
        "#######.",
        ".#####.."
    });

    static constexpr Glyph kLowerI = detail::make_glyph14({
        "....",
        ".##.",
        ".##.",
        "....",
        "###.",
        ".##.",
        ".##.",
        ".##.",
        ".##.",
        ".##.",
        ".##.",
        "####",
        "....",
        "...."
    });

    static constexpr Glyph kLowerJ = detail::make_glyph14({
        ".....",
        "...##",
        "...##",
        ".....",
        "..###",
        "...##",
        "...##",
        "...##",
        "...##",
        "...##",
        "...##",
        "...##",
        "####.",
        "###.."
    });

    static constexpr Glyph kLowerM = detail::make_glyph14({
        "..........",
        "..........",
        "..........",
        "..........",
        "####.####.",
        "##########",
        "##..##..##",
        "##..##..##",
        "##..##..##",
        "##..##..##",
        "##..##..##",
        "##..##..##",
        "..........",
        ".........."
    });

    static constexpr Glyph kLowerS = detail::make_glyph14({
        ".......",
        ".......",
        ".......",
        ".......",
        ".#####.",
        "#######",
        "##.....",
        ".#####.",
        "..#####",
        ".....##",
        "#######",
        ".#####.",
        ".......",
        "......."
    });

    static constexpr Glyph kLowerU = detail::make_glyph14({
        "........",
        "........",
        "........",
        "........",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".#####.#",
        "........",
        "........"
    });

    // -------------------------------------------------------------------------
    // Musical & punctuation symbols
    // -------------------------------------------------------------------------
    static constexpr Glyph kSymSharp = detail::make_glyph14({
        ".........",
        "..##..##.",
        "..##..##.",
        "#########",
        "#########",
        "..##..##.",
        "..##..##.",
        "#########",
        "#########",
        "..##..##.",
        "..##..##.",
        ".........",
        ".........",
        "........."
    });

    static constexpr Glyph kSymSlash = detail::make_glyph14({
        ".....##",
        ".....##",
        "....##.",
        "....##.",
        "...##..",
        "...##..",
        "..##...",
        "..##...",
        ".##....",
        ".##....",
        "##.....",
        "##.....",
        ".......",
        "......."
    });

    static constexpr Glyph kSymDash = detail::make_glyph14({
        ".......",
        ".......",
        ".......",
        ".......",
        ".......",
        "#######",
        "#######",
        ".......",
        ".......",
        ".......",
        ".......",
        ".......",
        ".......",
        "......."
    });

    static constexpr Glyph kSymColon = detail::make_glyph14({
        "...",
        "...",
        "...",
        "##.",
        "##.",
        "...",
        "...",
        "...",
        "##.",
        "##.",
        "...",
        "...",
        "...",
        "..."
    });

    static constexpr Glyph kSymDot = detail::make_glyph14({
        "...",
        "...",
        "...",
        "...",
        "...",
        "...",
        "...",
        "...",
        "...",
        "...",
        "##.",
        "##.",
        "...",
        "..."
    });

    static constexpr Glyph kSymSpace = detail::make_glyph14({
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "....",
        "...."
    });
};

} // namespace arranger::display
