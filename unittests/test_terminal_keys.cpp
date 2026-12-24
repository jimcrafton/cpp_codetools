// What keys, characters and pastes send (ide/terminal/TerminalKeys.h), and the colours cells get (TerminalPalette.h).
#include <terminal/TerminalKeys.h>
#include <terminal/TerminalPalette.h>

#include <gtest/gtest.h>

#include <string>

using namespace codetools;

TEST(TerminalKeys, KeysAsXtermEncodesThem) {
    TerminalModes modes;
    EXPECT_EQ(terminalKey(newui::vkUpArrow, 0, modes), "\x1b[A");
    EXPECT_EQ(terminalKey(newui::vkLeftArrow, newui::kmCtrl, modes), "\x1b[1;5D");
    EXPECT_EQ(terminalKey(newui::vkHome, newui::kmShift, modes), "\x1b[1;2H");
    EXPECT_EQ(terminalKey(newui::vkDelete, 0, modes), "\x1b[3~");
    EXPECT_EQ(terminalKey(newui::vkDelete, newui::kmCtrl | newui::kmAlt, modes), "\x1b[3;7~");
    EXPECT_EQ(terminalKey(newui::vkF1, 0, modes), "\x1bOP");
    EXPECT_EQ(terminalKey(newui::vkF12, 0, modes), "\x1b[24~");
    EXPECT_EQ(terminalKey(newui::vkLetterA, newui::kmCtrl, modes), "") << "types a character";
    EXPECT_EQ(terminalKey(newui::vkReturn, 0, modes), "");
    modes.applicationCursorKeys = true;
    EXPECT_EQ(terminalKey(newui::vkUpArrow, 0, modes), "\x1bOA");
    EXPECT_EQ(terminalKey(newui::vkUpArrow, newui::kmCtrl, modes), "\x1b[1;5A");
}

TEST(TerminalKeys, Characters) {
    EXPECT_EQ(terminalCharacter(U'a', 0), "a");
    EXPECT_EQ(terminalCharacter(U'\u00E9', 0), "\xC3\xA9");
    EXPECT_EQ(terminalCharacter(U'\U0001F600', 0), "\xF0\x9F\x98\x80");
    EXPECT_EQ(terminalCharacter(3, newui::kmCtrl), "\x03");
    EXPECT_EQ(terminalCharacter(U'\b', 0), "\x7f");
    EXPECT_EQ(terminalCharacter(0x7F, newui::kmCtrl), "\b");
    EXPECT_EQ(terminalCharacter(U'\t', 0), "\t");
    EXPECT_EQ(terminalCharacter(U'\t', newui::kmShift), "\x1b[Z");
    EXPECT_EQ(terminalCharacter(U' ', newui::kmCtrl), std::string(1, '\0'));
    EXPECT_EQ(terminalCharacter(U'@', newui::kmCtrl | newui::kmAlt), "@") << "AltGr";
    EXPECT_EQ(terminalCharacter(0xD83D, 0), "") << "half a character";
}

TEST(TerminalKeys, PasteTypesLinesAndNoCommands) {
    TerminalModes modes;
    EXPECT_EQ(terminalPaste("a\r\nb\nc\td\r", modes), "a\rb\rc\td\r");
    EXPECT_EQ(terminalPaste("x\x1b[201~\x03y\x7f\xC3\xA9", modes), "x[201~y\xC3\xA9");
    modes.bracketedPaste = true;
    EXPECT_EQ(terminalPaste("a\nb", modes), "\x1b[200~a\rb\x1b[201~");
    EXPECT_EQ(terminalPaste("", modes), "");
}

TEST(TerminalPalette, Colours) {
    const TerminalPalette palette = TerminalPalette::forTheme(true, 0xD0D0D0, 0x101010);
    EXPECT_EQ(palette.indexed(1), palette.colors[1]);
    EXPECT_EQ(palette.indexed(16), 0x000000u);
    EXPECT_EQ(palette.indexed(196), 0xFF0000u);
    EXPECT_EQ(palette.indexed(67), 0x5F87AFu);
    EXPECT_EQ(palette.indexed(231), 0xFFFFFFu);
    EXPECT_EQ(palette.indexed(232), 0x080808u);
    EXPECT_EQ(palette.indexed(255), 0xEEEEEEu);
    TerminalStyle style;
    EXPECT_EQ(palette.resolve(style).foreground, 0xD0D0D0u);
    EXPECT_EQ(palette.resolve(style).background, 0x101010u);
    style.foreground = {TerminalColor::Kind::Rgb, 1, 2, 3};
    style.flags = TerminalStyle::Inverse;
    EXPECT_EQ(palette.resolve(style).background, 0x010203u);
    EXPECT_EQ(palette.resolve(style).foreground, 0x101010u);
    style.flags = TerminalStyle::Hidden;
    EXPECT_EQ(palette.resolve(style).foreground, 0x101010u);
    style.foreground = TerminalColor();
    style.flags = TerminalStyle::Faint;
    EXPECT_EQ(palette.resolve(style).foreground, 0x707070u);
}
