// The colours a terminal's cells are drawn in. Std only.
#pragma once

#include "TerminalGrid.h"

#include <array>
#include <cstdint>

namespace codetools
{
    struct TerminalPalette
    {
        std::array<std::uint32_t, 16> colors{};   // 0xRRGGBB: the eight ANSI colours, then the bright ones
        std::uint32_t foreground = 0;
        std::uint32_t background = 0;

        // The sixteen colours that read well on a dark or a light background.
        static TerminalPalette forTheme(bool dark, std::uint32_t foreground, std::uint32_t background);

        struct Colors
        {
            std::uint32_t foreground = 0;
            std::uint32_t background = 0;
        };
        // With inverse, faint and hidden applied.
        Colors resolve(const TerminalStyle& style) const;
        // Of the 256: these sixteen, xterm's 6x6x6 cube, then its greys.
        std::uint32_t indexed(std::uint8_t index) const;
    };
}
