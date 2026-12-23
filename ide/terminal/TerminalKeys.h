// What a key, a typed character or a paste sends to the program in the terminal. No views and no windows.
#pragma once

#include "TerminalGrid.h"

#include <newui/keyboard_constants.h>

#include <cstdint>
#include <string>

namespace codetools
{
    // For a key that types no character (arrows, Home, F5 ...), as xterm encodes it; empty for any other.
    std::string terminalKey(std::uint32_t key, std::uint32_t keyMask, const TerminalModes& modes);

    // For a typed character, control characters included (Ctrl+C is 3); empty for one that sends nothing.
    std::string terminalCharacter(char32_t character, std::uint32_t keyMask);

    // Pasted text (UTF-8): line ends as Enter types them, and no control characters, which could act as commands.
    std::string terminalPaste(const std::string& text, const TerminalModes& modes);
}
