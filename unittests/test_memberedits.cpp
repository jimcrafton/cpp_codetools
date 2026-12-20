// Golden tests for the member edits (docs/class-view-plan.md §5.1, CL-3b): a fixture in, the exact text out.

#include <gtest/gtest.h>

#include "cpptools_codegen/classbody.h"
#include "cpptools_codegen/memberedits.h"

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
