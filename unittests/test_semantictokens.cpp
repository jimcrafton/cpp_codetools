// Session::semanticTokens(): each kind and modifier on a fixture. Names are marked in the fixture by their text.

#include <gtest/gtest.h>

#include "cpptools/parser.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace cpptools;

namespace {

const char* const kKinds[] = { "namespace", "class", "enum", "enumerator", "alias", "tparam", "concept", "function", "method", "field",
                               "local", "param", "global", "macro", "label" };

// "field static readonly"
std::string said(const SemanticToken& token) {
    std::string text = kKinds[static_cast<std::size_t>(token.kind)];
    const char* const modifiers[] = { "decl", "readonly", "deprecated", "static", "virtual" };
    for (std::size_t i = 0; i < kSemanticModifierCount; ++i) {
        if ((token.modifiers & (1u << i)) != 0) {
            text += std::string(" ") + modifiers[i];
        }
    }
    return text;
}

struct Parsed {
    explicit Parsed(std::string content, const std::vector<std::string>& args = { "-std=c++20", "-xc++" }) : text(std::move(content)) {
        const ParseResult result = session.update("semantic_fixture.cpp", text, args);
        for (const Diagnostic& d : result.diagnostics) {
            EXPECT_LT(static_cast<int>(d.severity), static_cast<int>(Severity::Error)) << d.message << " at " << d.location.line;
        }
    }
    // What the name is where `context` stands in the text: the name is what follows '@' in it ("return @size_").
    std::string at(const std::string& context, const MacroPlaces& macros = {}) const {
        const std::size_t mark = context.find('@');
        const std::string plain = context.substr(0, mark) + context.substr(mark + 1);
        const std::size_t found = text.find(plain);
        if (found == std::string::npos) {
            return "not in the text: " + plain;
        }
        const std::size_t offset = found + mark;
        for (const SemanticToken& token : session.semanticTokens(0, text.size(), macros)) {
            if (token.offset == offset) {
                return said(token);
            }
        }
        return "";
    }
    std::string text;
    Session session;
};

const char* const kFixture = R"cpp(
namespace shapes {
class Shape {
public:
    explicit Shape(int size) : size_(size) {}
    virtual ~Shape() {}
    virtual int area() const { return size_; }
    static Shape make() { return Shape(kDefault); }
    void grow(int by) { size_ += by; again(); }
    void again() {}
    [[deprecated]] void old() {}
    static const int kDefault = 3;
    int size_ = 0;
};
class Box : public Shape {
public:
    using Shape::Shape;
    int area() const override { return Shape::area(); }
};
union Bits { int whole; };
enum class Color { Red, Green };
enum Plain { PlainOne };
typedef int Count;
using Name = const char*;
extern int total;
int total = 0;
const int kLimit = 5;
int twice(int value) { return value * 2; }
}
namespace sh = shapes;

template <typename T, int N, template <typename> class Holder>
struct Table {
    T cells[N];
    Holder<T> held;
    T first() const { return cells[0]; }
};
template <typename T> struct One { T it; };
template <typename T> concept Sized = sizeof(T) > 1;
template <Sized S> int sizeOf(S value) { return sizeof(S); }

int use(const shapes::Shape& shape, shapes::Shape* other) {
    shapes::Box box(2);
    const int here = box.area() + shape.area();
    static int calls = 0;
    calls += here;
    other->old();
    other->size_ = shapes::kLimit + shapes::total;
    shapes::Color color = shapes::Color::Red;
    if (color == shapes::Color::Green) goto done;
    shapes::Count count = shapes::twice(here) + shapes::PlainOne;
    Table<int, 4, One> table;
    table.first();
    auto fn = [count](int inner) { return inner + count; };
    struct Pair { int a; int b; };
    auto [left, right] = Pair{ 1, 2 };
    sizeOf(left + right + fn(3) + sh::Shape::kDefault + sh::Shape::make().area());
done:
    return calls;
}
)cpp";

}  // namespace

TEST(SemanticTokens, EachKindWhereItIsDeclaredAndUsed) {
    const Parsed file(kFixture);
    const std::vector<std::pair<std::string, std::string>> expected = {
        { "namespace @shapes {", "namespace decl" },
        { "namespace @sh =", "namespace decl" },
        { "sh = @shapes;", "namespace" },
        { "@shapes::Box box", "namespace" },
        { "class @Shape {", "class decl" },
        { "class Box : public @Shape", "class" },
        { "union @Bits", "class decl" },
        { "shapes::@Box box", "class" },
        { "enum class @Color", "enum decl" },
        { "shapes::@Color color", "enum" },
        { "{ @Red,", "enumerator decl" },
        { "Color::@Green)", "enumerator" },
        { "shapes::@PlainOne;", "enumerator" },
        { "typedef int @Count", "alias decl" },
        { "using @Name =", "alias decl" },
        { "shapes::@Count count", "alias" },
        { "template <typename @T, int N", "tparam decl" },
        { "int @N, template", "tparam decl" },
        { "class @Holder>", "tparam decl" },
        { "    @T cells", "tparam" },
        { "cells[@N]", "tparam" },
        { "    @Holder<T> held", "tparam" },
        { "concept @Sized =", "concept decl" },
        { "template <@Sized S>", "concept" },
        { "int @twice(", "function decl" },
        { "shapes::@twice(here)", "function" },
        { "int @sizeOf(", "function decl" },
        { "    @sizeOf(left", "function" },
        { "void @again() {}", "method decl" },
        { "by; @again();", "method" },
        { "explicit @Shape(int", "method decl" },
        { "table.@first()", "method readonly" },
        { "T @cells[", "field decl" },
        { "return @cells[0]", "field" },
        { "    int @size_ =", "field decl" },
        { ") : @size_(size)", "field" },
        { "other->@size_ =", "field" },
        { "size_(@size)", "param" },
        { "int @inner)", "param decl" },
        { "return @inner +", "param" },
        { "inner + @count", "local" },
        { "@calls += here", "local" },
        { "auto [@left,", "local decl" },
        { "sizeOf(@left +", "local" },
        { "int @total = 0", "global decl" },
        { "shapes::@total;", "global" },
        { "goto @done", "label" },
        { "@done:", "label decl" },
        { "auto @fn =", "local decl" },
        { "a@uto fn", "" },
    };
    for (const auto& [context, kind] : expected) {
        EXPECT_EQ(file.at(context), kind) << context;
    }
}

TEST(SemanticTokens, Modifiers) {
    const Parsed file(kFixture);
    EXPECT_EQ(file.at("virtual int @area() const"), "method decl readonly virtual");
    EXPECT_EQ(file.at("int @area() const override"), "method decl readonly virtual");
    EXPECT_EQ(file.at("box.@area()"), "method readonly virtual");
    EXPECT_EQ(file.at("virtual ~@Shape()"), "method decl virtual");
    EXPECT_EQ(file.at("static Shape @make()"), "method decl static");
    EXPECT_EQ(file.at("sh::Shape::@make()"), "method static");
    EXPECT_EQ(file.at("void @old()"), "method decl deprecated");
    EXPECT_EQ(file.at("other->@old()"), "method deprecated");
    EXPECT_EQ(file.at("const int @kDefault"), "field decl readonly static");
    EXPECT_EQ(file.at("sh::Shape::@kDefault"), "field readonly static");
    EXPECT_EQ(file.at("const int @kLimit"), "global decl readonly");
    EXPECT_EQ(file.at("const int @here"), "local decl readonly");
    EXPECT_EQ(file.at("calls += @here"), "local readonly");
    EXPECT_EQ(file.at("const shapes::Shape& @shape,"), "param decl readonly");
    EXPECT_EQ(file.at("shapes::Shape* @other)"), "param decl");
}

TEST(SemanticTokens, MacrosByPlaceOrName) {
    const Parsed file(R"cpp(
#define TWICE(x) ((x) * 2)
#define LIMIT 5
struct Item { int cost = 0; };
int total(const Item& item) {
    int limit = LIMIT;
    // LIMIT in a comment
    return TWICE(item.cost + limit);
}
)cpp");
    EXPECT_EQ(file.at("return @TWICE"), "") << "nothing says it is one";
    EXPECT_EQ(file.at("TWICE(@item.cost"), "param readonly") << "an argument";
    EXPECT_EQ(file.at("item.@cost"), "field");
    MacroPlaces named;
    named.names = { "TWICE", "LIMIT", "limit" };
    EXPECT_EQ(file.at("return @TWICE", named), "macro");
    EXPECT_EQ(file.at("limit = @LIMIT", named), "macro");
    EXPECT_EQ(file.at("+ @limit", named), "local") << "what it stands for goes first";
    EXPECT_EQ(file.at("// @LIMIT in", named), "");
    MacroPlaces placed;
    placed.at[file.text.find("TWICE(x)")] = true;
    placed.at[file.text.find("TWICE(item")] = false;
    EXPECT_EQ(file.at("#define @TWICE", placed), "macro decl");
    EXPECT_EQ(file.at("return @TWICE", placed), "macro");
    EXPECT_EQ(file.at("limit = @LIMIT", placed), "");
}

TEST(SemanticTokens, TheBodyOfAMacroMadeFunctionHasThem) {
    const Parsed file(R"cpp(
#define CASE(name) struct name##_Case { void run(); }; void name##_Case::run()
struct Item { int cost = 0; };
CASE(first) {
    Item item;
    item.cost = 2;
}
)cpp");
    EXPECT_EQ(file.at("    @Item item;"), "class");
    EXPECT_EQ(file.at("Item @item;"), "local decl");
    EXPECT_EQ(file.at("item.@cost ="), "field");
}

TEST(SemanticTokens, ATypedefBehindAUsingDeclaration) {
    const Parsed file(R"cpp(
typedef unsigned long long size_t;
namespace lib { using ::size_t; }
lib::size_t length(const lib::size_t* from);
template <typename T> struct Holder { T it; };
Holder<lib::size_t> held;
)cpp");
    EXPECT_EQ(file.at("Holder<lib::@size_t>"), "alias");
    EXPECT_EQ(file.at("lib::@size_t length"), "alias");
    EXPECT_EQ(file.at("lib::@size_t* from"), "alias");
}

TEST(SemanticTokens, AStretchHasWhatTheWholeHasThere) {
    const Parsed file(kFixture);
    const std::vector<SemanticToken> all = file.session.semanticTokens(0, file.text.size());
    ASSERT_GT(all.size(), 100u);
    for (std::size_t step : { std::size_t(37), std::size_t(400) }) {
        std::vector<SemanticToken> joined;
        for (std::size_t from = 0; from < file.text.size(); from += step) {
            const std::vector<SemanticToken> some = file.session.semanticTokens(from, from + step);
            joined.insert(joined.end(), some.begin(), some.end());
        }
        // Without the ones only told by a type met elsewhere, which this fixture has none of.
        ASSERT_EQ(joined.size(), all.size());
        for (std::size_t i = 0; i < all.size(); ++i) {
            EXPECT_EQ(joined[i].offset, all[i].offset);
            EXPECT_EQ(said(joined[i]), said(all[i])) << file.text.substr(all[i].offset, all[i].length);
        }
    }
    EXPECT_TRUE(Session().semanticTokens(0, 10).empty()) << "nothing parsed";
}
