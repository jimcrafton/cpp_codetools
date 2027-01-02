// Tests for lex::cpp::loopsIn().
#include <lex/cpp_loops.h>

#include <gtest/gtest.h>

#include <random>
#include <string>
#include <vector>

namespace {

std::string loops(const std::wstring& text) {
    std::string all;
    for (const lex::cpp::Loop& loop : lex::cpp::loopsIn(text)) {
        constexpr const char* kNames[] = {"for", "range", "while", "do"};
        all += std::string(kNames[static_cast<int>(loop.kind)]) + " " + std::to_string(loop.line) + "-" + std::to_string(loop.endLine) + " " + std::to_string(loop.depth) + "; ";
    }
    return all;
}

}  // namespace

TEST(CppLoops, KindsLinesAndDepth) {
    EXPECT_EQ(loops(L""), "");
    EXPECT_EQ(loops(L"template <typename T> int sum(const T& all) {\n"
                    L"    for (const auto& one : all) {\n"
                    L"        while (s < one) {\n"
                    L"            ++s;\n"
                    L"        }\n"
                    L"    }\n"
                    L"    do { --s; } while (s > 3);\n"
                    L"    while (more())\n"
                    L"        ;\n"
                    L"}\n"),
              "range 2-6 1; while 3-5 2; do 7-7 1; while 8-9 1; ");
    EXPECT_EQ(loops(L"for (int i = a ? b : c; i < 3; ++i) x();"), "for 1-1 1; ");
    EXPECT_EQ(loops(L"for (auto all = f(); auto x : all) x();"), "range 1-1 1; ");
    EXPECT_EQ(loops(L"for (std::size_t i = 0; ;) x();"), "for 1-1 1; ");
}

TEST(CppLoops, BodiesWithoutBraces) {
    EXPECT_EQ(loops(L"for (;;)\n"
                    L" for (;;)\n"
                    L"  if (a) {\n"
                    L"  } else if (b)\n"
                    L"   while (c) d();\n"
                    L"  else {\n"
                    L"  }\n"
                    L"for (;;) f({1, 2}, [] {\n"
                    L" do x(); while (y);\n"
                    L"});\n"),
              "for 1-7 1; for 2-7 2; while 5-5 3; for 8-10 1; do 9-9 2; ");
    EXPECT_EQ(loops(L"for (;;)\n try { a(); }\n catch (int) { }\n catch (...) {\n }\nx();"), "for 1-5 1; ");
    EXPECT_EQ(loops(L"for (;;) [[likely]] {\n}\nwhile (a)\n if constexpr (b) c();\n else\n  d();\nx();"), "for 1-2 1; while 3-6 1; ");
    EXPECT_EQ(loops(L"for (;;) switch (a) {\n case 1: for (;;) { }\n}"), "for 1-3 1; for 2-2 2; ");
}

TEST(CppLoops, WhatOnlyLooksLikeOne) {
    EXPECT_EQ(loops(L"// for (;;) { }\n/* while (a) b(); */ auto s = \"for (;;) x();\"; auto r = R\"(while (1) {)\";\n"
                    L"#define EACH(x) for (auto& a : x) \\\n  while (b) { \n"
                    L"for (;;) {\n}\n"),
              "for 5-6 1; ");
}

TEST(CppLoops, UnfinishedText) {
    EXPECT_EQ(loops(L"void f() {\n for (;;) {\n  while (a) b();\n"), "while 3-3 1; ");
    EXPECT_EQ(loops(L"for (int i = 0"), "");
    EXPECT_EQ(loops(L"do { }"), "");
    EXPECT_EQ(loops(L"for (;;) }\nfor (;;) { ) }\n"), "for 2-2 1; ");
    EXPECT_EQ(loops(L"while"), "");
    // However deep, and whatever the order.
    std::wstring deep;
    for (int i = 0; i < 100000; ++i) {
        deep += L"for(;;)";
    }
    EXPECT_EQ(lex::cpp::loopsIn(deep + L"x();").size(), 100000u);
    std::mt19937 random(5);
    const std::vector<std::wstring> parts = {L"for ", L"while ", L"do ", L"if ", L"else ", L"try ", L"catch ", L"switch ", L"(", L")", L"{", L"}", L"[", L"]", L";", L":", L"x ", L"\n", L"#"};
    for (int round = 0; round < 3000; ++round) {
        std::wstring text;
        for (int i = 0; i < 40; ++i) {
            text += parts[random() % parts.size()];
        }
        for (const lex::cpp::Loop& loop : lex::cpp::loopsIn(text)) {
            EXPECT_LE(loop.line, loop.endLine);
        }
    }
}
