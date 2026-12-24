#include "TerminalPainter.h"

#include <newui/fontmanager.h>

#include <cmath>
#include <stdexcept>

namespace codetools
{
    namespace
    {
        BLRgba32 opaque(std::uint32_t rgb)
        {
            return BLRgba32(0xFF000000u | rgb);
        }
    }

    void TerminalPainter::setFont(const std::string& family, float pixels)
    {
        newui::Font font = newui::FontManager::monospaceFont(pixels);
        if (!family.empty() && newui::FontManager::isAvailable(family))
        {
            font = newui::Font(family, pixels);
        }
        if (font.blFont() == nullptr)
        {
            throw std::runtime_error("TerminalPainter::setFont: no monospace font can be loaded");
        }
        for (int i = 0; i < 4; ++i)
        {
            fonts_[i] = font;
            fonts_[i].setBold((i & 1) != 0);
            fonts_[i].setItalic((i & 2) != 0);
            if (fonts_[i].blFont() == nullptr)   // the family has no such face
            {
                fonts_[i] = font;
            }
        }
        const newui::TextMetrics metrics = font.measureText("M");
        cell_ = newui::Size(metrics.width, font.lineHeight());
        ascent_ = std::round(font.blFont()->metrics().ascent);
    }

    const newui::Font& TerminalPainter::fontFor(std::uint16_t flags) const
    {
        return fonts_[((flags & TerminalStyle::Bold) != 0 ? 1 : 0) + ((flags & TerminalStyle::Italic) != 0 ? 2 : 0)];
    }

    void TerminalPainter::paintText(BLContext& ctx, const newui::Font& font, const std::string& text, double x, double y, std::uint32_t color) const
    {
        ctx.set_fill_style(opaque(color));
        ctx.fill_utf8_text(newui::pixelSnappedText(ctx, BLPoint(x, y + ascent_)), *font.blFont(), text.c_str());
    }

    void TerminalPainter::paintMessage(BLContext& ctx, const std::string& text, const newui::Point& at, std::uint32_t color) const
    {
        paintText(ctx, fonts_[0], text, at.x, at.y, color);
    }

    void TerminalPainter::paintLine(BLContext& ctx, const TerminalGrid& grid, const TerminalLine& line, const newui::Point& at,
                                    const TerminalPalette& palette) const
    {
        const std::vector<TerminalCell>& cells = line.cells;
        const auto edge = [&](std::size_t column) { return std::round(at.x + static_cast<double>(column) * cell_.width); };
        for (std::size_t from = 0; from < cells.size();)
        {
            const TerminalStyle& style = cells[from].style;
            std::size_t to = from + 1;
            while (to < cells.size() && cells[to].style == style)
            {
                ++to;
            }
            const TerminalPalette::Colors colors = palette.resolve(style);
            const BLRect box(edge(from), at.y, edge(to) - edge(from), cell_.height);
            if (colors.background != palette.background)
            {
                ctx.set_fill_style(opaque(colors.background));
                ctx.fill_rect(box);
            }
            // ASCII is drawn a run at a time: it advances by the cell. Anything else gets its own cell's place, since its
            // glyph may be of another width.
            const newui::Font& font = fontFor(style.flags);
            std::string run;
            std::size_t runStart = from;
            const auto flush = [&]() {
                if (run.find_first_not_of(' ') != std::string::npos)
                {
                    paintText(ctx, font, run, at.x + static_cast<double>(runStart) * cell_.width, at.y, colors.foreground);
                }
                run.clear();
            };
            for (std::size_t c = from; c < to; ++c)
            {
                if (cells[c].character < 0x80)
                {
                    if (run.empty())
                    {
                        runStart = c;
                    }
                    run += cells[c].width == TerminalCell::Width::Trail ? ' ' : static_cast<char>(cells[c].character);
                    continue;
                }
                flush();
                paintText(ctx, font, grid.cellText(cells[c]), at.x + static_cast<double>(c) * cell_.width, at.y, colors.foreground);
            }
            flush();

            ctx.set_fill_style(opaque(colors.foreground));
            const auto rule = [&](double y) { ctx.fill_rect(BLRect(box.x, at.y + y, box.w, 1.0)); };
            if ((style.flags & (TerminalStyle::Underline | TerminalStyle::DoubleUnderline)) != 0)
            {
                rule(ascent_ + 1.0);
            }
            if ((style.flags & TerminalStyle::DoubleUnderline) != 0)
            {
                rule(cell_.height - 1.0);
            }
            if ((style.flags & TerminalStyle::Strike) != 0)
            {
                rule(std::round(ascent_ * 0.65));
            }
            if ((style.flags & TerminalStyle::Overline) != 0)
            {
                rule(0.0);
            }
            from = to;
        }
    }

    void TerminalPainter::paintSelection(BLContext& ctx, const newui::Point& at, std::size_t from, std::size_t to, std::uint32_t color,
                                         std::uint32_t alpha) const
    {
        const double left = std::round(at.x + static_cast<double>(from) * cell_.width);
        const double right = std::round(at.x + static_cast<double>(to) * cell_.width);
        ctx.set_fill_style(BLRgba32((alpha << 24) | (color & 0xFFFFFF)));
        ctx.fill_rect(BLRect(left, at.y, right - left, cell_.height));
    }

    void TerminalPainter::paintUnderline(BLContext& ctx, const newui::Point& at, std::size_t from, std::size_t to, std::uint32_t color) const
    {
        const double left = std::round(at.x + static_cast<double>(from) * cell_.width);
        const double right = std::round(at.x + static_cast<double>(to) * cell_.width);
        ctx.set_fill_style(BLRgba32(0xFF000000u | color));
        ctx.fill_rect(BLRect(left, std::round(at.y + cell_.height) - 1.0, right - left, 1.0));
    }

    void TerminalPainter::paintCursor(BLContext& ctx, const TerminalGrid& grid, const TerminalCell& cell, const newui::Point& at,
                                      const TerminalPalette& palette, bool focused) const
    {
        const double left = std::round(at.x);
        const double width = std::round(cell_.width * (cell.width == TerminalCell::Width::Wide ? 2.0f : 1.0f));
        ctx.set_fill_style(opaque(palette.foreground));
        if (!focused)
        {
            ctx.set_stroke_style(opaque(palette.foreground));
            ctx.set_stroke_width(1.0);
            ctx.stroke_rect(BLRect(left + 0.5, at.y + 0.5, width - 1.0, cell_.height - 1.0));
            return;
        }
        switch (grid.modes().cursorShape)
        {
        case TerminalModes::CursorShape::Bar:
            ctx.fill_rect(BLRect(left, at.y, 2.0, cell_.height));
            break;
        case TerminalModes::CursorShape::Underline:
            ctx.fill_rect(BLRect(left, at.y + cell_.height - 2.0, width, 2.0));
            break;
        case TerminalModes::CursorShape::Block:
            ctx.fill_rect(BLRect(left, at.y, width, cell_.height));
            paintText(ctx, fontFor(cell.style.flags), grid.cellText(cell), at.x, at.y, palette.background);
            break;
        }
    }
}
