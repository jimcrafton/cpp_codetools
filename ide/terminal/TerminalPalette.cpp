#include "TerminalPalette.h"

#include <utility>

namespace codetools
{
    namespace
    {
        // VS Code's terminal colours: plain ANSI ones (its yellow, its bright green) can't be read on white.
        constexpr std::array<std::uint32_t, 16> kDark = {
            0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
            0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xE5E5E5};
        constexpr std::array<std::uint32_t, 16> kLight = {
            0x000000, 0xCD3131, 0x107C10, 0x949800, 0x0451A5, 0xBC05BC, 0x0598BC, 0x555555,
            0x666666, 0xCD3131, 0x14CE14, 0xB5BA00, 0x0451A5, 0xBC05BC, 0x0598BC, 0xA5A5A5};

        std::uint32_t mix(std::uint32_t a, std::uint32_t b)
        {
            return ((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1);
        }
    }

    TerminalPalette TerminalPalette::forTheme(bool dark, std::uint32_t foreground, std::uint32_t background)
    {
        return {dark ? kDark : kLight, foreground, background};
    }

    std::uint32_t TerminalPalette::indexed(std::uint8_t index) const
    {
        if (index < 16)
        {
            return colors[index];
        }
        if (index >= 232)
        {
            return (8u + 10u * (index - 232u)) * 0x010101u;
        }
        const auto level = [](unsigned step) { return step == 0 ? 0u : 55u + 40u * step; };
        const unsigned cube = index - 16u;
        return level(cube / 36) << 16 | level(cube / 6 % 6) << 8 | level(cube % 6);
    }

    TerminalPalette::Colors TerminalPalette::resolve(const TerminalStyle& style) const
    {
        const auto rgb = [this](const TerminalColor& color, std::uint32_t standard) {
            switch (color.kind)
            {
            case TerminalColor::Kind::Indexed:
                return indexed(color.red);
            case TerminalColor::Kind::Rgb:
                return static_cast<std::uint32_t>(color.red) << 16 | static_cast<std::uint32_t>(color.green) << 8 | color.blue;
            default:
                return standard;
            }
        };
        Colors out{rgb(style.foreground, foreground), rgb(style.background, background)};
        if ((style.flags & TerminalStyle::Inverse) != 0)
        {
            std::swap(out.foreground, out.background);
        }
        if ((style.flags & TerminalStyle::Faint) != 0)
        {
            out.foreground = mix(out.foreground, out.background);
        }
        if ((style.flags & TerminalStyle::Hidden) != 0)
        {
            out.foreground = out.background;
        }
        return out;
    }
}
