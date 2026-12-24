// How terminal output is split into characters and sequences (ide/terminal/VtParser.h), and character widths (Unicode.h).
#include <terminal/Unicode.h>
#include <terminal/VtParser.h>

#include <gtest/gtest.h>

#include <string>

using namespace codetools;

namespace {

// Writes down what the parser calls, one word each.
class Log : public VtHandler {
public:
    std::string text;

    void print(char32_t character) override { appendUtf8(text, character); }
    void control(char code) override { text += "{" + std::to_string(static_cast<int>(code)) + "}"; }
    void escape(const std::string& intermediates, char final) override { text += "{esc " + intermediates + final + "}"; }
    void osc(const std::string& osc) override { text += "{osc " + osc + "}"; }
    void csi(const VtSequence& s) override {
        text += "{csi ";
        if (s.prefix != 0) {
            text += s.prefix;
        }
        for (std::size_t i = 0; i < s.parameters.size(); ++i) {
            text += i == 0 ? "" : s.parameters[i].sub ? ":" : ";";
            text += s.parameters[i].given ? std::to_string(s.parameters[i].value) : "_";
        }
        text += s.intermediates + s.final + "}";
    }
};

// The calls for `bytes`: the same however they are split.
std::string parsed(const std::string& bytes) {
    Log whole;
    VtParser(whole).feed(bytes);
    for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
        Log split;
        VtParser parser(split);
        parser.feed(std::string_view(bytes).substr(0, cut));
        parser.feed(std::string_view(bytes).substr(cut));
        EXPECT_EQ(split.text, whole.text) << "cut at " << cut;
    }
    return whole.text;
}

} // namespace

TEST(VtParser, TextControlsAndSequences) {
    EXPECT_EQ(parsed("a\r\nb"), "a{13}{10}b");
    EXPECT_EQ(parsed("\x1b[m\x1b[1;31mx\x1b[;5H"), "{csi m}{csi 1;31m}x{csi _;5H}");
    EXPECT_EQ(parsed("\x1b[?25l\x1b[>c\x1b[!p\x1b[2 q"), "{csi ?25l}{csi >c}{csi !p}{csi 2 q}");
    EXPECT_EQ(parsed("\x1b[38:2::1:2:3m"), "{csi 38:2:_:1:2:3m}");
    EXPECT_EQ(parsed("\x1b" "7\x1b(0\x1b#8"), "{esc 7}{esc (0}{esc #8}");
}

TEST(VtParser, OscEndsWithBellOrStringTerminator) {
    EXPECT_EQ(parsed("\x1b]0;a title\x07x"), "{osc 0;a title}x");
    EXPECT_EQ(parsed("\x1b]2;\xC3\xA9\x1b\\x"), "{osc 2;\xC3\xA9}{esc \\}x");
    EXPECT_EQ(parsed("\x1b]0;" + std::string(VtParser::kMaxOscBytes, 'a') + "\x07x"), "x") << "too long: ignored";
}

TEST(VtParser, DeviceStringsAreSkipped) {
    EXPECT_EQ(parsed("\x1bPq#0;1\x07~\x1b\\x\x1b_app\x1b\\y"), "{esc \\}x{esc \\}y");
}

TEST(VtParser, BrokenSequences) {
    EXPECT_EQ(parsed("\x1b[1\x18x\x1b[2\x1az"), "xz") << "CAN and SUB end one";
    EXPECT_EQ(parsed("\x1b[1\x1b[2Jx"), "{csi 2J}x") << "ESC starts another";
    EXPECT_EQ(parsed("\x1b[1\n2Hx"), "{10}{csi 12H}x") << "a control inside one is acted on";
    EXPECT_EQ(parsed("\x1b[1?2hx\x1b[ 1hy\x1b[   hz"), "xyz") << "out of order: skipped whole";
    EXPECT_EQ(parsed("\x1b[99999999999999999999999A"), "{csi 65535A}");
    std::string many = "\x1b[1";
    for (std::size_t i = 0; i < VtParser::kMaxParameters; ++i) {
        many += ";1";
    }
    EXPECT_EQ(parsed(many + "mx"), "x");
}

TEST(VtParser, Utf8AndWhatIsNot) {
    const std::string bad = "\xEF\xBF\xBD";
    EXPECT_EQ(parsed("\xC3\xA9\xE6\x97\xA5\xF0\x9F\x98\x80"), "\xC3\xA9\xE6\x97\xA5\xF0\x9F\x98\x80");
    EXPECT_EQ(parsed("\xC3x"), bad + "x");
    EXPECT_EQ(parsed("\xE6\x97\x1b[m"), bad + "{csi m}");
    EXPECT_EQ(parsed("\xFF\x80z"), bad + bad + "z");
    EXPECT_EQ(parsed("\xC0\xAF"), bad + bad) << "overlong";
    EXPECT_EQ(parsed("\xED\xA0\x80"), bad + bad + bad) << "a surrogate";
    EXPECT_EQ(parsed("\xF4\x90\x80\x80"), bad + bad + bad + bad) << "past U+10FFFF";
    EXPECT_EQ(parsed("a\xC2\x9B" "31m"), "a31m") << "an 8-bit control is not acted on";
}

TEST(TerminalUnicode, Widths) {
    for (char32_t c : {U'a', U'\u00E9', U'\u00AD', U'\u2500', U'\u2588', U'\uFFFD', U'\u03C0'}) {
        EXPECT_EQ(characterWidth(c), 1u) << static_cast<unsigned>(c);
    }
    for (char32_t c : {U'\u65E5', U'\uAC00', U'\uFF21', U'\U0001F600', U'\U00020000', U'\u2705'}) {
        EXPECT_EQ(characterWidth(c), 2u) << static_cast<unsigned>(c);
    }
    for (char32_t c : {U'\u0301', U'\u200D', U'\uFE0F', U'\u20DD'}) {
        EXPECT_EQ(characterWidth(c), 0u) << static_cast<unsigned>(c);
    }
}
