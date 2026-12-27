// DocumentHighlighter: whatever the edits and in whatever order the lines are lexed, the spans are those of lexing the
// whole new text.

#include <lex/bob_language.h>
#include <lex/cmake_language.h>
#include <lex/cpp_language.h>
#include <lex/document_highlighter.h>
#include <lex/json5_language.h>
#include <lex/python_language.h>
#include <lex/utf8.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace lex;
namespace fs = std::filesystem;

namespace {

class StringSource : public LineSource {
public:
    explicit StringSource(std::wstring text) : text_(std::move(text)), lines_(text_) {}
    std::size_t lineCount() const override { return lines_.lineCount(); }
    std::size_t lineStart(std::size_t line) const override { return line < lines_.lineCount() ? lines_.lineStart(line) : text_.size(); }
    std::size_t lineOf(std::size_t offset) const override { return lines_.lineOf(offset); }
    wchar_t at(std::size_t offset) const override { return offset < text_.size() ? text_[offset] : L'\0'; }
    void read(std::size_t start, std::size_t end, std::wstring& out) const override { out.assign(text_, start, end - start); }
    const std::wstring& text() const { return text_; }
private:
    std::wstring text_;
    LineIndex lines_;
};

// What a view keeps: each span with its offset in the text.
struct Placed {
    std::size_t start = 0;
    HighlightSpan span;
};
bool operator==(const Placed& a, const Placed& b) {
    return a.start == b.start && a.span.length == b.span.length && a.span.kind == b.span.kind && a.span.style == b.span.style &&
           a.span.flags == b.span.flags;
}

class Document {
public:
    Document(const Language& language, std::wstring text) : language_(language), source_(std::move(text)), highlighter_(language) {
        highlighter_.reset(source_.lineCount());
    }
    void replace(std::size_t offset, std::size_t removed, const std::wstring& inserted) {
        removed = source_.text().size() - offset < removed ? source_.text().size() - offset : removed;
        std::wstring text = source_.text();
        text.replace(offset, removed, inserted);
        StringSource after(std::move(text));
        highlighter_.edited(source_, offset, removed, after);
        std::vector<Placed> kept;
        for (Placed& placed : shown_) {
            if (placed.start + placed.span.length <= offset) {
                kept.push_back(placed);
            } else if (placed.start >= offset + removed) {
                placed.start = placed.start - removed + inserted.size();
                kept.push_back(placed);
            }
        }
        shown_ = std::move(kept);
        source_ = StringSource(after.text());
    }
    std::size_t advance(std::size_t lines) { return highlighter_.advance(source_, lines, sink()); }
    std::size_t lexAhead(std::size_t first, std::size_t last) { return highlighter_.lexAhead(source_, first, last, sink()); }
    const DocumentHighlighter& highlighter() const { return highlighter_; }
    const std::wstring& text() const { return source_.text(); }
    const StringSource& source() const { return source_; }
    const std::vector<Placed>& shown() const { return shown_; }

    std::vector<Placed> fresh() const {
        SyntaxHighlighter whole(language_);
        whole.setText(source_.text());
        std::vector<Placed> all;
        for (std::size_t line = 0; line < whole.lineCount(); ++line) {
            for (const HighlightSpan& span : whole.spans(line)) {
                all.push_back({ whole.lineStart(line) + span.column, span });
            }
        }
        return all;
    }

private:
    DocumentHighlighter::Sink sink() {
        return [this](const DocumentHighlighter::LexedLine& line) {
            std::vector<Placed> now;
            for (const Placed& placed : shown_) {
                if (placed.start < line.start) {
                    now.push_back(placed);
                }
            }
            for (const HighlightSpan& span : line.spans) {
                now.push_back({ line.start + span.column, span });
            }
            for (const Placed& placed : shown_) {
                if (placed.start >= line.next) {
                    now.push_back(placed);
                }
            }
            shown_ = std::move(now);
        };
    }

    const Language& language_;
    StringSource source_;
    DocumentHighlighter highlighter_;
    std::vector<Placed> shown_;
};

const std::vector<const Language*>& languages() {
    static const std::vector<const Language*> all{ &cppLanguage(), &json5Language(), &cmakeLanguage(), &pythonLanguage(), &bobLanguage() };
    return all;
}

std::wstring randomText(std::mt19937& random, std::size_t most) {
    static const wchar_t* pieces[] = {
        L"int", L" ", L"\n", L"\n", L"\r\n", L"\r", L"x", L"foo", L"0x", L"\"", L"'", L"\\", L"\\\n", L"\\\r\n", L"\"str\"", L"R\"d(",
        L")d\"", L"R\"(", L")\"", L"(", L")", L"/*", L"*/", L"//", L"/", L"*", L"#", L"#include", L"#define", L"<", L">", L"{", L"}",
        L"[", L"]", L"[[", L"]]", L"#[=[", L"]=]", L"\"\"\"", L"'''", L"$", L":", L",", L"\x2028", L"\\(", L"msg", L"a:", L"def", L"f'",
    };
    std::wstring text;
    const std::size_t count = random() % most;
    for (std::size_t i = 0; i < count; ++i) {
        text += pieces[random() % (sizeof(pieces) / sizeof(pieces[0]))];
    }
    return text;
}

std::string differing(const std::vector<Placed>& a, const std::vector<Placed>& b) {
    std::size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) {
        ++i;
    }
    std::string text = "\nfrom span " + std::to_string(i);
    for (const std::vector<Placed>* one : { &a, &b }) {
        if (i < one->size()) {
            const Placed& placed = (*one)[i];
            text += "\nat " + std::to_string(placed.start) + " +" + std::to_string(placed.span.length) + " kind " + std::to_string(placed.span.kind) +
                    " style " + std::to_string(static_cast<int>(placed.span.style)) + " flags " + std::to_string(placed.span.flags);
        }
    }
    return text;
}

std::wstring fileText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return std::wstring(bytes.begin(), bytes.end());
}

} // namespace

TEST(DocumentHighlighter, SpansAreThoseOfTheWholeTextWhateverTheEdits) {
    std::mt19937 random(20261226);
    for (int round = 0; round < 1500; ++round) {
        const Language& language = *languages()[static_cast<std::size_t>(round) % languages().size()];
        Document document(language, randomText(random, 60));
        for (int step = 0; step < 12; ++step) {
            switch (random() % 4) {
            case 0:
                document.advance(random() % 6);
                break;
            case 1:
                document.lexAhead(random() % 12, random() % 24);
                break;
            default:
                document.replace(random() % (document.text().size() + 1), random() % 3 == 0 ? random() % 20 : random() % 3, randomText(random, 4));
                break;
            }
        }
        document.advance(static_cast<std::size_t>(-1));
        ASSERT_TRUE(document.highlighter().done());
        ASSERT_EQ(document.shown(), document.fresh()) << "round " << round << "\n" << ::testing::PrintToString(document.text()) << differing(document.shown(), document.fresh());
    }
}

TEST(DocumentHighlighter, OurOwnSourcesSurviveEditsInCommentsAndRawStrings) {
    std::mt19937 random(7);
    const fs::path root = fs::u8path(CMAKE_LEXER_TEST_ROOT);
    for (const char* name : { "src/lex/cpp_lexer.cpp", "unittests/lex/cpp_lexer_tests.cpp" }) {
        std::wstring text = fileText(root / name);
        ASSERT_FALSE(text.empty()) << name;
        text = text.substr(0, 20000);
        Document document(cppLanguage(), text);
        document.advance(static_cast<std::size_t>(-1));
        ASSERT_EQ(document.shown(), document.fresh()) << name;
        const std::vector<std::wstring> openers{ L"/*", L"*/", L"R\"x(", L")x\"", L"\"", L"\\", L"\\\n", L"//", L"\n", L"#define A \\\n", L"x" };
        for (int step = 0; step < 60; ++step) {
            const std::wstring& inserted = openers[random() % openers.size()];
            const std::size_t at = random() % (document.text().size() + 1);
            document.replace(at, 0, inserted);
            document.advance(random() % 2 == 0 ? static_cast<std::size_t>(-1) : 30);
            if (random() % 2 == 0) {
                document.replace(at, inserted.size(), L"");   // taken back
            }
        }
        document.advance(static_cast<std::size_t>(-1));
        ASSERT_EQ(document.shown(), document.fresh()) << name;
    }
}

TEST(DocumentHighlighter, ALetterLexesItsLineOnly) {
    std::wstring text;
    for (int i = 0; i < 5000; ++i) {
        text += L"int value = 1; // a line\n";
    }
    Document document(cppLanguage(), text);
    EXPECT_EQ(document.advance(static_cast<std::size_t>(-1)), 5000u + 1u);
    document.replace(4, 0, L"x");
    EXPECT_EQ(document.advance(static_cast<std::size_t>(-1)), 1u);
    document.replace(4, 0, L"\n");
    EXPECT_EQ(document.advance(static_cast<std::size_t>(-1)), 2u);
    document.replace(0, 0, L"/*");
    EXPECT_EQ(document.advance(1000), 1000u);
    EXPECT_FALSE(document.highlighter().done());
    document.replace(2, 0, L"x");   // goes on where it was
    EXPECT_EQ(document.advance(static_cast<std::size_t>(-1)), 1u + 5002u - 1000u);
}

TEST(DocumentHighlighter, LexesTheLinesOnScreenFirst) {
    std::wstring text;
    for (int i = 0; i < 3000; ++i) {
        text += L"int value = 1;\n";
    }
    Document document(cppLanguage(), text);
    EXPECT_EQ(document.lexAhead(2000, 2049), 50u);
    ASSERT_FALSE(document.shown().empty());
    EXPECT_EQ(document.shown().front().start, document.source().lineStart(2000));
    EXPECT_EQ(document.highlighter().finalLines(), 0u);
    EXPECT_EQ(document.lexAhead(2000, 2049), 0u) << "they are there";
    EXPECT_EQ(document.advance(static_cast<std::size_t>(-1)), 3001u - 50u) << "guessed right: not lexed again";
    // In a comment nobody knew of yet: lexed again in its turn.
    Document commented(cppLanguage(), L"/*\n" + text);
    commented.lexAhead(2000, 2049);
    EXPECT_EQ(commented.advance(static_cast<std::size_t>(-1)), 3002u);
    EXPECT_EQ(commented.shown(), commented.fresh());
}

// The state after the empty line was the same with and without the backslash: the last line was not lexed again.
TEST(DocumentHighlighter, ABackslashOnAnEmptyLineCarriesACommentOn) {
    Document document(cppLanguage(), L"// a \\\n\nint x;\n");
    document.advance(static_cast<std::size_t>(-1));
    document.replace(7, 0, L"\\");
    document.advance(static_cast<std::size_t>(-1));
    EXPECT_EQ(document.shown(), document.fresh());
    ASSERT_FALSE(document.shown().empty());
    EXPECT_EQ(document.shown().back().span.style, StyleId::Comment) << "int x; is in the comment now";
}
