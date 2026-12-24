#pragma once

#include "TerminalPainter.h"

#include <newui/subview.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    // The command the user is being asked about, whole: wrapped, never cut off, with what to know about it below.
    // Base: newui::SubView. Owner: the question bar's mcpRequestCommand row (addChild).
    class CommandQuestion : public newui::SubView
    {
    public:
        // command: as shownCommand() has it.
        void setQuestion(std::string command, std::vector<std::string> notes);
        // How many rows the command takes at this width, and the height of all of it.
        std::size_t commandRows(float width) const;
        float heightFor(float width) const;

        void paint(BLContext& ctx) override;
        // Kind "command", the text of all its rows, and one "note" for each.
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    private:
        static constexpr float kPadding = 6.0f;
        static constexpr float kFontPixels = 14.0f;

        // Notes break between words, a command wherever the row is full.
        std::vector<std::string> wrapped(const std::string& text, float width, bool words) const;

        TerminalPainter painter_ = painterWithFont();
        static TerminalPainter painterWithFont();
        std::string command_;
        std::vector<std::string> notes_;
    };
}
