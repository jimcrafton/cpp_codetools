// Golden tests for the member edits (docs/class-view-plan.md §5.1, CL-3b): a fixture in, the exact text out.

#include <gtest/gtest.h>

#include "cpptools_codegen/classbody.h"
#include "cpptools_codegen/memberedits.h"

#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

using namespace cpptools_codegen;

namespace {

const char* kHeader =
    "#pragma once\n"
    "\n"
    "class Canvas;\n"
    "\n"
    "class Shape {\n"
    "public:\n"
    "    // Draws it.\n"
    "    virtual void draw(Canvas& canvas) const = 0;\n"
    "    int area() const;\n"
    "    Shape* shapeAt(int x, int y);  // hit test\n"
    "\n"
    "protected:\n"
    "    void touch();\n"
    "\n"
    "private:\n"
    "    int size_ = 0;\n"
    "    int count_;\n"
    "};\n";

const char* kSource =
    "#include \"shape.h\"\n"
    "\n"
    "int Shape::area() const\n"
    "{\n"
    "    return size_ * size_;\n"
    "}\n"
    "\n"
    "Shape* Shape::shapeAt(int x, int y)\n"
    "{\n"
    "    return this;\n"
    "}\n"
    "\n"
    "void Shape::touch()\n"
    "{\n"
    "    ++count_;\n"
    "}\n";

MemberEditFiles files(const std::string& header = kHeader, const std::string& source = kSource) {
    MemberEditFiles f;
    f.header = header;
    f.source = source;
    f.sourcePath = "shape.cpp";
    return f;
}

ClassTarget shape() {
    ClassTarget c;
    c.name = "Shape";
    c.line = 5;
    c.qualifiedName = "Shape";
    return c;
}

MemberTarget member(const std::string& name, std::size_t line, bool isMethod, std::size_t definitionLine = 0) {
    MemberTarget m;
    m.owner = shape();
    m.name = name;
    m.line = line;
    m.isMethod = isMethod;
    m.definitionLine = definitionLine;
    return m;
}

MemberTarget draw() { return member("draw", 8, true); }
MemberTarget area() { return member("area", 9, true, 3); }
MemberTarget shapeAt() { return member("shapeAt", 10, true, 8); }
MemberTarget touch() { return member("touch", 13, true, 13); }
MemberTarget size() { return member("size_", 16, false); }
MemberTarget count() { return member("count_", 17, false); }

DefinitionPlace afterTouch() {
    DefinitionPlace p;
    p.afterName = "touch";
    p.afterLine = 13;
    return p;
}

// kHeader with `from` replaced by `to` (each must be there once).
std::string with(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    EXPECT_NE(at, std::string::npos) << from;
    EXPECT_EQ(text.find(from, at + 1), std::string::npos) << from;
    if (at != std::string::npos) {
        text.replace(at, from.size(), to);
    }
    return text;
}

}  // namespace

TEST(ClassBody, FindsMembersLabelsAndWhatIsAttached) {
    const ClassBody body = scanClass(kHeader, "Shape");
    ASSERT_TRUE(body.found);
    ASSERT_EQ(body.items.size(), 9u);
    EXPECT_EQ(body.items[1].name, "draw");
    EXPECT_EQ(body.items[1].kind, ClassItem::Kind::Method);
    EXPECT_EQ(body.items[1].access, MemberAccess::Public);
    EXPECT_EQ(std::string(kHeader).substr(body.items[1].lineStart, body.items[1].lineEnd - body.items[1].lineStart),
              "    // Draws it.\n    virtual void draw(Canvas& canvas) const = 0;\n");
    EXPECT_EQ(body.items[3].name, "shapeAt");
    EXPECT_EQ(std::string(kHeader).substr(body.items[3].lineStart, body.items[3].lineEnd - body.items[3].lineStart),
              "    Shape* shapeAt(int x, int y);  // hit test\n");
    EXPECT_EQ(body.items[5].name, "touch");
    EXPECT_EQ(body.items[5].access, MemberAccess::Protected);
    EXPECT_EQ(body.items[7].kind, ClassItem::Kind::Field);
    EXPECT_EQ(body.items[7].name, "size_");
    EXPECT_EQ(body.items[7].line, 16u);
    EXPECT_EQ(body.memberIndent, "    ");
    EXPECT_EQ(body.labelIndent, "");
}

TEST(ClassBody, ReadsTheHarderDeclarations) {
    const std::string text =
        "struct S {\n"
        "    std::map<int, std::vector<int>> m_, n_;\n"
        "    void (*callback_)(int) = nullptr;\n"
        "    S() : a_(1), b_{2} { }\n"
        "    bool operator==(const S& o) const;\n"
        "    explicit operator bool() const { return true; }\n"
        "    template <typename T> T get() const;\n"
        "    friend class Builder;\n"
        "    Q_OBJECT_LIKE\n"
        "    enum class Mode { A, B };\n"
        "    std::function<void(int)> onClick;\n"
        "    int bits_ : 3;\n"
        "    ~S();\n"
        "};\n";
    const ClassBody body = scanClass(text, "S");
    ASSERT_TRUE(body.found);
    std::vector<std::string> names;
    for (const ClassItem& item : body.items) {
        names.push_back(item.name + (item.kind == ClassItem::Kind::Method ? "()" : item.kind == ClassItem::Kind::Field ? "" : "?"));
    }
    const std::vector<std::string> expected = { "m_", "callback_", "S()", "operator==()", "operator bool()", "get()",
                                                "Builder?", "Q_OBJECT_LIKE?", "?", "onClick", "bits_", "~S()" };
    EXPECT_EQ(names, expected);
    EXPECT_EQ(body.items[0].names, (std::vector<std::string>{ "m_", "n_" }));
    EXPECT_TRUE(body.items[2].hasBody);
    EXPECT_TRUE(body.items[6].isFriend);
    EXPECT_EQ(body.implicitAccess(), MemberAccess::Public);
}

// --- access (§5.2) ---------------------------------------------------------------------------------------------------

TEST(MemberEdits, AMethodMadePrivateMovesToTheEndOfThePrivateSection) {
    const MemberEditResult r = planChangeAccess(files(), shapeAt(), MemberAccess::Private);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(with(kHeader, "    Shape* shapeAt(int x, int y);  // hit test\n", ""),
                             "    int count_;\n", "    int count_;\n    Shape* shapeAt(int x, int y);  // hit test\n"));
    EXPECT_FALSE(r.sourceChanged) << "the definition doesn't repeat the access";
}

TEST(MemberEdits, AMethodLeavingItsSectionEmptyTakesTheLabelAndABlankLine) {
    const MemberEditResult r = planChangeAccess(files(), touch(), MemberAccess::Public);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header,
              "#pragma once\n\nclass Canvas;\n\nclass Shape {\npublic:\n    // Draws it.\n"
              "    virtual void draw(Canvas& canvas) const = 0;\n    int area() const;\n"
              "    Shape* shapeAt(int x, int y);  // hit test\n    void touch();\n\nprivate:\n    int size_ = 0;\n"
              "    int count_;\n};\n");
}

TEST(MemberEdits, AMethodGoesToANewSectionWhenThereIsNone) {
    const std::string header = "struct P {\n    int x() const;\n    int y() const;\n};\n";
    MemberTarget y = member("y", 3, true);
    y.owner.name = "P";
    y.owner.line = 1;
    const MemberEditResult r = planChangeAccess(files(header, ""), y, MemberAccess::Private);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, "struct P {\n    int x() const;\nprivate:\n    int y() const;\n};\n");
}

TEST(MemberEdits, AFieldMadePublicKeepsItsPlaceWithLabelsAroundIt) {
    const MemberEditResult r = planChangeAccess(files(), size(), MemberAccess::Public);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "private:\n    int size_ = 0;\n    int count_;\n",
                             "public:\n    int size_ = 0;\nprivate:\n    int count_;\n"));
}

TEST(MemberEdits, TheLastFieldGetsALabelBeforeItOnly) {
    const MemberEditResult r = planChangeAccess(files(), count(), MemberAccess::Protected);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int count_;\n", "protected:\n    int count_;\n"));
}

TEST(MemberEdits, AFieldMovedWithShiftGoesToTheSectionsEnd) {
    const MemberEditResult r = planChangeAccess(files(), count(), MemberAccess::Public, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(with(kHeader, "    int count_;\n", ""), "  // hit test\n", "  // hit test\n    int count_;\n"));
}

TEST(MemberEdits, AlreadyThereAndSharedDeclarationsAreRefused) {
    EXPECT_EQ(planChangeAccess(files(), area(), MemberAccess::Public).error, "'area' is already public");
    const std::string header = "class Q {\n    int a_, b_;\n};\n";
    MemberTarget a = member("a_", 2, false);
    a.owner.name = "Q";
    a.owner.line = 1;
    const MemberEditResult r = planChangeAccess(files(header, ""), a, MemberAccess::Public);
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.error.find("split the declaration"), std::string::npos) << r.error;
    EXPECT_EQ(r.header, header);
}

TEST(MemberEdits, AMacroLineAndAttributesAboveMoveWithIt) {
    const std::string header =
        "class W {\npublic:\n    DEPRECATED_SOON\n    [[nodiscard]] int old() const;\n    int fresh() const;\nprivate:\n    int x_;\n};\n";
    MemberTarget old = member("old", 4, true);
    old.owner.name = "W";
    old.owner.line = 1;
    const MemberEditResult r = planChangeAccess(files(header, ""), old, MemberAccess::Private);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header,
              "class W {\npublic:\n    int fresh() const;\nprivate:\n    int x_;\n    DEPRECATED_SOON\n    [[nodiscard]] int old() const;\n};\n");
}

TEST(MemberEdits, CrlfFilesGetCrlfLines) {
    std::string crlf;
    for (char c : std::string(kHeader)) {
        crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
    }
    const MemberEditResult r = planChangeAccess(files(crlf, ""), size(), MemberAccess::Public);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(crlf, "private:\r\n    int size_ = 0;\r\n", "public:\r\n    int size_ = 0;\r\nprivate:\r\n"));
}

// --- order ------------------------------------------------------------------------------------------------------------

TEST(MemberEdits, ReorderMovesTheMemberWithItsComment) {
    MemberEditResult r = planMoveMember(files(), count(), size(), false);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int size_ = 0;\n    int count_;\n", "    int count_;\n    int size_ = 0;\n"));

    r = planMoveMember(files(), draw(), area(), true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    // Draws it.\n    virtual void draw(Canvas& canvas) const = 0;\n    int area() const;\n",
                             "    int area() const;\n    // Draws it.\n    virtual void draw(Canvas& canvas) const = 0;\n"));

    EXPECT_FALSE(planMoveMember(files(), touch(), area(), true).ok) << "another band: that is an access change";
}

// --- toggles ----------------------------------------------------------------------------------------------------------

TEST(MemberEdits, ConstIsToggledOnTheDeclarationAndTheDefinition) {
    MemberEditResult r = planToggle(files(), area(), MethodToggle::Const, false);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "int area() const;", "int area();"));
    EXPECT_EQ(r.source, with(kSource, "int Shape::area() const\n", "int Shape::area()\n"));

    r = planToggle(files(), shapeAt(), MethodToggle::Const, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "shapeAt(int x, int y);", "shapeAt(int x, int y) const;"));
    EXPECT_EQ(r.source, with(kSource, "Shape::shapeAt(int x, int y)\n", "Shape::shapeAt(int x, int y) const\n"));
}

TEST(MemberEdits, VirtualStaticAndOverrideAreWrittenWhereCppWantsThem) {
    MemberEditResult r = planToggle(files(), area(), MethodToggle::Virtual, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int area() const;", "    virtual int area() const;"));
    EXPECT_FALSE(r.sourceChanged);

    r = planToggle(files(), area(), MethodToggle::Static, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int area() const;", "    static int area();")) << "a static method loses const";
    EXPECT_EQ(r.source, with(kSource, "int Shape::area() const\n", "int Shape::area()\n"));

    r = planToggle(files(), draw(), MethodToggle::Override, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "draw(Canvas& canvas) const = 0;", "draw(Canvas& canvas) const override = 0;"));

    EXPECT_EQ(planToggle(files(), draw(), MethodToggle::Virtual, false).error, "'draw' is pure (= 0): turn that off first");
    EXPECT_EQ(planToggle(files(), draw(), MethodToggle::Static, true).error, "a virtual method can't be static");
}

TEST(MemberEdits, PureOnAddsVirtualAndPureOffAddsADefinition) {
    MemberEditResult r = planToggle(files(), area(), MethodToggle::Pure, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int area() const;", "    virtual int area() const = 0;"));

    r = planToggle(files(), draw(), MethodToggle::Pure, false, afterTouch());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "draw(Canvas& canvas) const = 0;", "draw(Canvas& canvas) const;"));
    EXPECT_EQ(r.source, std::string(kSource) + "\nvoid Shape::draw(Canvas& canvas) const\n{\n}\n");
}

// --- initializer, comment ---------------------------------------------------------------------------------------------

TEST(MemberEdits, InitializersAreSetReplacedAndRemoved) {
    MemberEditResult r = planInitializer(files(), count(), "0");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "int count_;", "int count_ = 0;"));
    r = planInitializer(files(), size(), "{4}");
    EXPECT_EQ(r.header, with(kHeader, "int size_ = 0;", "int size_{4};"));
    r = planInitializer(files(), size(), "= 7");
    EXPECT_EQ(r.header, with(kHeader, "int size_ = 0;", "int size_ = 7;"));
    r = planInitializer(files(), size(), "");
    EXPECT_EQ(r.header, with(kHeader, "int size_ = 0;", "int size_;"));
    EXPECT_FALSE(planInitializer(files(), count(), "").ok);
}

TEST(MemberEdits, TheCommentAboveIsReadAndWritten) {
    EXPECT_EQ(docCommentOf(kHeader, draw()), "Draws it.");
    EXPECT_EQ(docCommentOf(kHeader, area()), "");
    MemberEditResult r = planDocComment(files(), area(), "Its area.\nIn pixels.");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int area() const;", "    // Its area.\n    // In pixels.\n    int area() const;"));
    r = planDocComment(files(), draw(), "");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    // Draws it.\n", ""));
}

// --- add, delete ------------------------------------------------------------------------------------------------------

TEST(MemberEdits, AddFieldAndAddMethodGoAtTheirSectionsEnd) {
    MemberEditResult r = planAddField(files(), shape(), MemberAccess::Public, "bool visible_ = true");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "  // hit test\n", "  // hit test\n    bool visible_ = true;\n"));
    EXPECT_FALSE(planAddField(files(), shape(), MemberAccess::Public, "int size_").ok) << "the name is taken";

    r = planAddMethod(files(), shape(), MemberAccess::Private, "void grow(int by)", afterTouch());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int count_;\n", "    int count_;\n    void grow(int by);\n"));
    EXPECT_EQ(r.source, std::string(kSource) + "\nvoid Shape::grow(int by)\n{\n}\n");

    r = planAddMethod(files(), shape(), MemberAccess::Protected, "virtual bool hits(int x, int y = 0) const;", afterTouch());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    void touch();\n", "    void touch();\n    virtual bool hits(int x, int y = 0) const;\n"));
    EXPECT_EQ(r.source, std::string(kSource) + "\nbool Shape::hits(int x, int y) const\n{\n    return {};\n}\n")
        << "the definition drops virtual and the default";
}

TEST(MemberEdits, DeleteTakesTheDeclarationAndTheDefinition) {
    MemberEditResult r = planDeleteMember(files(), shapeAt());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    Shape* shapeAt(int x, int y);  // hit test\n", ""));
    EXPECT_EQ(r.source, with(kSource, "Shape* Shape::shapeAt(int x, int y)\n{\n    return this;\n}\n\n", ""));

    r = planDeleteMember(files(), touch());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "\nprotected:\n    void touch();\n", ""));
    EXPECT_EQ(r.source, with(kSource, "\nvoid Shape::touch()\n{\n    ++count_;\n}\n", ""));

    r = planDeleteMember(files(), size());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kHeader, "    int size_ = 0;\n", ""));
    EXPECT_FALSE(r.sourceChanged);
}

// --- implement, override ----------------------------------------------------------------------------------------------

namespace {

const char* kCircleHeader =
    "class Base {\n"
    "public:\n"
    "    virtual ~Base();\n"
    "    virtual void draw(int scale) const = 0;\n"
    "    virtual int size() const;\n"
    "protected:\n"
    "    virtual void onMove(int, bool force = false);\n"
    "};\n"
    "\n"
    "class Circle : public Base {\n"
    "public:\n"
    "    void reset();\n"
    "    int radius() const;\n"
    "};\n";

MemberTarget inClass(const std::string& cls, std::size_t classLine, const std::string& name, std::size_t line) {
    MemberTarget m;
    m.owner.name = cls;
    m.owner.line = classLine;
    m.owner.qualifiedName = cls;
    m.name = name;
    m.line = line;
    m.isMethod = true;
    return m;
}

}  // namespace

TEST(MemberEdits, ImplementWritesEmptyDefinitions) {
    MemberEditFiles f = files(kCircleHeader, "#include \"circle.h\"\n");
    const MemberEditResult r = planImplement(f, { inClass("Circle", 10, "reset", 12), inClass("Circle", 10, "radius", 13) });
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.headerChanged);
    EXPECT_EQ(r.source, "#include \"circle.h\"\n\nvoid Circle::reset()\n{\n}\n\nint Circle::radius() const\n{\n    return {};\n}\n");
}

TEST(MemberEdits, OverrideWritesDeclarationsAndDefinitionsThatCallTheBase) {
    std::vector<BaseMethod> bases;
    for (const auto& m : { std::make_pair("draw", 4), std::make_pair("size", 5), std::make_pair("onMove", 7) }) {
        BaseMethod b;
        b.declaration = memberDeclaration(kCircleHeader, inClass("Base", 1, m.first, static_cast<std::size_t>(m.second)));
        b.baseQualifier = "Base";
        b.isPure = std::string(m.first) == "draw";
        b.access = std::string(m.first) == "onMove" ? MemberAccess::Protected : MemberAccess::Public;
        bases.push_back(b);
    }
    EXPECT_EQ(bases[0].declaration, "virtual void draw(int scale) const = 0");
    ClassTarget circle;
    circle.name = "Circle";
    circle.line = 10;
    circle.qualifiedName = "Circle";
    const MemberEditResult r = planOverride(files(kCircleHeader, "#include \"circle.h\"\n"), circle, bases);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kCircleHeader, "    int radius() const;\n};\n",
                             "    int radius() const;\n    void draw(int scale) const override;\n    int size() const override;\n"
                             "protected:\n    void onMove(int, bool force = false) override;\n};\n"));
    EXPECT_EQ(r.source,
              "#include \"circle.h\"\n\nvoid Circle::draw(int scale) const\n{\n}\n\nint Circle::size() const\n{\n"
              "    return Base::size();\n}\n\nvoid Circle::onMove(int arg1, bool force)\n{\n    Base::onMove(arg1, force);\n}\n");
}

// --- reading --------------------------------------------------------------------------------------------------------

TEST(MemberEdits, AccessFriendsAndFieldOrderAreReadFromTheText) {
    MemberAccess access = MemberAccess::Public;
    ASSERT_TRUE(memberAccessNow(kHeader, touch(), access));
    EXPECT_EQ(access, MemberAccess::Protected);
    EXPECT_EQ(fieldOrder(kHeader, shape()), (std::vector<std::string>{ "size_", "count_" }));
    EXPECT_EQ(friendsOf("class A {\n    friend class B;\n    friend void f(A&);\n};\n", ClassTarget{ "A", 1, "A" }),
              (std::vector<std::string>{ "B", "f" }));
}

TEST(MemberEdits, OneReplacementCoversTheChange) {
    const TextReplacement r = replacementBetween("abcXYZdef", "abc12def");
    EXPECT_EQ(r.offset, 3u);
    EXPECT_EQ(r.length, 3u);
    EXPECT_EQ(r.text, "12");
}

// Only the lines an edit writes are formatted, with the .clang-format above the file.
TEST(MemberEdits, WrittenLinesFollowTheProjectsClangFormat) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("memberedits_format_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    std::ofstream(dir / ".clang-format") << "BasedOnStyle: LLVM\nIndentWidth: 4\nAccessModifierOffset: -4\n";
    const std::string header = "class Shape {\npublic:\n    int    sloppy_;\n};\n";
    MemberEditFiles f;
    f.headerPath = (dir / "shape.h").string();
    f.header = header;
    const MemberEditResult r = planAddField(f, ClassTarget{ "Shape", 1, "Shape" }, MemberAccess::Public, "int   *  tidy_ =  0");
    fs::remove_all(dir);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, "class Shape {\npublic:\n    int    sloppy_;\n    int *tidy_ = 0;\n};\n") << "the old line stays as it was";
}

// --- templates (CL-3d item 1): a template's definitions go in the header -----------------------------------------

namespace {

const char* kBoxHeader =
    "#pragma once\n"
    "\n"
    "template <typename T>\n"
    "class Box : public Holder<T> {\n"
    "public:\n"
    "    const T& get() const;\n"
    "    void clear();\n"
    "    void put(const T& v) override;\n"
    "\n"
    "private:\n"
    "    T value_;\n"
    "};\n"
    "\n"
    "template <typename T>\n"
    "const T& Box<T>::get() const\n"
    "{\n"
    "    return value_;\n"
    "}\n";

// A box.cpp beside it, which a template's definitions must not go into.
const char* kBoxSource = "#include \"box.h\"\n";

MemberEditFiles boxFiles(const std::string& header = kBoxHeader) {
    MemberEditFiles f;
    f.headerPath = "box.h";
    f.header = header;
    f.sourcePath = "box.cpp";
    f.source = kBoxSource;
    return f;
}

ClassTarget box() {
    ClassTarget c;
    c.name = "Box";
    c.line = 4;
    c.qualifiedName = "Box";
    return c;
}

MemberTarget boxMember(const std::string& name, std::size_t line) {
    MemberTarget m;
    m.owner = box();
    m.name = name;
    m.line = line;
    m.isMethod = true;
    return m;
}

// kBoxHeader without its out-of-line definition.
std::string boxWithoutDefinitions() {
    std::string h = kBoxHeader;
    return h.substr(0, h.find("};\n") + 3);
}

}  // namespace

TEST(TemplateDefinitions, TheClassTemplateHeadAndItsArgumentsAreRead) {
    const ClassBody body = scanClass(kBoxHeader, "Box");
    ASSERT_TRUE(body.found);
    EXPECT_EQ(body.templateHead, "template <typename T>");
    EXPECT_EQ(body.templateArguments, "<T>");
    EXPECT_EQ(templateArgumentsOf("template <typename T, int N = 4, class... Ts>"), "<T, N, Ts...>");
    EXPECT_EQ(templateArgumentsOf("template <template <class> class C, typename U = std::vector<int>>"), "<C, U>");
    EXPECT_EQ(scanClass(kHeader, "Shape").templateHead, "");
    const FunctionDefinition last = lastDefinitionAfter(kBoxHeader, body, "Box");
    ASSERT_TRUE(last.found);
    EXPECT_EQ(std::string(kBoxHeader).substr(last.qualifierBegin, last.nameBegin - last.qualifierBegin), "Box<T>::");
}

TEST(TemplateDefinitions, AddMethodOnAClassTemplateDefinesItAfterTheClassNotInTheCpp) {
    const MemberEditResult r = planAddMethod(boxFiles(), box(), MemberAccess::Public, "void set(const T& v)");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged) << r.source;
    EXPECT_EQ(r.header, with(with(kBoxHeader, "    void put(const T& v) override;\n",
                                  "    void put(const T& v) override;\n    void set(const T& v);\n"),
                             "    return value_;\n}\n", "    return value_;\n}\n\ntemplate <typename T>\nvoid Box<T>::set(const T& v)\n{\n}\n"));
}

TEST(TemplateDefinitions, AddMethodOnAClassTemplateWithNoDefinitionsAfterItDefinesItInTheClass) {
    const std::string h = boxWithoutDefinitions();
    const MemberEditResult r = planAddMethod(boxFiles(h), box(), MemberAccess::Public, "int size() const");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, with(h, "    void put(const T& v) override;\n",
                             "    void put(const T& v) override;\n    int size() const { return {}; }\n"));
}

TEST(TemplateDefinitions, ImplementOnAClassTemplateWritesAfterTheClassOrInIt) {
    MemberEditResult r = planImplement(boxFiles(), { boxMember("clear", 7) });
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, std::string(kBoxHeader) + "\ntemplate <typename T>\nvoid Box<T>::clear()\n{\n}\n");

    const std::string h = boxWithoutDefinitions();
    r = planImplement(boxFiles(h), { boxMember("clear", 7) });
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, with(h, "    void clear();\n", "    void clear() {}\n"));
}

TEST(TemplateDefinitions, AMemberTemplateInAnOrdinaryClassIsDefinedInTheHeader) {
    // Shape has a .cpp and no definitions after the class: the member template is defined in the class.
    const MemberEditResult r = planAddMethod(files(), shape(), MemberAccess::Public, "template <class U> void visit(U& u)", afterTouch());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged) << r.source;
    EXPECT_EQ(r.header, with(kHeader, "  // hit test\n", "  // hit test\n    template <class U>\n    void visit(U& u) {}\n"));
}

TEST(TemplateDefinitions, AMemberTemplateInAClassTemplateGetsBothHeads) {
    const MemberEditResult r = planAddMethod(boxFiles(), box(), MemberAccess::Public, "template <class U> void visit(U& u)");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header,
              with(with(kBoxHeader, "    void put(const T& v) override;\n",
                        "    void put(const T& v) override;\n    template <class U>\n    void visit(U& u);\n"),
                   "    return value_;\n}\n",
                   "    return value_;\n}\n\ntemplate <typename T>\ntemplate <class U>\nvoid Box<T>::visit(U& u)\n{\n}\n"));
}

TEST(TemplateDefinitions, OverrideInAClassTemplateDerivingFromATemplateBase) {
    BaseMethod b;
    b.declaration = "virtual void reset(int to)";
    b.baseQualifier = "Holder<T>";
    b.access = MemberAccess::Public;
    const MemberEditResult r = planOverride(boxFiles(), box(), { b });
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header,
              with(with(kBoxHeader, "    void put(const T& v) override;\n",
                        "    void put(const T& v) override;\n    void reset(int to) override;\n"),
                   "    return value_;\n}\n",
                   "    return value_;\n}\n\ntemplate <typename T>\nvoid Box<T>::reset(int to)\n{\n    Holder<T>::reset(to);\n}\n"));
}

TEST(TemplateDefinitions, PureOffOnAClassTemplateDefinesItAfterTheClass) {
    const std::string h = with(kBoxHeader, "    void clear();\n", "    virtual void clear() = 0;\n");
    const MemberEditResult r = planToggle(boxFiles(h), boxMember("clear", 7), MethodToggle::Pure, false);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, with(h, "    virtual void clear() = 0;\n", "    virtual void clear();\n") +
                            "\ntemplate <typename T>\nvoid Box<T>::clear()\n{\n}\n");
}

TEST(TemplateDefinitions, ABaseIsReadAsTheBaseListWritesIt) {
    EXPECT_EQ(baseAsWritten(kBoxHeader, box(), "Holder"), "Holder<T>");
    EXPECT_EQ(baseAsWritten(kBoxHeader, box(), "geo::Holder"), "Holder<T>");
    EXPECT_EQ(baseAsWritten(kBoxHeader, box(), "Other"), "");
    EXPECT_EQ(baseAsWritten("class C : public ns::Base<std::vector<int>>, Mixin {};\n", ClassTarget{ "C", 1, "C" }, "ns::Base"),
              "ns::Base<std::vector<int>>");
}

// A template's definition after the class in the header follows its declaration.
MemberTarget boxGet() {
    MemberTarget m = boxMember("get", 5);
    m.isMethod = true;
    m.headerDefinitionLine = 14;
    return m;
}

TEST(TemplateDefinitions, ChangeSignatureRewritesTheDefinitionAfterTheClass) {
    SignatureParameter p;
    p.declaration = "int at";
    const MemberEditResult r = planSignature(boxFiles(), boxGet(), { p });
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, with(with(kBoxHeader, "    const T& get() const;\n", "    const T& get(int at) const;\n"),
                             "const T& Box<T>::get() const\n", "const T& Box<T>::get(int at) const\n"));
}

TEST(TemplateDefinitions, ConstOffChangesTheDefinitionAfterTheClassToo) {
    const MemberEditResult r = planToggle(boxFiles(), boxGet(), MethodToggle::Const, false);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, with(with(kBoxHeader, "    const T& get() const;\n", "    const T& get();\n"),
                             "const T& Box<T>::get() const\n", "const T& Box<T>::get()\n"));
}

TEST(TemplateDefinitions, DeleteTakesTheDefinitionAfterTheClass) {
    const MemberEditResult r = planDeleteMember(boxFiles(), boxGet());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_EQ(r.header, boxWithoutDefinitions().replace(boxWithoutDefinitions().find("    const T& get() const;\n"), 26, ""));
}

// --- CL-3d: templates, new classes, parameters ---

const char* kRingHeader =
    "#pragma once\n"
    "\n"
    "#include <string>\n"
    "\n"
    "namespace geo {\n"
    "\n"
    "class Circle {\n"
    "public:\n"
    "    double area() const;\n"
    "    void scale(double factor, bool snap = false);\n"
    "\n"
    "private:\n"
    "    double r_ = 1.0;\n"
    "};\n"
    "\n"
    "}  // namespace geo\n";

const char* kRingSource =
    "#include \"circle.h\"\n"
    "\n"
    "#include <cmath>\n"
    "\n"
    "namespace geo {\n"
    "\n"
    "double Circle::area() const\n"
    "{\n"
    "    return 3.14 * r_ * r_;\n"
    "}\n"
    "\n"
    "void Circle::scale(double factor, bool snap)\n"
    "{\n"
    "    r_ *= factor;\n"
    "}\n"
    "\n"
    "}  // namespace geo\n";

MemberEditFiles ringFiles(const std::string& header = kRingHeader, const std::string& source = kRingSource) {
    MemberEditFiles f;
    f.headerPath = "circle.h";
    f.header = header;
    f.sourcePath = "circle.cpp";
    f.source = source;
    return f;
}

ClassTarget ring() {
    ClassTarget c;
    c.name = "Circle";
    c.line = 7;
    c.qualifiedName = "geo::Circle";
    return c;
}

MemberTarget ringMethod(const std::string& name, std::size_t line, std::size_t definitionLine) {
    MemberTarget m;
    m.owner = ring();
    m.name = name;
    m.line = line;
    m.isMethod = true;
    m.definitionLine = definitionLine;
    return m;
}

const char* kRingTemplate =
    "#pragma once\n"
    "\n"
    "#include <string>\n"
    "#include <cmath>\n"
    "\n"
    "namespace geo {\n"
    "\n"
    "template <typename T>\n"
    "class Circle {\n"
    "public:\n"
    "    double area() const;\n"
    "    void scale(double factor, bool snap = false);\n"
    "\n"
    "private:\n"
    "    double r_ = 1.0;\n"
    "};\n"
    "\n"
    "template <typename T>\n"
    "double Circle<T>::area() const\n"
    "{\n"
    "    return 3.14 * r_ * r_;\n"
    "}\n"
    "\n"
    "template <typename T>\n"
    "void Circle<T>::scale(double factor, bool snap)\n"
    "{\n"
    "    r_ *= factor;\n"
    "}\n"
    "\n"
    "}  // namespace geo\n";

const char* kRingSourceEmptied =
    "#include \"circle.h\"\n"
    "\n"
    "#include <cmath>\n"
    "\n"
    "namespace geo {\n"
    "\n"
    "}  // namespace geo\n";

TEST(TemplateEdits, MakingAClassATemplateMovesItsDefinitionsIntoTheHeader) {
    const MemberEditResult r = planMakeTemplate(ringFiles(), ring(), "typename T");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, kRingTemplate);
    EXPECT_EQ(r.source, kRingSourceEmptied);
    EXPECT_TRUE(r.sourceEmptied);
    EXPECT_FALSE(planMakeTemplate(ringFiles(kRingTemplate, kRingSourceEmptied), ring(), "typename U").ok) << "already one";
}

TEST(TemplateEdits, ASourceWithOtherCodeIsNotEmptied) {
    const std::string source = std::string(kRingSource) + "\nstatic int helper() { return 1; }\n";
    const MemberEditResult r = planMakeTemplate(ringFiles(kRingHeader, source), ring(), "typename T");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.sourceEmptied);
}

TEST(TemplateEdits, AnotherParameterGoesInTheHeadAndEveryDefinition) {
    ClassTarget owner = ring();
    owner.line = 9;
    const MemberEditResult r = planAddTemplateParameter(ringFiles(kRingTemplate, kRingSourceEmptied), owner, "int N = 4");
    ASSERT_TRUE(r.ok) << r.error;
    std::string want = kRingTemplate;
    want = with(want, "template <typename T>\nclass", "template <typename T, int N = 4>\nclass");
    want = with(want, "template <typename T>\ndouble Circle<T>::", "template <typename T, int N>\ndouble Circle<T, N>::");
    want = with(want, "template <typename T>\nvoid Circle<T>::", "template <typename T, int N>\nvoid Circle<T, N>::");
    EXPECT_EQ(r.header, want);
    EXPECT_FALSE(r.sourceChanged);
    EXPECT_FALSE(planAddTemplateParameter(ringFiles(kRingTemplate, kRingSourceEmptied), owner, "typename T").ok);
}

TEST(TemplateEdits, AParameterIsRenamedInTheClassAndItsDefinitions) {
    std::string h = kBoxHeader;
    const MemberEditResult r = planRenameTemplateParameter(boxFiles(), box(), "T", "Item");
    ASSERT_TRUE(r.ok) << r.error;
    std::string want = h;
    for (std::size_t at = want.find("T"); at != std::string::npos; at = want.find("T", at + 1)) {
        const bool before = at == 0 || !(std::isalnum(static_cast<unsigned char>(want[at - 1])) || want[at - 1] == '_');
        const bool after = at + 1 >= want.size() || !(std::isalnum(static_cast<unsigned char>(want[at + 1])) || want[at + 1] == '_');
        if (before && after) {
            want.replace(at, 1, "Item");
        }
    }
    EXPECT_EQ(r.header, want);
    EXPECT_FALSE(planRenameTemplateParameter(boxFiles(), box(), "T", "value_").ok) << "a member's name";
    EXPECT_EQ(planRenameTemplateParameter(boxFiles(), box(), "T", "2x").error, "'2x' isn't a C++ name.");
}

TEST(TemplateEdits, NotATemplateMovesTheDefinitionsBackToANewCpp) {
    ClassTarget owner = ring();
    owner.line = 9;
    // A template whose members don't use T.
    MemberEditFiles files = ringFiles(kRingTemplate, std::string());
    files.sourcePath = "circle.cpp";
    const MemberEditResult r = planRemoveTemplate(files, owner, "circle.h", "geo");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(std::string(kRingHeader), "#include <string>\n", "#include <string>\n#include <cmath>\n"));
    EXPECT_EQ(r.source,
              "#include \"circle.h\"\n"
              "\n"
              "namespace geo {\n"
              "\n"
              "double Circle::area() const\n"
              "{\n"
              "    return 3.14 * r_ * r_;\n"
              "}\n"
              "\n"
              "void Circle::scale(double factor, bool snap)\n"
              "{\n"
              "    r_ *= factor;\n"
              "}\n"
              "\n"
              "}  // namespace geo\n");
}

TEST(TemplateEdits, NotATemplateIsRefusedWhileTheMembersUseTheParameter) {
    MemberEditFiles files = boxFiles();
    const MemberEditResult r = planRemoveTemplate(files, box(), "box.h", std::string());
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.error, "Box's members use T: change those first.");
}

TEST(TemplateEdits, AMemberTemplateMovesItsDefinitionFromTheCppAndBack) {
    const MemberTarget scale = ringMethod("scale", 10, 12);
    MemberEditResult r = planMemberTemplate(ringFiles(), scale, true, "typename U");
    ASSERT_TRUE(r.ok) << r.error;
    const std::string header =
        with(with(kRingHeader, "    void scale(double factor, bool snap = false);\n",
                  "    template <typename U>\n    void scale(double factor, bool snap = false);\n"),
             "};\n\n}", "};\n\ntemplate <typename U>\nvoid Circle::scale(double factor, bool snap)\n{\n    r_ *= factor;\n}\n\n}");
    EXPECT_EQ(r.header, with(header, "#include <string>\n", "#include <string>\n#include <cmath>\n"));
    EXPECT_EQ(r.source, with(kRingSource, "\nvoid Circle::scale(double factor, bool snap)\n{\n    r_ *= factor;\n}\n", ""));
    EXPECT_FALSE(r.sourceEmptied);

    // Back: the definition returns to the .cpp after area().
    MemberTarget back = ringMethod("scale", 11, 0);
    back.headerDefinitionLine = 19;
    DefinitionPlace place;
    place.afterName = "area";
    place.afterLine = 7;
    const MemberEditResult b = planMemberTemplate(ringFiles(r.header, r.source), back, false, std::string(), place);
    ASSERT_TRUE(b.ok) << b.error;
    EXPECT_EQ(b.header, with(kRingHeader, "#include <string>\n", "#include <string>\n#include <cmath>\n"));
    EXPECT_EQ(b.source, kRingSource);
}

TEST(TemplateEdits, AMemberTemplateInAClassTemplateGetsItsHeadAfterTheClasss) {
    MemberTarget get = boxMember("get", 5);
    get.isMethod = true;
    get.headerDefinitionLine = 14;
    const MemberEditResult r = planMemberTemplate(boxFiles(), get, true, "typename U");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(with(kBoxHeader, "    const T& get() const;\n", "    template <typename U>\n    const T& get() const;\n"),
                             "template <typename T>\nconst T& Box<T>::get", "template <typename T>\ntemplate <typename U>\nconst T& Box<T>::get"));
    MemberTarget used = get;
    MemberEditFiles f = boxFiles(r.header);
    used.line = 6;
    used.headerDefinitionLine = 15;
    const MemberEditResult off = planMemberTemplate(f, used, false, std::string());
    ASSERT_TRUE(off.ok) << off.error;
    EXPECT_EQ(off.header, kBoxHeader);
}

TEST(TemplateEdits, AMemberTemplateUsingItsParameterCantStopBeingOne) {
    std::string h = with(kBoxHeader, "    void clear();\n", "    template <typename U>\n    void visit(U& u);\n");
    MemberTarget visit = boxMember("visit", 8);
    visit.isMethod = true;
    const MemberEditResult r = planMemberTemplate(boxFiles(h), visit, false, std::string());
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.error, "'visit' uses U: change that first.");
}

TEST(TemplateEdits, AReturnTypeChangesInTheDeclarationAndTheDefinition) {
    const MemberEditResult r = planReturnType(ringFiles(), ringMethod("area", 9, 7), "float");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kRingHeader, "    double area() const;", "    float area() const;"));
    EXPECT_EQ(r.source, with(kRingSource, "double Circle::area", "float Circle::area"));
    EXPECT_EQ(returnTypeOf(kRingHeader, ringMethod("area", 9, 7)), "double");

    MemberTarget get = boxMember("get", 5);
    get.isMethod = true;
    get.headerDefinitionLine = 14;
    const MemberEditResult b = planReturnType(boxFiles(), get, "T");
    ASSERT_TRUE(b.ok) << b.error;
    EXPECT_EQ(b.header, with(with(kBoxHeader, "    const T& get() const;", "    T get() const;"), "const T& Box<T>::get", "T Box<T>::get"));
}

TEST(TemplateEdits, AParameterIsRenamedInTheDeclarationDefinitionAndBody) {
    const MemberEditResult r = planRenameParameter(ringFiles(), ringMethod("scale", 10, 12), 0, "by");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kRingHeader, "double factor, bool snap = false", "double by, bool snap = false"));
    EXPECT_EQ(r.source, with(with(kRingSource, "double factor, bool snap)", "double by, bool snap)"), "r_ *= factor;", "r_ *= by;"));
    EXPECT_EQ(planRenameParameter(ringFiles(), ringMethod("scale", 10, 12), 0, "snap").error, "scale already has a parameter named snap.");
    EXPECT_EQ(planRenameParameter(ringFiles(), ringMethod("scale", 10, 12), 0, "r_").error, "r_ is already used in scale.");
    EXPECT_EQ(parameterNamesOf(kRingHeader, ringMethod("scale", 10, 12)), (std::vector<std::string>{ "factor", "snap" }));
}

TEST(TemplateEdits, ARetypedParameterKeepsItsDefault) {
    SignatureParameter factor;
    factor.from = 0;
    factor.declaration = "float factor";
    SignatureParameter snap;
    snap.from = 1;
    snap.declaration = "int snap";
    const MemberEditResult r = planSignature(ringFiles(), ringMethod("scale", 10, 12), { factor, snap });
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, with(kRingHeader, "double factor, bool snap = false", "float factor, int snap = false"));
    EXPECT_EQ(r.source, with(kRingSource, "double factor, bool snap)", "float factor, int snap)"));
}

TEST(NewClass, FilesForAnOrdinaryClassAndATemplate) {
    NewClassRequest request;
    request.name = "Polygon";
    request.scope = "geo";
    request.headerPath = "polygon.h";
    request.sourcePath = "polygon.cpp";
    request.include = "geo/polygon.h";
    NewClassFiles f = newClassFiles(request);
    EXPECT_EQ(f.header, "#pragma once\n\nnamespace geo {\n\nclass Polygon {\npublic:\n};\n\n}  // namespace geo\n");
    EXPECT_EQ(f.source, "#include \"geo/polygon.h\"\n\nnamespace geo {\n\n}  // namespace geo\n");
    request.scope.clear();
    request.templateParams = { "typename T" };
    f = newClassFiles(request);
    EXPECT_EQ(f.header, "#pragma once\n\ntemplate <typename T>\nclass Polygon {\npublic:\n};\n");
    EXPECT_EQ(f.source, "");
}

TEST(NewClass, NamesAndFileNames) {
    EXPECT_TRUE(isCppIdentifier("Polygon"));
    EXPECT_TRUE(isCppIdentifier("_x9"));
    EXPECT_FALSE(isCppIdentifier("9x"));
    EXPECT_FALSE(isCppIdentifier("class"));
    EXPECT_FALSE(isCppIdentifier("a b"));
    EXPECT_EQ(snakeCase("LineSegment"), "line_segment");
    EXPECT_EQ(snakeCase("HTTPServer"), "http_server");
    EXPECT_EQ(snakeCase("Box2D"), "box2_d");
    EXPECT_EQ(fileStemFor("LineSegment", "Shape", "Shape"), "LineSegment");
    EXPECT_EQ(fileStemFor("LineSegment", "classview", "ClassView"), "linesegment");
    EXPECT_EQ(fileStemFor("LineSegment", "shape", "Shape"), "line_segment");
    EXPECT_EQ(fileStemFor("LineSegment", "", ""), "line_segment");
}

// --- Move to Namespace (CL-3d) ---

namespace {

std::string replacedAll(std::string s, const std::string& from, const std::string& to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
        s.replace(at, from.size(), to);
    }
    return s;
}

} // namespace

TEST(TemplateEdits, AClassAloneInItsNamespaceHasTheBlockRenamed) {
    const MemberEditResult r = planMoveNamespace(ringFiles(), "Circle", "geo", "shapes");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header, replacedAll(kRingHeader, "geo", "shapes"));
    EXPECT_EQ(r.source, replacedAll(kRingSource, "geo", "shapes"));
    EXPECT_FALSE(planMoveNamespace(ringFiles(), "Circle", "geo", "geo").ok) << "already there";
    EXPECT_FALSE(planMoveNamespace(ringFiles(), "Circle", "geo", "2d").ok) << "not a name";
}

TEST(TemplateEdits, ToTheGlobalNamespaceTheBlockGoes) {
    const MemberEditResult r = planMoveNamespace(ringFiles(), "Circle", "geo", "");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header.find("namespace"), std::string::npos) << r.header;
    EXPECT_NE(r.header.find("\nclass Circle {\n"), std::string::npos) << r.header;
    EXPECT_EQ(r.source.find("namespace"), std::string::npos) << r.source;
    // And back: a block of its own.
    const MemberEditResult back = planMoveNamespace(ringFiles(r.header, r.source), "Circle", "", "geo");
    ASSERT_TRUE(back.ok) << back.error;
    EXPECT_NE(back.header.find("namespace geo {\n\nclass Circle {"), std::string::npos) << back.header;
    EXPECT_NE(back.header.find("};\n\n}  // namespace geo\n"), std::string::npos) << back.header;
    EXPECT_NE(back.source.find("namespace geo {\n\ndouble Circle::area() const"), std::string::npos) << back.source;
}

TEST(TemplateEdits, InASharedBlockTheClassGetsItsOwn) {
    const std::string header = std::string(kRingHeader).replace(std::string(kRingHeader).find("}  // namespace geo"), 0,
                                                                 "struct Point {\n    double x = 0;\n};\n\n");
    const MemberEditResult r = planMoveNamespace(ringFiles(header, kRingSource), "Circle", "geo", "shapes");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("\nnamespace shapes {\n\nclass Circle {"), std::string::npos) << r.header;
    EXPECT_NE(r.header.find("};\n\n}  // namespace shapes\n\nnamespace geo {\n\nstruct Point {"), std::string::npos) << r.header;
    // Qualified definitions change their qualifier.
    const std::string qualified = "#include \"circle.h\"\n\ndouble geo::Circle::area() const\n{\n    return 1.0;\n}\n";
    const MemberEditResult q = planMoveNamespace(ringFiles(kRingHeader, qualified), "Circle", "geo", "shapes");
    ASSERT_TRUE(q.ok) << q.error;
    EXPECT_EQ(q.source, replacedAll(qualified, "geo::", "shapes::"));
}

namespace {

std::vector<std::size_t> offsetsOf(const std::string& text, const std::string& word) {
    std::vector<std::size_t> out;
    for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
        out.push_back(at);
    }
    return out;
}

} // namespace

TEST(TemplateEdits, MovedUsesFollowUsingDeclarationsAndDirectivesTheFileHolds) {
    const std::string decl = "#include \"box.h\"\nusing geo::Box;\nint f() { Box b; return 0; }\n";
    MoveUsesResult r = moveUsesInFile(decl, offsetsOf(decl, "Box"), "Box", "geo", "shapes");
    EXPECT_EQ(r.text, "#include \"box.h\"\nusing shapes::Box;\nint f() { shapes::Box b; return 0; }\n");
    EXPECT_TRUE(r.left.empty());

    const std::string directive = "#include \"box.h\"\nusing namespace geo;\nint f() { Box b; return 0; }\n";
    r = moveUsesInFile(directive, offsetsOf(directive, "Box"), "Box", "geo", "shapes");
    EXPECT_EQ(r.text, "#include \"box.h\"\nusing namespace geo;\nint f() { shapes::Box b; return 0; }\n");

    const std::string inside = "namespace geo {\nint f() { Box b; return 0; }\n}\n";
    r = moveUsesInFile(inside, offsetsOf(inside, "Box"), "Box", "geo", "shapes");
    EXPECT_EQ(r.text, "namespace geo {\nint f() { shapes::Box b; return 0; }\n}\n");

    // A directive from a header: left, listed.
    const std::string unseen = "#include \"all.h\"\nint f() { Box b; return 0; }\n";
    r = moveUsesInFile(unseen, offsetsOf(unseen, "Box"), "Box", "geo", "shapes");
    EXPECT_EQ(r.text, unseen);
    ASSERT_EQ(r.left.size(), 1u);
    EXPECT_EQ(r.left[0], unseen.find("Box"));

    // To the global namespace: a using-declaration keeps `::`.
    r = moveUsesInFile(decl, offsetsOf(decl, "Box"), "Box", "geo", "");
    EXPECT_EQ(r.text, "#include \"box.h\"\nusing ::Box;\nint f() { Box b; return 0; }\n");
}

// --- CL-4: bases, members to another class ---

namespace {

const char* kTwo =
    "#pragma once\n"
    "\n"
    "class Canvas {\n"
    "public:\n"
    "    void save();\n"
    "\n"
    "private:\n"
    "    // Where it is saved.\n"
    "    std::string path_;\n"
    "};\n"
    "\n"
    "class Document {\n"
    "public:\n"
    "    void open();\n"
    "};\n";

const char* kTwoSource =
    "#include \"two.h\"\n"
    "\n"
    "void Canvas::save()\n"
    "{\n"
    "    write(path_);\n"
    "}\n"
    "\n"
    "void Document::open()\n"
    "{\n"
    "}\n";

ClassTarget named(const std::string& name, std::size_t line) {
    ClassTarget c;
    c.name = name;
    c.line = line;
    c.qualifiedName = name;
    return c;
}

MemberEditFiles two(const std::string& header = kTwo, const std::string& source = kTwoSource) {
    MemberEditFiles f;
    f.headerPath = "two.h";
    f.header = header;
    f.sourcePath = "two.cpp";
    f.source = source;
    return f;
}

// copy, then (move) delete from the source, the result's texts carried between.
MemberEditResult transfer(const MemberTarget& m, const ClassTarget& to, bool keep) {
    MemberEditFiles f = two();
    const MemberCopy copy = copyOfMember(f, m);
    EXPECT_TRUE(copy.ok) << copy.error;
    MemberEditResult r;
    r.ok = true;
    r.header = f.header;
    r.source = f.source;
    if (!keep) {
        r = planDeleteMember(f, m);
        EXPECT_TRUE(r.ok) << r.error;
        f.header = r.header;
        f.source = r.source;
    }
    MemberCopy put = copy;
    if (keep) {
        put.definitionHead.clear();
        put.definitionTail.clear();
    }
    return planPutMember(f, to, put);
}

} // namespace

TEST(RelationEdits, AddBaseWritesTheBaseList) {
    MemberEditResult r = planAddBase(two(), named("Document", 12), "Canvas", MemberAccess::Public);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("class Document : public Canvas {\n"), std::string::npos) << r.header;
    MemberEditFiles again = two(r.header);
    r = planAddBase(again, named("Document", 12), "Shape", MemberAccess::Protected);
    ASSERT_TRUE(r.ok);
    EXPECT_NE(r.header.find("class Document : public Canvas, protected Shape {\n"), std::string::npos) << r.header;
    EXPECT_FALSE(planAddBase(two(r.header), named("Document", 12), "Canvas", MemberAccess::Public).ok);
    EXPECT_FALSE(planAddBase(two(), named("Document", 12), "Document", MemberAccess::Public).ok);
}

TEST(RelationEdits, AFieldMovesWithItsComment) {
    MemberTarget path;
    path.owner = named("Canvas", 3);
    path.name = "path_";
    path.line = 9;
    const MemberEditResult r = transfer(path, named("Document", 12), false);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.header,
              "#pragma once\n"
              "\n"
              "class Canvas {\n"
              "public:\n"
              "    void save();\n"
              "};\n"
              "\n"
              "class Document {\n"
              "public:\n"
              "    void open();\n"
              "private:\n"
              "    // Where it is saved.\n"
              "    std::string path_;\n"
              "};\n");
}

TEST(RelationEdits, AMethodMovesWithItsDefinitionAndCopyTakesTheDeclarationOnly) {
    MemberTarget save;
    save.owner = named("Canvas", 3);
    save.name = "save";
    save.line = 5;
    save.isMethod = true;
    save.definitionLine = 3;
    MemberEditResult r = transfer(save, named("Document", 12), false);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("class Document {\npublic:\n    void open();\n    void save();\n};"), std::string::npos) << r.header;
    EXPECT_EQ(r.header.find("class Canvas {\npublic:\n    void save();"), std::string::npos);
    EXPECT_EQ(r.source,
              "#include \"two.h\"\n"
              "\n"
              "void Document::open()\n"
              "{\n"
              "}\n"
              "\n"
              "void Document::save()\n"
              "{\n"
              "    write(path_);\n"
              "}\n");

    r = transfer(save, named("Document", 12), true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("class Canvas {\npublic:\n    void save();"), std::string::npos);
    EXPECT_NE(r.header.find("    void open();\n    void save();\n};"), std::string::npos);
    EXPECT_EQ(r.source, kTwoSource);

    // A class that has the name already refuses.
    MemberTarget open = save;
    open.owner = named("Document", 12);
    open.name = "open";
    open.line = 14;
    open.definitionLine = 8;
    EXPECT_FALSE(transfer(open, named("Document", 12), true).ok);
}
