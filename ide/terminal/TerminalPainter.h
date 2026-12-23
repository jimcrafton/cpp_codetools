// Draws a terminal's lines with newui's font and Blend2D. All of the terminal's text drawing is here, and nothing else is:
// newui's text APIs are changing, and this is what follows them.
#pragma once

#include "TerminalPalette.h"

#include <newui/font.h>
#include <newui/geometry.h>

#include <blend2d/blend2d.h>

#include <cstddef>
#include <string>

namespace codetools
{
    class TerminalPainter
    {
    public:
        static constexpr std::uint32_t kSelectionAlpha = 90;   // of 255: the text reads through it

        void setFont(const std::string& family, float pixels);   // an empty or unknown family: the monospace font
        const newui::Size& cell() const { return cell_; }

        void paintLine(BLContext& ctx, const TerminalGrid& grid, const TerminalLine& line, const newui::Point& at,
                       const TerminalPalette& palette) const;
        // A wash over the selected columns of a line.
        void paintSelection(BLContext& ctx, const newui::Point& at, std::size_t from, std::size_t to, std::uint32_t color,
                            std::uint32_t alpha = kSelectionAlpha) const;
        // A line under those columns: a link.
        void paintUnderline(BLContext& ctx, const newui::Point& at, std::size_t from, std::size_t to, std::uint32_t color) const;
        // focused: a filled block, bar or underline; else an outline.
        void paintCursor(BLContext& ctx, const TerminalGrid& grid, const TerminalCell& cell, const newui::Point& at,
                         const TerminalPalette& palette, bool focused) const;
        void paintMessage(BLContext& ctx, const std::string& text, const newui::Point& at, std::uint32_t color) const;

    private:
        const newui::Font& fontFor(std::uint16_t flags) const;
        void paintText(BLContext& ctx, const newui::Font& font, const std::string& text, double x, double y, std::uint32_t color) const;

        newui::Font fonts_[4];   // regular, bold, italic, both
        newui::Size cell_{8.0f, 16.0f};
        double ascent_ = 12.0;
    };
}
