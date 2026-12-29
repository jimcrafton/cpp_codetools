// The bob lexer (lex/bob_lexer.h), its highlighting and its outline. The repository tests read bob's own test programs
// and examples (BOB_TEST_ROOT, the bob checkout) and, when a built bobc is there, compare token for token with
// `bobc --dump-tokens`.
#include <lex/bob_language.h>
#include <lex/bob_lexer.h>
#include <lex/bob_outline.h>
#include <lex/json5_parser.h>
#include <lex/utf8.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace lex;
namespace fs = std::filesystem;

namespace {

std::vector<Token> lexAll(const std::wstring& src, bool split = false) {
    LexerOptions options;
    options.splitAtNewlines = split;
    BobLexer lexer(src, options);
    return lexer.tokenize();
}

std::wstring textOf(const std::wstring& src, const Token& t) { return src.substr(t.offset, t.length); }

// "dumpName text" for each significant token, bob's names; " !" after an invalid-flagged one.
std::vector<std::string> dump(const std::wstring& src) {
    std::vector<std::string> out;
    for (const Token& t : lexAll(src)) {
        const std::string name = bob::dumpName(t, src);
        if (!name.empty()) {
            out.push_back(name + " " + wideToUtf8(textOf(src, t)) + (t.has(TokenFlag_Invalid) ? " !" : ""));
        }
    }
    return out;
}

std::string outlineText(const std::vector<bob::OutlineItem>& items, int depth = 0) {
    std::string out;
    for (const bob::OutlineItem& item : items) {
        out += std::string(static_cast<std::size_t>(depth) * 2, ' ') + bob::outlineKindName(item.kind) + " " + wideToUtf8(item.name);
        if (!item.detail.empty()) {
            out += " [" + wideToUtf8(item.detail) + "]";
        }
        out += " " + std::to_string(item.line + 1) + "-" + std::to_string(item.endLine + 1) + "\n";
        out += outlineText(item.children, depth + 1);
    }
    return out;
}

std::string readBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::vector<fs::path> bobSources() {
    std::vector<fs::path> files;
    for (const char* folder : {"tests/programs", "examples"}) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(fs::path(BOB_TEST_ROOT) / folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() == ".bob" || it->path().extension() == ".bobi") {
                files.push_back(it->path());
            }
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

// bob's quoteText (src/syntax/ast/astDump.cpp), so our token text compares with its dump.
std::string quoteText(const std::string& value) {
    std::string out = "\"";
    for (unsigned char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                out += buffer;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out + "\"";
}

fs::path bobc() {
    for (const char* build : {"out/build/x64-release/bin/bobc.exe", "out/build/x64-Debug/bin/bobc.exe"}) {
        const fs::path path = fs::path(BOB_TEST_ROOT) / build;
        std::error_code ec;
        if (fs::exists(path, ec)) {
            return path;
        }
    }
    return {};
}

// What `bobc --dump-tokens` printed for a file: "line kind text" per token, and whether it reported a lex error.
struct BobDump {
    std::vector<std::string> tokens;
    bool lexError = false;
};

// What `bobc <option> file` prints (stderr too when `withErrors`).
std::string runBobc(const fs::path& compiler, const wchar_t* option, const fs::path& file, bool withErrors) {
    const std::wstring command = L"\"\"" + compiler.wstring() + L"\" " + option + L" \"" + file.wstring() + L"\"" +
                                 (withErrors ? L" 2>&1" : L" 2>nul") + L"\"";
    FILE* pipe = _wpopen(command.c_str(), L"rb");
    if (pipe == nullptr) {
        return {};
    }
    std::string output;
    char buffer[4096];
    for (std::size_t n; (n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0;) {
        output.append(buffer, n);
    }
    _pclose(pipe);
    return output;
}

BobDump bobDump(const fs::path& compiler, const fs::path& file) {
    BobDump result;
    std::istringstream lines(runBobc(compiler, L"--dump-tokens", file, true));
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::size_t colon = line.find(':');
        const std::size_t space = line.find(' ');
        const bool tokenLine = colon != std::string::npos && space != std::string::npos && colon < space && colon > 0 &&
                               std::all_of(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(colon), [](char c) { return c >= '0' && c <= '9'; });
        if (!tokenLine) {
            result.lexError = result.lexError || line.find("[lex.") != std::string::npos;
            continue;
        }
        const std::size_t kindEnd = line.find(' ', space + 1);
        const std::string kind = line.substr(space + 1, kindEnd - space - 1);
        if (kind == "endOfFile") {
            continue;
        }
        const std::string text = line.substr(kindEnd + 1);   // quoted, as quoteText() below
        result.lexError = result.lexError || kind == "invalid";
        result.tokens.push_back(line.substr(0, colon) + " " + kind + " " + text);
    }
    return result;
}

const json5::ASTNode* member(const json5::ASTNode* object, std::wstring_view key) {
    if (object == nullptr) {
        return nullptr;
    }
    for (const json5::ASTNodePtr& child : object->children()) {
        if (child->type == json5::ASTNodeType::Property && json5::decodeIdentifier(child->key) == key) {
            return child->valueNode();
        }
        if (child->type == json5::ASTNodeType::Property && json5::decodeString(child->key) == key) {
            return child->valueNode();
        }
    }
    return nullptr;
}

std::wstring stringOf(const json5::ASTNode* node) {
    if (node == nullptr) {
        return {};
    }
    return node->primitive == json5::PrimitiveKind::String ? json5::decodeString(node->text()) : node->text();
}

std::size_t numberOf(const json5::ASTNode* node) {
    return static_cast<std::size_t>(std::stoull(L"0" + stringOf(node)));
}

// The 1-based line of a declaration's word. bob's range starts at its attributes, which may be on lines of their own; the
// outline's line is where a click on the name should land.
std::size_t lineOfWord(const json5::ASTNode* declaration, const std::string& source) {
    const json5::ASTNode* range = member(declaration, L"range");
    std::size_t line = numberOf(member(range, L"line"));
    std::size_t at = numberOf(member(range, L"begin"));
    std::size_t to = at;
    if (const json5::ASTNode* children = member(declaration, L"children")) {
        for (const json5::ASTNodePtr& child : children->children()) {
            if (stringOf(member(child.get(), L"role")) == L"attribute") {
                const std::size_t closer = source.find(']', numberOf(member(member(child.get(), L"range"), L"end")));
                to = closer == std::string::npos ? to : closer + 1;
            }
        }
    }
    if (to == at) {
        return line;
    }
    while (to < source.size()) {   // the space and comments after them
        if (source.compare(to, 2, "#{") == 0) {
            to = source.find("}#", to);
            to = to == std::string::npos ? to : to + 2;
        } else if (source[to] == '#') {
            to = source.find('\n', to);
        } else if (source[to] == ' ' || source[to] == '\t' || source[to] == '\r' || source[to] == '\n') {
            ++to;
        } else {
            break;
        }
    }
    for (; at < to && at < source.size(); ++at) {
        line += source[at] == '\n' ? 1 : 0;
    }
    return line;
}

// The declarations bob's parser found ("kind name line"), from bobc --dump-ast=json, in the outline's terms.
void bobDeclarations(const json5::ASTNode* node, const std::string& source, std::vector<std::string>& out) {
    if (node == nullptr) {
        return;
    }
    const std::wstring kind = stringOf(member(node, L"kind"));
    const json5::ASTNode* properties = member(node, L"properties");
    static const std::pair<const wchar_t*, const char*> kKinds[] = {
        {L"Unit", "unit"}, {L"Import", "import"}, {L"Namespace", "namespace"}, {L"Class", "class"}, {L"Record", "record"},
        {L"Enum", "enum"}, {L"TypeAlias", "type"}, {L"Field", "field"}, {L"Message", "msg"},
    };
    for (const auto& [bobKind, ours] : kKinds) {
        if (kind == bobKind && !(kind == L"Unit" && stringOf(member(properties, L"name")).empty())) {   // a fragment
            const std::wstring name = stringOf(member(properties, kind == L"Message" ? L"selector" : L"name"));
            // A unit's range starts at the file's first byte, before its leading comments: compared by name.
            out.push_back(std::string(ours) + " " + wideToUtf8(name) + " " + (kind == L"Unit" ? std::string("-") : std::to_string(lineOfWord(node, source))));
        }
    }
    if (const json5::ASTNode* children = member(node, L"children")) {
        for (const json5::ASTNodePtr& child : children->children()) {
            bobDeclarations(child.get(), source, out);
        }
    }
}

void ourDeclarations(const std::vector<bob::OutlineItem>& items, std::vector<std::string>& out) {
    for (const bob::OutlineItem& item : items) {
        const char* kind = nullptr;
        switch (item.kind) {
        case bob::OutlineKind::Unit: kind = "unit"; break;
        case bob::OutlineKind::Import: kind = "import"; break;
        case bob::OutlineKind::Namespace: kind = "namespace"; break;
        case bob::OutlineKind::Class:
        case bob::OutlineKind::Protocol: kind = "class"; break;
        case bob::OutlineKind::Record: kind = "record"; break;
        case bob::OutlineKind::Enum: kind = "enum"; break;
        case bob::OutlineKind::TypeAlias: kind = "type"; break;
        case bob::OutlineKind::Field: kind = "field"; break;
        case bob::OutlineKind::Message: kind = "msg"; break;
        default: break;
        }
        if (kind != nullptr) {
            out.push_back(std::string(kind) + " " + wideToUtf8(item.name) + " " +
                          (item.kind == bob::OutlineKind::Unit ? std::string("-") : std::to_string(item.line + 1)));
        }
        ourDeclarations(item.children, out);
    }
}

}  // namespace

// ---- tokens ----

TEST(BobLexer, NumbersHaveBobsBasesSuffixesAndVersions) {
    EXPECT_EQ(dump(L"123 1_000 0x7F 0b1010 10u8 0x1Fu16 3.25 1e-9 2.5e+3 3.0r32 2r64 1.4.11"),
              (std::vector<std::string>{"integerLiteral 123", "integerLiteral 1_000", "integerLiteral 0x7F", "integerLiteral 0b1010",
                                        "integerLiteral 10u8", "integerLiteral 0x1Fu16", "realLiteral 3.25", "realLiteral 1e-9",
                                        "realLiteral 2.5e+3", "realLiteral 3.0r32", "realLiteral 2r64", "versionLiteral 1.4.11"}));
    // What bob reports: an unknown suffix, no digits, a hex real, past 64 bits, an integer suffix on a real.
    EXPECT_EQ(dump(L"12q 0x 0x1r32 18446744073709551616 1.5u8 18446744073709551615"),
              (std::vector<std::string>{"integerLiteral 12q !", "integerLiteral 0x !", "integerLiteral 0x1r32 !",
                                        "integerLiteral 18446744073709551616 !", "realLiteral 1.5u8 !",
                                        "integerLiteral 18446744073709551615"}));
    // A dot not followed by a digit is a send's dot.
    EXPECT_EQ(dump(L"3.x"), (std::vector<std::string>{"integerLiteral 3", "dot .", "identifier x"}));
}

TEST(BobLexer, StringsAndCharactersWithTheirEscapes) {
    EXPECT_EQ(dump(LR"("a\n\t\r\0\\\"\'b" 'x' '\u{1F600}' "\u{41}" '\'')"),
              (std::vector<std::string>{R"(stringLiteral "a\n\t\r\0\\\"\'b")", "charLiteral 'x'", R"(charLiteral '\u{1F600}')",
                                        R"(stringLiteral "\u{41}")", R"(charLiteral '\'')"}));
    EXPECT_EQ(dump(LR"("\q" "\u41" "\u{D800}" '' 'ab')"),
              (std::vector<std::string>{R"(stringLiteral "\q" !)", R"(stringLiteral "\u41" !)", R"(stringLiteral "\u{D800}" !)",
                                        "charLiteral '' !", "charLiteral 'ab' !"}));
    // Unterminated at the line end: bob's invalid.
    const std::vector<Token> open = lexAll(L"\"abc\nx");
    EXPECT_TRUE(open[0].has(TokenFlag_Unterminated));
    EXPECT_EQ(bob::dumpName(open[0], L"\"abc\nx"), "invalid");
    // Non-ASCII inside a string is text; outside it is an unexpected character.
    EXPECT_EQ(dump(L"\"caf\u00e9 \U0001F600\" \u00e9"),
              (std::vector<std::string>{"stringLiteral \"caf\xc3\xa9 \xf0\x9f\x98\x80\"", "invalid \xc3\xa9"}));
}

TEST(BobLexer, InterpolationSplitsTheStringAroundEachExpression) {
    EXPECT_EQ(dump(LR"("a \(x) b \((y + 1) * 2) c")"),
              (std::vector<std::string>{R"(stringHead "a \()", "identifier x", R"(stringMiddle ) b \()", "leftParen (", "identifier y",
                                        "binaryOperator +", "integerLiteral 1", "rightParen )", "binaryOperator *", "integerLiteral 2",
                                        R"(stringTail ) c")"}));
    // Strings nest inside an interpolation; \\( is a backslash then a parenthesis.
    EXPECT_EQ(dump(LR"~("\("in \(n)")" "\\(x")~"),
              (std::vector<std::string>{R"~(stringHead "\()~", R"~(stringHead "in \()~", "identifier n", R"~(stringTail )")~",
                                        R"~(stringTail )")~", R"~(stringLiteral "\\(x")~"}));
    // An interpolation never crosses a line end: the next line lexes as code.
    EXPECT_EQ(dump(L"\"a \\(x\ny)"), (std::vector<std::string>{R"(stringHead "a \()", "identifier x", "identifier y", "rightParen )"}));
}

TEST(BobLexer, CommentsAreHashToTheLineEndAndHashBraceBlocks) {
    const std::wstring src = L"x # to the end\n#{ a block\n  over lines }# y #{one}#z";
    const std::vector<Token> tokens = lexAll(src);
    std::vector<std::wstring> comments;
    for (const Token& t : tokens) {
        if (t.cls == TokenClass::Comment) {
            comments.push_back(textOf(src, t));
        }
    }
    EXPECT_EQ(comments, (std::vector<std::wstring>{L"# to the end", L"#{ a block\n  over lines }#", L"#{one}#"}));
    EXPECT_EQ(dump(src), (std::vector<std::string>{"identifier x", "identifier y", "identifier z"}));
    // Split mode: one segment per line, the state carried.
    const std::vector<Token> split = lexAll(src, true);
    std::vector<std::wstring> segments;
    for (const Token& t : split) {
        if (t.kind == kind::BlockComment) {
            segments.push_back(textOf(src, t));
        }
    }
    EXPECT_EQ(segments, (std::vector<std::wstring>{L"#{ a block", L"  over lines }#", L"#{one}#"}));
    EXPECT_TRUE(lexAll(L"#{ never closed", false)[0].has(TokenFlag_Unterminated));
}

TEST(BobLexer, SelectorsAssignAndReservedWords) {
    EXPECT_EQ(dump(L"list at: 1 put: x. count := 5; msg count := (n: int64)"),
              (std::vector<std::string>{"identifier list", "keywordSelector at:", "integerLiteral 1", "keywordSelector put:",
                                        "identifier x", "dot .", "identifier count", "assign :=", "integerLiteral 5", "semicolon ;",
                                        "identifier msg", "identifier count", "assign :=", "leftParen (", "keywordSelector n:",
                                        "identifier int64", "rightParen )"}));
    // A reserved word is never a selector part; `at :` is two tokens; count:= is a name then :=.
    EXPECT_EQ(dump(L"fail: at : count:= self super nil and xor"),
              (std::vector<std::string>{"kwFail fail", "colon :", "identifier at", "colon :", "identifier count", "assign :=",
                                        "kwSelf self", "kwSuper super", "kwNil nil", "kwAnd and", "kwXor xor"}));
    EXPECT_EQ(lexAll(L"true")[0].cls, TokenClass::Constant);
    EXPECT_EQ(lexAll(L"while")[0].cls, TokenClass::Keyword);
    EXPECT_EQ(lexAll(L"class")[0].kind, bob::Identifier);   // contextual
}

TEST(BobLexer, OperatorsPunctuationAndAttributes) {
    EXPECT_EQ(dump(L"<= >= <> -> + - * / % & | ^ < > = ? << ; , . ( ) { } [ ] @[x]"),
              (std::vector<std::string>{"binaryOperator <=", "binaryOperator >=", "binaryOperator <>", "arrow ->", "binaryOperator +",
                                        "binaryOperator -", "binaryOperator *", "binaryOperator /", "binaryOperator %",
                                        "binaryOperator &", "binaryOperator |", "binaryOperator ^", "binaryOperator <",
                                        "binaryOperator >", "binaryOperator =", "binaryOperator ?", "binaryOperator <",
                                        "binaryOperator <", "semicolon ;", "comma ,", "dot .", "leftParen (", "rightParen )",
                                        "leftBrace {", "rightBrace }", "leftBracket [", "rightBracket ]", "attributeOpen @[",
                                        "identifier x", "rightBracket ]"}));
    EXPECT_EQ(dump(L"~ @ x\f"), (std::vector<std::string>{"invalid ~", "invalid @", "identifier x", "invalid \f"}));
}

TEST(BobLexer, RelexingFromAnyLineStartGivesTheSameSpans) {
    const std::wstring src = L"class A {\n  #{ open\n  still }# msg x -> int32 { return \"s \\(1) t\"; }\n}\n";
    SyntaxHighlighter whole(bobLanguage());
    whole.setText(src);
    SyntaxHighlighter edited(bobLanguage());
    edited.setText(L"class A {\n  x\n  still }# msg x -> int32 { return \"s \\(1) t\"; }\n}\n");
    edited.replace(12, 1, L"#{ open");   // the block comment opens later, by an edit
    ASSERT_EQ(whole.lineCount(), edited.lineCount());
    for (std::size_t line = 0; line < whole.lineCount(); ++line) {
        EXPECT_EQ(whole.spans(line), edited.spans(line)) << line;
    }
    EXPECT_EQ(whole.entryState(2).mode, bob::InBlockComment);
    EXPECT_EQ(whole.entryState(3).mode, bob::ModeCode);
}

// ---- highlighting ----

TEST(BobLanguage, DeclarationsSelectorsTypesAndAttributesAreStyled) {
    const std::wstring line = L"@[protocol] class Shape inherits Base implements Drawable, io.Printable { msg at: (i: int64) put: (Point) -> Rect; }";
    const std::vector<HighlightSpan> spans = highlightLine(bobLanguage(), line);
    const auto styleOf = [&](std::wstring_view word, std::size_t nth = 0) {
        std::size_t at = 0;
        for (std::size_t n = 0; n <= nth; ++n) {
            at = line.find(word, n == 0 ? 0 : at + 1);
        }
        for (const HighlightSpan& s : spans) {
            if (s.column == at) {
                return s.style;
            }
        }
        return StyleId::Default;
    };
    EXPECT_EQ(styleOf(L"@["), StyleId::Preprocessor);
    EXPECT_EQ(styleOf(L"protocol"), StyleId::Preprocessor);
    EXPECT_EQ(styleOf(L"]"), StyleId::Preprocessor);
    EXPECT_EQ(styleOf(L"class"), StyleId::Keyword);
    EXPECT_EQ(styleOf(L"Shape"), StyleId::Type);
    EXPECT_EQ(styleOf(L"inherits"), StyleId::Keyword);
    EXPECT_EQ(styleOf(L"Base"), StyleId::Type);
    EXPECT_EQ(styleOf(L"Drawable"), StyleId::Type);
    EXPECT_EQ(styleOf(L"Printable"), StyleId::Type);
    EXPECT_EQ(styleOf(L"msg"), StyleId::Keyword);
    EXPECT_EQ(styleOf(L"at:"), StyleId::Function);
    EXPECT_EQ(styleOf(L"int64"), StyleId::Type);
    EXPECT_EQ(styleOf(L"Point"), StyleId::Type);
    EXPECT_EQ(styleOf(L"Rect"), StyleId::Type);

    // Contextual words are names elsewhere; a unary selector after msg is a function.
    const std::wstring send = L"x := obj class; msg area -> int32 { return width * height; }";
    const std::vector<HighlightSpan> sendSpans = highlightLine(bobLanguage(), send);
    for (const HighlightSpan& s : sendSpans) {
        const std::wstring_view text(send.data() + s.column, s.length);
        if (text == L"class") {
            EXPECT_EQ(s.style, StyleId::Identifier);
        } else if (text == L"area") {
            EXPECT_EQ(s.style, StyleId::Function);
        } else if (text == L"return") {
            EXPECT_EQ(s.style, StyleId::Keyword);
        }
    }
}

TEST(BobLanguage, GenericAndRequiresAreKeywordsOnlyWhereTheyDeclare) {
    const auto styled = [](const std::wstring& line) {
        std::vector<std::pair<std::wstring, StyleId>> out;
        for (const HighlightSpan& s : highlightLine(bobLanguage(), line)) {
            if (s.style == StyleId::Keyword || s.style == StyleId::Type) {
                out.push_back({ line.substr(s.column, s.length), s.style });
            }
        }
        return out;
    };
    using Styled = std::vector<std::pair<std::wstring, StyleId>>;
    EXPECT_EQ(styled(L"generic [T: type, size: int32] { requires T {"),
              (Styled{{L"generic", StyleId::Keyword}, {L"type", StyleId::Keyword}, {L"int32", StyleId::Type},
                      {L"requires", StyleId::Keyword}, {L"T", StyleId::Type}}));
    EXPECT_EQ(styled(L"requires T: View {"), (Styled{{L"requires", StyleId::Keyword}, {L"View", StyleId::Type}}));
    EXPECT_EQ(styled(L"requires add: item;"), Styled{});
    EXPECT_EQ(styled(L"generic := 1; requires := generic; x requires;"), Styled{});
}

TEST(BobLanguage, ReadableIsAKeywordOnlyAtASection) {
    const std::wstring line = L"readable { count: int64; } msg next { readable := 1; }";
    std::vector<StyleId> styles;
    for (const HighlightSpan& s : highlightLine(bobLanguage(), line)) {
        if (std::wstring_view(line.data() + s.column, s.length) == L"readable") {
            styles.push_back(s.style);
        }
    }
    EXPECT_EQ(styles, (std::vector<StyleId>{StyleId::Keyword, StyleId::Identifier}));
}

// ---- outline ----

TEST(BobOutline, AModuleWithImportsClassesSectionsAndMessages) {
    const std::wstring src = LR"(lib shapes, 2.0.0
import geometry, 1.4;
use io.net { Socket };
{
    interface {
        # a class with sections
        class Rectangle implements Shape {
            public {
                corner: Point;
                width: int32 := 2;
            }
            private { @[weak] owner: Canvas?; }
            msg area -> int32 { return width * height; }
            msg at: (i: int64) put: (v: int32) { }
            msg count := (n: int64) { count := n; }
            msg + (other: Rectangle) -> Rectangle { return self; }
        }
        msg unitSquare -> Square {
            s := Square side: 1;
            return s;
        }
    }
}
)";
    EXPECT_EQ(outlineText(bob::outline(src)),
              "unit shapes [lib 2.0.0] 1-23\n"
              "  import geometry [1.4] 2-2\n"
              "  use io.net { Socket } 3-3\n"
              "  section interface 5-22\n"
              "    class Rectangle [implements Shape] 7-17\n"
              "      section public 8-11\n"
              "        field corner [Point] 9-9\n"
              "        field width [int32] 10-10\n"
              "      section private 12-12\n"
              "        field owner [Canvas?] 12-12\n"
              "      msg area [-> int32] 13-13\n"
              "      msg at:put: 14-14\n"
              "      msg count:= 15-15\n"
              "      msg + [-> Rectangle] 16-16\n"
              "    msg unitSquare [-> Square] 18-21\n");
}

TEST(BobOutline, ReadableSectionsAndMessagesWithoutABody) {
    const std::wstring src = L"program p, 1.0.0\n{\n    class Queue {\n        readable { count: int64; }\n        msg area -> int64;\n"
                             L"        msg next { readable := 1; }\n    }\n}\n";
    EXPECT_EQ(outlineText(bob::outline(src)),
              "unit p [program 1.0.0] 1-8\n"
              "  class Queue 3-7\n"
              "    section readable 4-4\n"
              "      field count [int64] 4-4\n"
              "    msg area [-> int64] 5-5\n"
              "    msg next 6-6\n");
}

TEST(BobOutline, ProtocolsRecordsEnumsTypesExtendsAndGlobals) {
    const std::wstring src = LR"(program setters, 0.1.0
{
    @[protocol] class Framed {
        msg frame -> string;
        msg frame := (f: string);
    }
    @[align: 64] record Line { a: uint8; b: uint32; }
    enum Day { mon; tue; }
    type Handle := pointer to: uint8;
    extends Framed { unsafe msg describe -> string { return ""; } }
    @[constant] LIMIT := 10;
    namespace io.files {
        class Reader inherits Stream { }
    }
    msg main -> int32 {
        if LIMIT > 1 { return 1; } else { return 0; }
    }
}
)";
    EXPECT_EQ(outlineText(bob::outline(src)),
              "unit setters [program 0.1.0] 1-18\n"
              "  protocol Framed 3-6\n"
              "    msg frame [-> string] 4-4\n"
              "    msg frame:= 5-5\n"
              "  record Line 7-7\n"
              "    field a [uint8] 7-7\n"
              "    field b [uint32] 7-7\n"
              "  enum Day 8-8\n"
              "  type Handle 9-9\n"
              "  extends Framed 10-10\n"
              "    msg describe [-> string] 10-10\n"
              "  global LIMIT 11-11\n"
              "  namespace io.files 12-14\n"
              "    class Reader [inherits Stream] 13-13\n"
              "  msg main [-> int32] 15-17\n");
}

TEST(BobOutline, GenericBlocksHoldTheirRequirementsClassesAndExtensions) {
    EXPECT_EQ(outlineText(bob::outline(LR"(program g, 1.0.0
{
    generic [T: type,
             size: int32] {
        requires T { msg < (other: T) -> bool; msg rank -> int32; }
        @[protocol] class Source { msg next -> T?; }
        class Ring inherits Base {
            private { slots: array of: T? by: [0 to: size - 1]; }
            msg push: (v: T) { requires := v; }
        }
        extends array of: [name: string, value: T] { msg first -> T? { return nil; } }
    }
    generic := 3;
    msg main -> int32 { return 0; }
}
)")),
              "unit g [program 1.0.0] 1-15\n"
              "  generic [T: type, size: int32] 3-12\n"
              "    requires T 5-5\n"
              "      msg < [-> bool] 5-5\n"
              "      msg rank [-> int32] 5-5\n"
              "    protocol Source 6-6\n"
              "      msg next [-> T?] 6-6\n"
              "    class Ring [inherits Base] 7-10\n"
              "      section private 8-8\n"
              "        field slots [array of: T? by: [0 to: size - 1]] 8-8\n"
              "      msg push: 9-9\n"
              "    extends array of: [name: string, value: T] 11-11\n"
              "      msg first [-> T?] 11-11\n"
              "  global generic 13-13\n"
              "  msg main [-> int32] 14-14\n");
}

TEST(BobOutline, ARequirementCanNameAClass) {
    EXPECT_EQ(outlineText(bob::outline(L"program g, 1.0.0\n{\n    generic [M: type] {\n        requires M: View { msg text -> string; }\n"
                                       L"        class Rows { }\n    }\n}\n")),
              "unit g [program 1.0.0] 1-7\n"
              "  generic [M: type] 3-6\n"
              "    requires M 4-4\n"
              "      msg text [-> string] 4-4\n"
              "    class Rows 5-5\n");
}

// Half typed: what follows the block's } is still found.
TEST(BobOutline, AnUnfinishedGenericBlockKeepsWhatFollows) {
    EXPECT_EQ(outlineText(bob::outline(L"program g, 1.0.0\n{\n    generic [T: type] {\n        class A { msg x\n        }\n    }\n    msg main { }\n}\n")),
              "unit g [program 1.0.0] 1-8\n"
              "  generic [T: type] 3-6\n"
              "    class A 4-5\n"
              "      msg x 4-5\n"
              "  msg main 7-7\n");
}

// A click on a name lands on its declaration, not on the attributes above it.
TEST(BobOutline, ADeclarationsLineIsItsWordsNotItsAttributes) {
    EXPECT_EQ(outlineText(bob::outline(LR"(program a, 0.1.0
{
    @[extern: "C", symbol: "CreateThread"]
    msg start: (stack: uint64) -> uint64;
    @[protocol]
    # says what it is
    class Named {
        @[x] @[y]
        msg name -> string;
    }
    @[align: 64]
    record Line {
        @[x]
        a: uint8;
    }
}
)")),
              "unit a [program 0.1.0] 1-16\n"
              "  msg start: [-> uint64] 4-4\n"
              "  protocol Named 7-10\n"
              "    msg name [-> string] 9-9\n"
              "  record Line 12-15\n"
              "    field a [uint8] 14-14\n");
}

// ---- bob's own programs ----

TEST(BobRepository, EveryTestProgramAndExampleRoundTripsAndMatchesBobsLexer) {
    const std::vector<fs::path> files = bobSources();
    if (files.empty()) {
        GTEST_SKIP() << "no bob checkout at " << BOB_TEST_ROOT;
    }
    const fs::path compiler = bobc();
    std::size_t compared = 0;
    std::vector<std::string> withLexErrors;
    for (const fs::path& file : files) {
        const std::string bytes = readBytes(file);
        const std::wstring src = utf8ToWide(bytes);
        const std::string name = fs::relative(file, BOB_TEST_ROOT).generic_string();
        for (const bool split : {false, true}) {
            std::wstring rebuilt;
            for (const Token& t : lexAll(src, split)) {
                rebuilt += textOf(src, t);
            }
            EXPECT_TRUE(rebuilt == src) << name << (split ? " (split)" : "");
        }
        EXPECT_EQ(wideToUtf8(src), bytes) << name << ": not UTF-8";
        bool ours = false;
        for (const Token& t : lexAll(src)) {
            ours = ours || t.kind == kind::Error || t.has(TokenFlag_Invalid) || t.has(TokenFlag_Unterminated);
        }
        (void)bob::outline(src);   // never loops or throws
        if (compiler.empty()) {
            EXPECT_FALSE(ours) << name << " has error tokens";
            continue;
        }
        const BobDump theirs = bobDump(compiler, file);
        if (theirs.lexError) {
            withLexErrors.push_back(name);
        }
        EXPECT_EQ(ours, theirs.lexError) << name << ": a lex error in one lexer and not the other";
        std::vector<std::string> mine;
        for (const Token& t : lexAll(src)) {
            const std::string kind = bob::dumpName(t, src);
            if (!kind.empty()) {
                mine.push_back(std::to_string(t.line + 1) + " " + kind + " " + quoteText(wideToUtf8(textOf(src, t))));
            }
        }
        if (!theirs.lexError) {
            // The first token where they differ, if any ("line kind text" each).
            std::size_t i = 0;
            while (i < mine.size() && i < theirs.tokens.size() && mine[i] == theirs.tokens[i]) {
                ++i;
            }
            EXPECT_TRUE(i == mine.size() && i == theirs.tokens.size())
                << name << " token " << i << ": ours '" << (i < mine.size() ? mine[i] : "(end)") << "', bob's '"
                << (i < theirs.tokens.size() ? theirs.tokens[i] : "(end)") << "'";
            ++compared;
        }
    }
    if (!compiler.empty()) {
        std::string list;
        for (const std::string& n : withLexErrors) {
            list += " " + n;
        }
        std::printf("[ bob ] %zu files, %zu compared token for token with bobc --dump-tokens; bob reports lex errors in:%s\n",
                    files.size(), compared, list.c_str());
    }
}

TEST(BobRepository, TheOutlineFindsTheDeclarationsBobsParserFinds) {
    const std::vector<fs::path> files = bobSources();
    const fs::path compiler = bobc();
    if (files.empty() || compiler.empty()) {
        GTEST_SKIP() << "no bob checkout with a built bobc at " << BOB_TEST_ROOT;
    }
    std::size_t declarations = 0;
    for (const fs::path& file : files) {
        const std::string name = fs::relative(file, BOB_TEST_ROOT).generic_string();
        const json5::ParseResult tree = json5::parse(utf8ToWide(runBobc(compiler, L"--dump-ast=json", file, false)));
        ASSERT_NE(tree.root, nullptr) << name;
        std::vector<std::string> theirs;
        const std::string source = readBytes(file);
        bobDeclarations(tree.root.get(), source, theirs);
        std::vector<std::string> ours;
        ourDeclarations(bob::outline(utf8ToWide(source)), ours);
        std::sort(theirs.begin(), theirs.end());
        std::sort(ours.begin(), ours.end());
        std::vector<std::string> onlyTheirs;
        std::vector<std::string> onlyOurs;
        std::set_difference(theirs.begin(), theirs.end(), ours.begin(), ours.end(), std::back_inserter(onlyTheirs));
        std::set_difference(ours.begin(), ours.end(), theirs.begin(), theirs.end(), std::back_inserter(onlyOurs));
        std::string missing;
        for (const std::string& d : onlyTheirs) {
            missing += "\n  bob only: " + d;
        }
        for (const std::string& d : onlyOurs) {
            missing += "\n  outline only: " + d;
        }
        EXPECT_TRUE(missing.empty()) << name << missing;
        declarations += theirs.size();
    }
    std::printf("[ bob ] %zu declarations in %zu files compared with bobc --dump-ast=json\n", declarations, files.size());
}
