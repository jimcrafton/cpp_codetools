#include "TerminalKeys.h"

#include "Unicode.h"

namespace codetools
{
    std::string terminalKey(std::uint32_t key, std::uint32_t keyMask, const TerminalModes& modes)
    {
        const unsigned modifier = 1 + ((keyMask & newui::kmShift) != 0 ? 1 : 0) + ((keyMask & newui::kmAlt) != 0 ? 2 : 0) +
                                  ((keyMask & newui::kmCtrl) != 0 ? 4 : 0);
        const std::string modified = modifier > 1 ? ";" + std::to_string(modifier) : std::string();
        // ESC [ letter, or ESC [ 1 ; modifier letter; plain with ESC O in application mode (F1 to F4 always).
        const auto letter = [&](char c, bool application) {
            return modifier > 1 ? "\x1b[1" + modified + c : std::string(application ? "\x1bO" : "\x1b[") + c;
        };
        const auto number = [&](int n) { return "\x1b[" + std::to_string(n) + modified + "~"; };
        const bool application = modes.applicationCursorKeys;
        switch (key)
        {
        case newui::vkUpArrow: return letter('A', application);
        case newui::vkDownArrow: return letter('B', application);
        case newui::vkRightArrow: return letter('C', application);
        case newui::vkLeftArrow: return letter('D', application);
        case newui::vkHome: return letter('H', application);
        case newui::vkEnd: return letter('F', application);
        case newui::vkInsert: return number(2);
        case newui::vkDelete: return number(3);
        case newui::vkPgUp: return number(5);
        case newui::vkPgDown: return number(6);
        case newui::vkF1: return letter('P', true);
        case newui::vkF2: return letter('Q', true);
        case newui::vkF3: return letter('R', true);
        case newui::vkF4: return letter('S', true);
        case newui::vkF5: return number(15);
        case newui::vkF6: return number(17);
        case newui::vkF7: return number(18);
        case newui::vkF8: return number(19);
        case newui::vkF9: return number(20);
        case newui::vkF10: return number(21);
        case newui::vkF11: return number(23);
        case newui::vkF12: return number(24);
        default: return std::string();
        }
    }

    std::string terminalCharacter(char32_t character, std::uint32_t keyMask)
    {
        const bool ctrl = (keyMask & newui::kmCtrl) != 0;
        const bool alt = (keyMask & newui::kmAlt) != 0;   // with Ctrl: AltGr, which types an ordinary character
        const bool shift = (keyMask & newui::kmShift) != 0;
        if (character == U'\b')
        {
            return "\x7f";   // Backspace is DEL to a terminal, and Ctrl+Backspace the other way round
        }
        if (character == 0x7F)
        {
            return "\b";
        }
        if (character == U'\t' && shift)
        {
            return "\x1b[Z";
        }
        if (character == U' ' && ctrl && !alt)
        {
            return std::string(1, '\0');
        }
        if (character == 0 || character >= 0x110000 || (character >= 0xD800 && character <= 0xDFFF))
        {
            return std::string();
        }
        std::string out;
        appendUtf8(out, character);
        return out;
    }

    std::string terminalPaste(const std::string& text, const TerminalModes& modes)
    {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            if (c == '\n')
            {
                if (i == 0 || text[i - 1] != '\r')
                {
                    out += '\r';
                }
            }
            else if (c == '\r' || c == '\t' || (c >= 0x20 && c != 0x7F))
            {
                out += text[i];
            }
        }
        return modes.bracketedPaste && !out.empty() ? "\x1b[200~" + out + "\x1b[201~" : out;
    }
}
