// Golden tests for the project-wide edits (docs/class-view-plan.md CL-3c): rename, a field's type with `.` / `->` at its
// uses, and Change Signature with its call sites. Fixture text in, the exact text out.

#include <gtest/gtest.h>

#include "cpptools_codegen/memberedits.h"
#include "cpptools_codegen/projectedits.h"

#include <string>

using namespace cpptools_codegen;

namespace {

const char* kHeader =
    "#pragma once\n"
    "#include <string>\n"
    "\n"
    "#define DRAW_ALL(s) (s).shapeAt(0, 0)\n"
    "\n"
    "class Shape {\n"
    "public:\n"
    "    Shape();\n"
    "    ~Shape();\n"
    "    Shape* shapeAt(int x, int y);\n"
    "    void move(int dx, int dy = 0);\n"
    "    std::string path_;\n"
    "    static int count_;\n"
    "    [[nodiscard]] mutable int cache_ = 0;\n"
    "};\n";

const char* kSource =
    "#include \"geo.h\"\n"
    "\n"
    "Shape::Shape() {}\n"
    "Shape::~Shape() {}\n"
    "Shape* Shape::shapeAt(int x, int y)\n"
    "{\n"
    "    return path_.empty() ? nullptr : this;\n"
    "}\n"
    "void Shape::move(int dx, int dy)\n"
    "{\n"
    "}\n";

const char* kUser =
    "#include \"geo.h\"\n"
    "void useIt(Shape& s, Shape* p)\n"
    "{\n"
    "    s.shapeAt(1, 2);\n"
    "    p->shapeAt(3, 4);\n"
    "    DRAW_ALL(s);\n"
    "    s.move(5, 6);\n"
    "    s.move(7);\n"
    "    auto f = &Shape::move;\n"
    "    s.path_.size();\n"
    "}\n";

std::size_t offsetOf(const std::string& text, const std::string& what, std::size_t nth = 0) {
    std::size_t at = text.find(what);
    for (std::size_t i = 0; i < nth && at != std::string::npos; ++i) {
        at = text.find(what, at + 1);
    }
    EXPECT_NE(at, std::string::npos) << what;
    return at;
}

std::size_t lineAt(const std::string& text, std::size_t offset) {
    std::size_t line = 1;
    for (std::size_t i = 0; i < offset && i < text.size(); ++i) {
        line += text[i] == '\n' ? 1 : 0;
    }
    return line;
}

NameSite site(const std::string& file, const std::string& text, std::size_t offset, bool inMacro = false) {
    NameSite s;
    s.file = file;
    s.offset = offset;
    s.line = lineAt(text, offset);
    s.column = 1;
    s.inMacro = inMacro;
    return s;
}

FileTexts texts() {
    return { { "geo.h", kHeader }, { "geo.cpp", kSource }, { "user.cpp", kUser } };
}

std::string after(const ProjectEditResult& r, const std::string& file) {
    for (const FileText& f : r.files) {
        if (f.path == file) {
            return f.after;
        }
    }
    return "(unchanged)";
}

ClassTarget shape() {
    ClassTarget c;
    c.name = "Shape";
    c.line = 6;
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

MemberEditFiles files() {
    MemberEditFiles f;
    f.header = kHeader;
    f.source = kSource;
    f.sourcePath = "geo.cpp";
    return f;
}

}  // namespace

// --- rename ----------------------------------------------------------------------------------------------------------

TEST(ProjectEdits, RenameChangesEverySiteAndListsTheMacroBody) {
    const std::string h = kHeader;
    const std::string s = kSource;
    const std::string u = kUser;
    const std::vector<NameSite> sites = {
        site("geo.h", h, offsetOf(h, "shapeAt(int")),
        site("geo.h", h, offsetOf(h, "shapeAt(0"), true),   // in DRAW_ALL's body
        site("geo.cpp", s, offsetOf(s, "shapeAt(int")),
        site("user.cpp", u, offsetOf(u, "shapeAt(1")),
        site("user.cpp", u, offsetOf(u, "shapeAt(3")),
        site("user.cpp", u, offsetOf(u, "shapeAt(3")),      // listed twice: once
        site("user.cpp", u, offsetOf(u, "DRAW_ALL(s);"), true),   // the macro's use
    };
    const ProjectEditResult r = planRename(texts(), sites, "shapeAt", "cellAt");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(after(r, "geo.h"), std::string(kHeader).replace(offsetOf(h, "shapeAt(int"), 7, "cellAt"));
    EXPECT_EQ(after(r, "geo.cpp"), std::string(kSource).replace(offsetOf(s, "shapeAt(int"), 7, "cellAt"));
    std::string user = kUser;
    user.replace(offsetOf(u, "shapeAt(3"), 7, "cellAt");
    user.replace(offsetOf(u, "shapeAt(1"), 7, "cellAt");
    EXPECT_EQ(after(r, "user.cpp"), user);
    ASSERT_EQ(r.unreached.size(), 2u);
    EXPECT_EQ(r.unreached[0].message, "not renamed: inside macro DRAW_ALL, geo.h:4");
    EXPECT_EQ(r.unreached[1].message, "not renamed: inside macro DRAW_ALL, user.cpp:6");
}

TEST(ProjectEdits, RenameOfAClassTakesItsConstructorAndTheDestructorAfterItsTilde) {
    const std::string h = kHeader;
    const std::string s = kSource;
    std::vector<NameSite> sites = { site("geo.h", h, offsetOf(h, "Shape {")), site("geo.h", h, offsetOf(h, "Shape();")),
                                    site("geo.h", h, offsetOf(h, "~Shape();")) };
    for (std::size_t i = 0; i < 6; ++i) {
        sites.push_back(site("geo.cpp", s, offsetOf(s, "Shape", i)));
    }
    const ProjectEditResult r = planRename(texts(), sites, "Shape", "Figure");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(after(r, "geo.h").find("class Figure {\npublic:\n    Figure();\n    ~Figure();\n    Shape* shapeAt"), std::string::npos)
        << "only the sites given: " << after(r, "geo.h");
    EXPECT_NE(after(r, "geo.cpp").find("Figure::Figure() {}\nFigure::~Figure() {}\nFigure* Figure::shapeAt"), std::string::npos)
        << after(r, "geo.cpp");
    EXPECT_TRUE(r.unreached.empty());
}

TEST(ProjectEdits, RenameRefusesABadNameAndListsAStaleSite) {
    EXPECT_EQ(planRename(texts(), {}, "shapeAt", "class").error, "'class' is a C++ keyword");
    EXPECT_EQ(planRename(texts(), {}, "shapeAt", "2nd").error, "a name can't start with a digit");
    EXPECT_EQ(planRename(texts(), {}, "shapeAt", "cell-at").error, "'-' can't be in a name");
    EXPECT_EQ(planRename(texts(), {}, "shapeAt", "shapeAt").error, "the name is the same");
    const std::string u = kUser;
    const ProjectEditResult r = planRename(texts(), { site("user.cpp", u, offsetOf(u, "useIt")) }, "shapeAt", "cellAt");
    ASSERT_EQ(r.unreached.size(), 1u);
    EXPECT_EQ(r.unreached[0].message, "not renamed: user.cpp:2 doesn't say 'shapeAt' there now");
    EXPECT_TRUE(r.files.empty());
}

TEST(ProjectEdits, MacroAtNamesTheDefineEvenOnAContinuedLine) {
    const std::string text = "int a;\n#define TWO(x) \\\n    (x).shapeAt(1) + \\\n    (x).size()\nint b;\n";
    EXPECT_EQ(macroAt(text, text.find("shapeAt")), "TWO");
    EXPECT_EQ(macroAt(text, text.find("size")), "TWO");
    EXPECT_EQ(macroAt(text, text.find("b;")), "b");
}

// --- a field's type --------------------------------------------------------------------------------------------------

TEST(ProjectEdits, AFieldsTypeChangesOnItsDeclarationAndKeepsItsSpecifiers) {
    const MemberEditResult r = planFieldType(files(), member("path_", 12, false), "std::string*");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("    std::string* path_;\n"), std::string::npos) << r.header;
    EXPECT_FALSE(r.sourceChanged);
    const MemberEditResult cache = planFieldType(files(), member("cache_", 14, false), "long");
    ASSERT_TRUE(cache.ok) << cache.error;
    EXPECT_NE(cache.header.find("    [[nodiscard]] mutable long cache_ = 0;\n"), std::string::npos) << cache.header;
    EXPECT_EQ(fieldTypeOf(kHeader, member("count_", 13, false)), "int");
    EXPECT_EQ(planFieldType(files(), member("path_", 12, false), "std::string").error, "'path_' is already std::string");
}

TEST(ProjectEdits, AValueFieldMadeAPointerRewritesTheDotAfterItsUses) {
    const std::string s = kSource;
    const std::string u = kUser;
    const std::vector<NameSite> uses = { site("geo.cpp", s, offsetOf(s, "path_")), site("user.cpp", u, offsetOf(u, "path_")) };
    const ProjectEditResult r = planMemberAccess(texts(), uses, "path_", true);
    ASSERT_TRUE(r.ok);
    EXPECT_NE(after(r, "geo.cpp").find("return path_->empty()"), std::string::npos);
    EXPECT_NE(after(r, "user.cpp").find("s.path_->size();"), std::string::npos);

    // And back.
    FileTexts pointer = { { "user.cpp", after(r, "user.cpp") } };
    const std::string p = pointer["user.cpp"];
    const ProjectEditResult back = planMemberAccess(pointer, { site("user.cpp", p, offsetOf(p, "path_")) }, "path_", false);
    EXPECT_EQ(after(back, "user.cpp"), kUser);
}

TEST(ProjectEdits, TypesTellPointersAndWhatNeedsTheDefinition) {
    EXPECT_TRUE(arrowType("Shape*"));
    EXPECT_TRUE(arrowType("const Shape* const"));
    EXPECT_TRUE(arrowType("std::unique_ptr<Shape>"));
    EXPECT_FALSE(arrowType("Shape"));
    EXPECT_FALSE(arrowType("std::vector<Shape*>"));
    EXPECT_FALSE(needsDefinition("Shape*", "Shape"));
    EXPECT_FALSE(needsDefinition("const Shape&", "Shape"));
    EXPECT_TRUE(needsDefinition("Shape", "Shape"));
    EXPECT_TRUE(needsDefinition("std::unique_ptr<Shape>", "Shape"));
    EXPECT_EQ(namesIn("std::unique_ptr<ns::Shape>"), (std::vector<std::string>{ "std::unique_ptr", "ns::Shape" }));
}

TEST(ProjectEdits, IncludesAndForwardDeclarationsGoAfterTheIncludes) {
    EXPECT_EQ(withInclude("#pragma once\n#include <string>\n\nclass A {};\n", "shape.h"),
              "#pragma once\n#include <string>\n#include \"shape.h\"\n\nclass A {};\n");
    EXPECT_EQ(withInclude("#pragma once\n\nclass A {};\n", "shape.h"), "#pragma once\n#include \"shape.h\"\n\nclass A {};\n");
    EXPECT_EQ(withInclude("#include \"shape.h\"\n", "shape.h"), "#include \"shape.h\"\n");
    EXPECT_EQ(withForwardDeclaration("#pragma once\n#include <string>\n\nclass A {};\n", "geo::Shape", false),
              "#pragma once\n#include <string>\n\nnamespace geo { class Shape; }\n\nclass A {};\n");
    EXPECT_EQ(withForwardDeclaration("class Shape;\nclass A {};\n", "Shape", false), "class Shape;\nclass A {};\n");
}

// --- Change Signature ------------------------------------------------------------------------------------------------

TEST(ProjectEdits, SignatureAddsAParameterWithADefaultOnTheDeclarationOnly) {
    std::vector<SignatureParameter> params(3);
    params[0].from = 0;
    params[1].from = 1;
    params[2].declaration = "bool snap";
    params[2].defaultValue = "false";
    const MemberEditResult r = planSignature(files(), member("move", 11, true, 9), params);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("    void move(int dx, int dy = 0, bool snap = false);\n"), std::string::npos) << r.header;
    EXPECT_NE(r.source.find("void Shape::move(int dx, int dy, bool snap)\n"), std::string::npos) << r.source;
}

TEST(ProjectEdits, SignatureRemovesAndReordersAndRefusesADefaultBeforeAPlainOne) {
    std::vector<SignatureParameter> swapped(2);
    swapped[0].from = 1;
    swapped[1].from = 0;
    EXPECT_EQ(planSignature(files(), member("move", 11, true, 9), swapped).error,
              "a parameter without a default value can't come after one with a default");
    std::vector<SignatureParameter> reordered(2);
    reordered[0].from = 1;
    reordered[1].from = 0;
    const MemberEditResult r = planSignature(files(), member("shapeAt", 10, true, 5), reordered);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(r.header.find("    Shape* shapeAt(int y, int x);\n"), std::string::npos);
    EXPECT_NE(r.source.find("Shape* Shape::shapeAt(int y, int x)\n"), std::string::npos);
    std::vector<SignatureParameter> removed(1);
    removed[0].from = 0;
    const MemberEditResult one = planSignature(files(), member("move", 11, true, 9), removed);
    ASSERT_TRUE(one.ok) << one.error;
    EXPECT_NE(one.header.find("    void move(int dx);\n"), std::string::npos);
    EXPECT_NE(one.source.find("void Shape::move(int dx)\n"), std::string::npos);
    EXPECT_EQ(parametersOf(kHeader, member("move", 11, true)), (std::vector<std::string>{ "int dx", "int dy = 0" }));
}

TEST(ProjectEdits, CallSitesTakeTheNewOrderAndValuesAndListWhatTheyCant) {
    const std::string u = kUser;
    std::vector<NameSite> calls = { site("user.cpp", u, offsetOf(u, "move(5")), site("user.cpp", u, offsetOf(u, "move(7")),
                                    site("user.cpp", u, offsetOf(u, "move;")) };
    // move(dx, dy = 0) -> move(dy, dx, bool snap) with `true` at calls.
    std::vector<CallArgument> args(3);
    args[0].from = 1;
    args[1].from = 0;
    args[2].value = "true";
    const ProjectEditResult r = planCallSites(texts(), calls, "move", args);
    ASSERT_TRUE(r.ok);
    EXPECT_NE(after(r, "user.cpp").find("s.move(6, 5, true);\n    s.move(7);\n"), std::string::npos) << after(r, "user.cpp");
    ASSERT_EQ(r.unreached.size(), 2u);
    EXPECT_EQ(r.unreached[0].message, "call not changed: user.cpp:8 leaves out an argument that one it passes now comes after");
    EXPECT_EQ(r.unreached[1].message, "not changed: user.cpp:9 uses 'move' without calling it: its arguments can't be rewritten");

    // Removing the second argument; a new one with a default isn't passed.
    std::vector<CallArgument> drop(2);
    drop[0].from = 0;
    drop[1].value = "";
    const ProjectEditResult d = planCallSites(texts(), { calls[0], calls[1] }, "move", drop);
    EXPECT_NE(after(d, "user.cpp").find("s.move(5);\n    s.move(7);\n"), std::string::npos) << after(d, "user.cpp");
}

TEST(ProjectEdits, ArgumentsSplitOnlyAtTheTopLevel) {
    EXPECT_EQ(splitArguments(" a, f(b, c), std::pair<int, int>{1, 2}, \"x,y\" "),
              (std::vector<std::string>{ "a", "f(b, c)", "std::pair<int, int>{1, 2}", "\"x,y\"" }));
    EXPECT_TRUE(splitArguments("  ").empty());
    EXPECT_EQ(splitArguments("a < b, c"), (std::vector<std::string>{ "a < b", "c" }));
}

TEST(ProjectEdits, UncoveredUsesListWhatNoSiteCoversSkippingCommentsAndStrings) {
    const std::string use =
        "#include \"geo.h\"\n"
        "// shapeAt in a comment\n"
        "template <class T> bool call(T& t) { return t.shapeAt(1, 2) != nullptr; }\n"
        "bool direct(Shape& s) { return s.shapeAt(0, 0) != nullptr; }\n"
        "const char* name = \"shapeAt\";\n";
    FileTexts texts{ { "geo.h", kHeader }, { "use.cpp", use } };
    NameSite direct;
    direct.file = "use.cpp";
    direct.offset = use.find("s.shapeAt") + 2;
    direct.line = 4;
    NameSite declaration;
    declaration.file = "geo.h";
    declaration.offset = std::string(kHeader).find("shapeAt(int");
    declaration.line = 10;
    const std::vector<Unreached> found = uncoveredUses(texts, { "geo.h", "use.cpp" }, { direct, declaration }, "shapeAt");
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].message, "may use 'shapeAt' (in macro DRAW_ALL): geo.h:4");
    EXPECT_EQ(found[1].message, "may use 'shapeAt' (in a template?): use.cpp:3");
    EXPECT_EQ(found[1].column, use.find("t.shapeAt") + 3 - use.find("template") );
}

TEST(ProjectEdits, AMacroAlreadyReportedThroughASiteIsNotListedAgain) {
    const std::string use = "#include \"geo.h\"\nvoid f(Shape& s) { DRAW_ALL(s); }\n";
    FileTexts texts{ { "geo.h", kHeader }, { "use.cpp", use } };
    NameSite inMacro;
    inMacro.file = "use.cpp";
    inMacro.offset = use.find("DRAW_ALL");
    inMacro.line = 2;
    inMacro.inMacro = true;
    NameSite declaration;
    declaration.file = "geo.h";
    declaration.offset = std::string(kHeader).find("shapeAt(int");
    declaration.line = 10;
    EXPECT_TRUE(uncoveredUses(texts, { "geo.h", "use.cpp" }, { inMacro, declaration }, "shapeAt").empty());
}

// --- CL-4: relationships ---

namespace {

// Every whole-word use of `word` in the text, as sites.
std::vector<NameSite> sitesOf(const std::string& file, const std::string& text, const std::string& word) {
    std::vector<NameSite> out;
    for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
        const bool before = at > 0 && (std::isalnum(static_cast<unsigned char>(text[at - 1])) != 0 || text[at - 1] == '_');
        const std::size_t end = at + word.size();
        const bool afterWord = end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) != 0 || text[end] == '_');
        if (!before && !afterWord) {
            out.push_back(site(file, text, at));
        }
    }
    return out;
}

std::string owned(const std::string& text, const std::string& from, const std::string& to, bool removeDeletes,
                  std::vector<Unreached>* notes = nullptr) {
    const ProjectEditResult r = planOwnershipUses({ { "c.cpp", text } }, sitesOf("c.cpp", text, "shape_"), "shape_", from, to, removeDeletes);
    EXPECT_TRUE(r.ok);
    if (notes != nullptr) {
        *notes = r.unreached;
    }
    const std::string out = after(r, "c.cpp");
    return out == "(unchanged)" ? text : out;
}

} // namespace

TEST(Relationships, EachChoiceWritesItsType) {
    const auto type = [](RelationChoice c, bool component = false) { return relationType(shapeForChoice(c, "Shape", "int", component)); };
    EXPECT_EQ(type(RelationChoice::HasOneOwned), "std::unique_ptr<Shape>");
    EXPECT_EQ(type(RelationChoice::HasOneValue), "Shape");
    EXPECT_EQ(type(RelationChoice::HasManyOwned), "std::vector<std::unique_ptr<Shape>>");
    EXPECT_EQ(type(RelationChoice::HasManyValue), "std::vector<Shape>");
    EXPECT_EQ(type(RelationChoice::Keyed), "std::map<int, std::unique_ptr<Shape>>");
    EXPECT_EQ(type(RelationChoice::RefersOne), "Shape*");
    EXPECT_EQ(type(RelationChoice::RefersMany), "std::vector<Shape*>");
    EXPECT_EQ(type(RelationChoice::Shares), "std::shared_ptr<Shape>");
    EXPECT_EQ(type(RelationChoice::Weak), "std::weak_ptr<Shape>");
    // A newui component: owned children are plain pointers its owner frees.
    EXPECT_EQ(type(RelationChoice::HasOneOwned, true), "Shape*");
    EXPECT_EQ(type(RelationChoice::HasManyOwned, true), "std::vector<Shape*>");
    EXPECT_EQ(relationType(shapeForChoice(RelationChoice::Keyed, "Shape", "", false)), "std::map<std::string, std::unique_ptr<Shape>>");

    EXPECT_EQ(relationFieldName("Shape", false), "shape_");
    EXPECT_EQ(relationFieldName("geo::Shape", true), "shapes_");
    EXPECT_EQ(relationFieldName("Box", true), "boxes_");
    EXPECT_EQ(relationFieldName("Entry", true), "entries_");
    EXPECT_EQ(relationFieldName("Key", true), "keys_");
}

TEST(Relationships, TypesReadBackAsShapes) {
    RelationShape s;
    ASSERT_TRUE(relationShapeOf("std::vector<std::unique_ptr<Shape>>", s));
    EXPECT_EQ(s.ownership, Ownership::Unique);
    EXPECT_EQ(s.count, Count::Many);
    EXPECT_EQ(s.target, "Shape");
    ASSERT_TRUE(relationShapeOf("std::unordered_map<int, Shape*>", s));
    EXPECT_EQ(s.ownership, Ownership::Refers);
    EXPECT_EQ(s.count, Count::Keyed);
    EXPECT_EQ(s.key, "int");
    EXPECT_EQ(s.container, "std::unordered_map");
    ASSERT_TRUE(relationShapeOf("std::optional<Shape>", s));
    EXPECT_EQ(s.ownership, Ownership::Value);
    EXPECT_EQ(s.count, Count::Optional);
    ASSERT_TRUE(relationShapeOf("const Shape&", s));
    EXPECT_EQ(s.ownership, Ownership::Refers);
    EXPECT_EQ(s.target, "Shape");
    // Changing one part keeps the others: a list stays a list.
    ASSERT_TRUE(relationShapeOf("std::list<std::unique_ptr<Shape>>", s));
    s.ownership = Ownership::Shared;
    EXPECT_EQ(relationType(s), "std::list<std::shared_ptr<Shape>>");
    s.count = Count::One;
    EXPECT_EQ(relationType(s), "std::shared_ptr<Shape>");
}

TEST(Relationships, OwnsToSharesAndBackRewritesTheMakers) {
    const std::string unique = "Canvas::Canvas() : shape_(std::make_unique<Shape>()) {}\n"
                               "void Canvas::reset() { shape_ = std::make_unique<Shape>(2); shape_->draw(); }\n";
    const std::string shared = "Canvas::Canvas() : shape_(std::make_shared<Shape>()) {}\n"
                               "void Canvas::reset() { shape_ = std::make_shared<Shape>(2); shape_->draw(); }\n";
    EXPECT_EQ(owned(unique, "std::unique_ptr<Shape>", "std::shared_ptr<Shape>", false), shared);
    EXPECT_EQ(owned(shared, "std::shared_ptr<Shape>", "std::unique_ptr<Shape>", false), unique);
    // Many: push_back(make_unique) too.
    const std::string many = "void Canvas::add() { shape_.push_back(std::make_unique<Shape>()); }\n";
    EXPECT_EQ(owned(many, "std::vector<std::unique_ptr<Shape>>", "std::vector<std::shared_ptr<Shape>>", false),
              "void Canvas::add() { shape_.push_back(std::make_shared<Shape>()); }\n");
}

TEST(Relationships, SharesToWeakLocksEachUseAndBackDropsIt) {
    const std::string shared = "void Canvas::set(std::shared_ptr<Shape> s) { shape_ = s; }\n"
                               "int Canvas::area() const { if (!shape_) { return 0; } return shape_->area(); }\n"
                               "void Canvas::clear() { shape_.reset(); }\n";
    const std::string weak = "void Canvas::set(std::shared_ptr<Shape> s) { shape_ = s; }\n"
                             "int Canvas::area() const { if (!shape_.lock()) { return 0; } return shape_.lock()->area(); }\n"
                             "void Canvas::clear() { shape_.reset(); }\n";
    EXPECT_EQ(owned(shared, "std::shared_ptr<Shape>", "std::weak_ptr<Shape>", false), weak);
    EXPECT_EQ(owned(weak, "std::weak_ptr<Shape>", "std::shared_ptr<Shape>", false), shared);
}

TEST(Relationships, OwnsToRefersFlagsTheCreation) {
    const std::string text = "Canvas::Canvas() { shape_ = std::make_unique<Shape>(); }\n";
    std::vector<Unreached> notes;
    EXPECT_EQ(owned(text, "std::unique_ptr<Shape>", "Shape*", false, &notes), text) << "left alone";
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_TRUE(notes[0].isError);
    EXPECT_EQ(notes[0].message, "nothing owns what is made here now that 'shape_' only refers to it");
}

TEST(Relationships, RefersToOwnsWarnsAtADeleteAndTheRawFixRemovesIt) {
    const std::string raw = "Canvas::Canvas() { shape_ = new Shape(1, 2); }\n"
                            "Canvas::~Canvas()\n{\n    delete shape_;\n}\n";
    std::vector<Unreached> notes;
    EXPECT_EQ(owned(raw, "Shape*", "std::unique_ptr<Shape>", false, &notes),
              "Canvas::Canvas() { shape_ = std::make_unique<Shape>(1, 2); }\n"
              "Canvas::~Canvas()\n{\n    delete shape_;\n}\n");
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_FALSE(notes[0].isError);
    EXPECT_EQ(notes[0].message, "deletes the object 'shape_' now owns: a double delete");

    // "owns (raw)?" -> unique_ptr, the deletes removed.
    EXPECT_EQ(owned(raw, "Shape*", "std::unique_ptr<Shape>", true, &notes),
              "Canvas::Canvas() { shape_ = std::make_unique<Shape>(1, 2); }\n"
              "Canvas::~Canvas()\n{\n}\n");
    EXPECT_TRUE(notes.empty());
}

TEST(Relationships, ValueToPointerAndBackSwapsTheAccess) {
    const std::string value = "int Canvas::area() const { return shape_.area(); }\n";
    const std::string pointer = "int Canvas::area() const { return shape_->area(); }\n";
    EXPECT_EQ(owned(value, "Shape", "std::unique_ptr<Shape>", false), pointer);
    EXPECT_EQ(owned(pointer, "Shape*", "Shape", false), value);
    // The declaration isn't a use.
    const std::string decl = "class Canvas {\n    std::shared_ptr<Shape> shape_;\n};\n";
    EXPECT_EQ(owned(decl, "std::shared_ptr<Shape>", "std::weak_ptr<Shape>", false), decl);
}

// --- CL-4 follow-ups: standard headers ---

TEST(StandardHeaders, ATypeNamesItsHeaders) {
    EXPECT_EQ(standardHeadersFor("std::vector<std::unique_ptr<Shape>>"), (std::vector<std::string>{ "memory", "vector" }));
    EXPECT_EQ(standardHeadersFor("std::map<std::string, std::weak_ptr<Shape>>"), (std::vector<std::string>{ "map", "memory", "string" }));
    EXPECT_EQ(standardHeadersFor("std::optional<Shape>"), (std::vector<std::string>{ "optional" }));
    EXPECT_EQ(standardHeadersFor("Shape*"), (std::vector<std::string>{}));
    EXPECT_EQ(standardHeadersFor("void draw(const std::list<Shape>& shapes)"), (std::vector<std::string>{ "list" }));
}

TEST(StandardHeaders, SortedIntoTheSystemBlock) {
    const std::string text = "#pragma once\n#include <map>\n#include <vector>\n\n#include \"shape.h\"\n\nclass Canvas {};\n";
    EXPECT_EQ(withSystemInclude(text, "memory"), "#pragma once\n#include <map>\n#include <memory>\n#include <vector>\n\n#include \"shape.h\"\n\nclass Canvas {};\n");
    EXPECT_EQ(withSystemInclude(text, "algorithm"), "#pragma once\n#include <algorithm>\n#include <map>\n#include <vector>\n\n#include \"shape.h\"\n\nclass Canvas {};\n");
    EXPECT_EQ(withSystemInclude(text, "vector"), text) << "there already";
    // Last in the block.
    EXPECT_EQ(withSystemInclude("#include <map>\n#include <set>\nint x;\n", "string"), "#include <map>\n#include <set>\n#include <string>\nint x;\n");
}

TEST(StandardHeaders, ANewBlockAfterPragmaOnce) {
    EXPECT_EQ(withSystemInclude("#pragma once\n\nclass Canvas {};\n", "memory"), "#pragma once\n#include <memory>\n\nclass Canvas {};\n");
    EXPECT_EQ(withSystemInclude("#pragma once\n#include \"shape.h\"\n\nclass Canvas {};\n", "memory"),
              "#pragma once\n#include <memory>\n\n#include \"shape.h\"\n\nclass Canvas {};\n");
    EXPECT_EQ(withSystemInclude("#include \"canvas.h\"\n\nvoid f() {}\n", "vector"), "#include \"canvas.h\"\n\n#include <vector>\n\nvoid f() {}\n");
    EXPECT_EQ(withSystemInclude("int x;\n", "vector"), "#include <vector>\n\nint x;\n");
}
