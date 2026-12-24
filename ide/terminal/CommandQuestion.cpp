#include "CommandQuestion.h"

#include "Unicode.h"

#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <utility>

namespace codetools
{
    namespace
    {
        std::u32string decode(const std::string& character)
        {
            const std::wstring wide = newui::utf8ToWide(character);
            if (wide.size() == 2)
            {
                return {static_cast<char32_t>(0x10000u + ((wide[0] - 0xD800u) << 10) + (wide[1] - 0xDC00u))};
            }
            return wide.empty() ? std::u32string() : std::u32string{static_cast<char32_t>(wide[0])};
        }
    }

    TerminalPainter CommandQuestion::painterWithFont()
    {
        TerminalPainter painter;
        painter.setFont("", kFontPixels);
        return painter;
    }

    void CommandQuestion::setQuestion(std::string command, std::vector<std::string> notes)
    {
        command_ = std::move(command);
        notes_ = std::move(notes);
        redraw();
    }

    std::vector<std::string> CommandQuestion::wrapped(const std::string& text, float width, bool words) const
    {
        const float room = (width - 2.0f * kPadding) / painter_.cell().width;
        const std::size_t columns = room < 2.0f ? 2 : static_cast<std::size_t>(room);
        std::vector<std::string> rows(1);
        std::size_t used = 0;
        for (std::size_t at = 0; at < text.size();)
        {
            std::size_t end = at + 1;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u)
            {
                ++end;
            }
            const std::string character = text.substr(at, end - at);
            const std::u32string decoded = decode(character);
            const std::size_t takes = decoded.empty() ? 1 : characterWidth(decoded[0]);
            at = end;
            if (used + takes > columns)
            {
                std::string rest;
                const std::size_t space = words ? rows.back().rfind(' ') : std::string::npos;
                if (space != std::string::npos)
                {
                    rest = rows.back().substr(space + 1);
                    rows.back().erase(space);
                }
                used = rest.size();
                rows.push_back(std::move(rest));
            }
            rows.back() += character;
            used += takes;
        }
        return rows;
    }

    std::size_t CommandQuestion::commandRows(float width) const
    {
        return wrapped(command_, width, false).size();
    }

    float CommandQuestion::heightFor(float width) const
    {
        std::size_t rows = commandRows(width);
        for (const std::string& note : notes_)
        {
            rows += wrapped(note, width, true).size();
        }
        return static_cast<float>(rows) * painter_.cell().height + 3.0f * kPadding;
    }

    void CommandQuestion::paint(BLContext& ctx)
    {
        newui::SubView::paint(ctx);
        const newui::Size size = bounds().size();
        const std::uint32_t color = newui::UIColorManager::colorFor(newui::UIColorRole::HighlightText).toBLRgba32().value & 0xFFFFFFu;
        float y = kPadding;
        const auto draw = [&](const std::string& text, bool words) {
            for (const std::string& row : wrapped(text, size.width, words))
            {
                painter_.paintMessage(ctx, row, newui::Point(kPadding, y), color);
                y += painter_.cell().height;
            }
        };
        draw(command_, false);
        y += kPadding;
        for (const std::string& note : notes_)
        {
            draw(note, true);
        }
    }

    void CommandQuestion::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const auto add = [&](const char* kind, const std::string& text) {
            newui::AutomationItem item;
            item.kind = kind;
            item.text = text;
            item.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, bounds().size().height);
            out.push_back(std::move(item));
        };
        add("command", command_);
        for (const std::string& note : notes_)
        {
            add("note", note);
        }
    }
}
