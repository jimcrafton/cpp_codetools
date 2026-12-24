// Tests for lex::PythonLexer and pythonLanguage().

#include <lex/highlight.h>
#include <lex/python_language.h>
#include <lex/python_lexer.h>

#include <gtest/gtest.h>

#include <random>
#include <string>
#include <vector>

using namespace lex;

namespace {

std::vector<Token> lexAll(const std::wstring& src, bool split = false) {
    LexerOptions options;
    options.splitAtNewlines = split;
    PythonLexer lexer(src, options);
    return lexer.tokenize();
}

std::wstring textOf(const std::wstring& src, const Token& t) { return src.substr(t.offset, t.length); }

// The first token whose text starts with `start`.
Token tokenAt(const std::wstring& src, const std::wstring& start) {
    for (const Token& t : lexAll(src)) {
        if (textOf(src, t).rfind(start, 0) == 0) {
            return t;
        }
    }
    ADD_FAILURE() << "no such token";
    return Token();
}

void expectLossless(const std::wstring& src, bool split) {
    std::wstring rebuilt;
    for (const Token& t : lexAll(src, split)) {
        rebuilt += textOf(src, t);
    }
    EXPECT_EQ(rebuilt, src);
}

StyleId styleOf(const std::wstring& src, const std::wstring& word) {
    const std::vector<Token> tokens = lexAll(src);
    std::vector<StyleId> styles(tokens.size());
    pythonLanguage().styleLine(src, tokens.data(), tokens.size(), styles.data());
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (textOf(src, tokens[i]) == word) {
            return styles[i];
        }
    }
    ADD_FAILURE() << "no such token";
    return StyleId::Default;
}

}  // namespace

TEST(PythonLexer, KeywordsNamesStringsNumbersAndComments) {
    const std::wstring src = L"def run(x):\n    return \"hi\" + 42  # note\n";
    EXPECT_EQ(styleOf(src, L"def"), StyleId::Keyword);
    EXPECT_EQ(styleOf(src, L"run"), StyleId::PropertyName);
    EXPECT_EQ(styleOf(src, L"x"), StyleId::Identifier);
    EXPECT_EQ(styleOf(src, L"return"), StyleId::Keyword);
    EXPECT_EQ(styleOf(src, L"\"hi\""), StyleId::String);
    EXPECT_EQ(styleOf(src, L"42"), StyleId::Number);
    EXPECT_EQ(styleOf(src, L"# note"), StyleId::Comment);
}

TEST(PythonLexer, ConstantsDecoratorsAndClassNames) {
    const std::wstring src = L"@app.route\nclass Shape:\n    ok = True or None\n    m = a @ b\n";
    EXPECT_EQ(styleOf(src, L"@app.route"), StyleId::Preprocessor);
    EXPECT_EQ(styleOf(src, L"Shape"), StyleId::PropertyName);
    EXPECT_EQ(styleOf(src, L"True"), StyleId::Constant);
    EXPECT_EQ(styleOf(src, L"None"), StyleId::Constant);
    EXPECT_EQ(styleOf(src, L"@"), StyleId::Operator) << "matrix multiply";
}

TEST(PythonLexer, StringPrefixesEscapesAndContinuations) {
    EXPECT_EQ(textOf(L"a = rb'\\' q' + b", tokenAt(L"a = rb'\\' q' + b", L"rb")), L"rb'\\' q'");
    EXPECT_EQ(textOf(L"s = 'it\\'s' + tail", tokenAt(L"s = 'it\\'s' + tail", L"'")), L"'it\\'s'");
    const std::wstring continued = L"s = 'one \\\ntwo'\nx = 1\n";
    EXPECT_EQ(textOf(continued, tokenAt(continued, L"'")), L"'one \\\ntwo'");
    const std::wstring triple = L"s = \"\"\"first\nsecond def\n\"\"\"\nx = 1\n";
    EXPECT_EQ(textOf(triple, tokenAt(triple, L"\"")), L"\"\"\"first\nsecond def\n\"\"\"");
}

TEST(PythonLexer, AnUnterminatedStringIsFlaggedAndEndsAtTheLine) {
    const std::wstring src = L"s = 'oops\nx = 1\n";
    const Token t = tokenAt(src, L"'");
    EXPECT_TRUE(t.has(TokenFlag_Unterminated));
    EXPECT_EQ(textOf(src, t), L"'oops");
    EXPECT_EQ(styleOf(src, L"x"), StyleId::Identifier);
}

TEST(PythonLexer, NumbersInTheirForms) {
    const std::wstring src = L"a = 0x1F + 1_000 + 3.14e-2 + 2j + .5 + 0b101 + 0o17\n";
    for (const wchar_t* number : {L"0x1F", L"1_000", L"3.14e-2", L"2j", L".5", L"0b101", L"0o17"}) {
        EXPECT_EQ(styleOf(src, number), StyleId::Number);
    }
    EXPECT_TRUE(tokenAt(L"0x + 1", L"0x").has(TokenFlag_Invalid));
}

TEST(PythonLexer, ATripleStringCarriesAcrossLinesInSplitMode) {
    const std::wstring src = L"'''a\nb'''\nc\n";
    const std::vector<Token> tokens = lexAll(src, true);
    ASSERT_GE(tokens.size(), 5u);
    EXPECT_EQ(tokens[0].kind, python::String);
    EXPECT_TRUE(tokens[0].has(TokenFlag_Continued));
    EXPECT_EQ(tokens[2].kind, python::String);
    EXPECT_TRUE(tokens[2].has(TokenFlag_Resumed));
    EXPECT_EQ(textOf(src, tokens[2]), L"b'''");
    EXPECT_EQ(tokens[4].kind, python::Identifier);
}

TEST(PythonLexer, AnyTextIsLossless) {
    const std::wstring pieces[] = {L"def ", L"'", L"\"\"\"", L"'''", L"\\", L"\n", L"\r\n", L"#c", L"@x", L"0x", L"1e", L"r", L"fb", L" ", L"...",
                                   L":=", L"\x00e9", L"$", L"("};
    std::mt19937 random(37);
    std::uniform_int_distribution<std::size_t> pick(0, std::size(pieces) - 1);
    for (int round = 0; round < 2000; ++round) {
        std::wstring src;
        for (int i = 0; i < 12; ++i) {
            src += pieces[pick(random)];
        }
        expectLossless(src, false);
        expectLossless(src, true);
    }
}
