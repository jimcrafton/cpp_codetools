// Find References and Rename for C++ (extension/NativeEditControls/CppSymbolQueries.h) on a small project of real files.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include "../extension/NativeEditControls/CppSymbolQueries.h"

using namespace CodeToolsVsix;
namespace fs = std::filesystem;

namespace {

const char* kShapeH =
    "#pragma once\n"
    "#define TWICE(x) ((x) + (x))\n"
    "enum class Color { red, green };\n"
    "class Shape {\n"
    "public:\n"
    "    Shape();\n"
    "    virtual ~Shape();\n"
    "    virtual int area() const;\n"
    "    int side() const;\n"
    "    int side_ = 0;\n"
    "};\n"
    "int freeArea(const Shape& s);\n"
    "int freeOther(int value);\n";
const char* kShapeCpp =
    "#include \"shape.h\"\n"
    "Shape::Shape() { side_ = 1; }\n"
    "Shape::~Shape() {}\n"
    "int Shape::area() const { return side_ * side_; }\n"
    "int Shape::side() const { return side_; }\n"
    "int freeArea(const Shape& s) { return s.area(); }\n";
const char* kCircleCpp =
    "#include \"shape.h\"\n"
    "#include <string>\n"
    "class Circle : public Shape {\n"
    "public:\n"
    "    int area() const override { return Shape::area() * 3; }\n"
    "};\n"
    "int use(int count) {\n"
    "    Circle c;\n"
    "    int total = count;\n"
    "    total += c.area();\n"
    "    Color color = Color::red;\n"
    "    std::string text;\n"
    "    text.clear();\n"
    "    return TWICE(total) + freeArea(c) + (color == Color::red ? 1 : 0);\n"
    "}\n";

class SymbolQueries : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("codetools_symbols_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
        fs::create_directories(dir_);
        write("shape.h", kShapeH);
        write("shape.cpp", kShapeCpp);
        write("circle.cpp", kCircleCpp);
        context_.index = std::make_shared<cpptools::ProjectIndex>();
        context_.folder = dir_.generic_u8string();
        context_.flags = [](const std::string&) { return std::vector<std::string>{ "-x", "c++", "-std=c++17" }; };
        context_.index->setRoots({ context_.folder });
        context_.index->setFlagsProvider(context_.flags);
        context_.index->indexFiles({ path("shape.h"), path("shape.cpp"), path("circle.cpp") });
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(dir_, ignored);
    }

    std::string path(const std::string& name) const { return cpptools::ProjectIndex::normalizePath((dir_ / name).u8string()); }
    void write(const std::string& name, const std::string& text) {
        std::ofstream(dir_ / name, std::ios::binary) << text;
        texts_[name] = text;
    }
    // Unsaved text in an editor.
    void edit(const std::string& name, const std::string& text) {
        texts_[name] = text;
        context_.buffers[path(name)] = std::make_shared<const std::string>(text);
    }
    // At the `skip`th next occurrence of `mark`'s part after '|'.
    SymbolPlace at(const std::string& name, const std::string& mark) const {
        const std::size_t bar = mark.find('|');
        const std::string text = mark.substr(0, bar) + mark.substr(bar + 1);
        const std::size_t found = texts_.at(name).find(text);
        EXPECT_NE(found, std::string::npos) << mark;
        return { path(name), texts_.at(name), found + bar };
    }
    // "shape.h:8 declaration", in the answer's order.
    static std::vector<std::string> shown(const std::vector<SymbolUsePlace>& uses) {
        std::vector<std::string> out;
        for (const SymbolUsePlace& use : uses) {
            out.push_back(fs::u8path(use.file).filename().u8string() + ":" + std::to_string(use.line) + " " + useKindName(use.kind));
        }
        return out;
    }
    SymbolReferences references(const SymbolPlace& place) { return CppSymbolQueries(context_).references(place); }
    SymbolRename rename(const SymbolPlace& place, const std::string& name) { return CppSymbolQueries(context_).rename(place, name); }
    // A file's text with the rename applied.
    std::string after(const SymbolRename& renamed, const std::string& name) const {
        std::string text = texts_.at(name);
        for (const ClassEditFile& file : renamed.edit.files) {
            if (fs::path(file.path).filename() != fs::path(name)) {
                continue;
            }
            for (auto edit = file.edits.rbegin(); edit != file.edits.rend(); ++edit) {
                text.replace(edit->offset, edit->length, edit->text);
            }
        }
        return text;
    }

    fs::path dir_;
    std::map<std::string, std::string> texts_;
    CppSymbolQueries::Context context_;
};

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
    return text;
}

using Strings = std::vector<std::string>;

} // namespace

TEST_F(SymbolQueries, AMemberIsFoundInItsHeaderAndSourceWithItsKinds) {
    const SymbolReferences found = references(at("shape.cpp", "return |side_ *"));
    EXPECT_EQ(found.error, "");
    EXPECT_EQ(found.name, "side_");
    EXPECT_EQ(shown(found.uses), (Strings{ "shape.cpp:2 write", "shape.cpp:4 read", "shape.cpp:4 read", "shape.cpp:5 read", "shape.h:10 declaration" }));
    ASSERT_EQ(found.uses.size(), 5u);
    EXPECT_EQ(found.uses.back().lineText, "int side_ = 0;");
    EXPECT_EQ(found.uses.back().marks, (std::vector<std::pair<std::size_t, std::size_t>>{ { 4, 5 } }));
    EXPECT_TRUE(found.notSearched.empty());
}

TEST_F(SymbolQueries, AVirtualMethodsFamilyIsOneSymbolFromEitherEnd) {
    const Strings expected{ "circle.cpp:5 override", "circle.cpp:5 call", "circle.cpp:10 call",
                            "shape.cpp:4 definition", "shape.cpp:6 call", "shape.h:8 declaration" };
    EXPECT_EQ(shown(references(at("shape.h", "virtual int |area")).uses), expected);
    EXPECT_EQ(shown(references(at("circle.cpp", "c.|area()")).uses), expected);
    const SymbolRename renamed = rename(at("circle.cpp", "c.|area()"), "surface");
    ASSERT_FALSE(renamed.refusal) << renamed.refusal->text();
    EXPECT_EQ(renamed.edit.label, "Rename area to surface");
    EXPECT_EQ(after(renamed, "shape.h"), replaced(kShapeH, "int area(", "int surface("));
    EXPECT_EQ(after(renamed, "shape.cpp"), replaced(replaced(kShapeCpp, "::area", "::surface"), ".area", ".surface"));
    EXPECT_EQ(after(renamed, "circle.cpp"), replaced(kCircleCpp, "area()", "surface()"));
    EXPECT_FALSE(renamed.edit.ownChecks.empty());
}

TEST_F(SymbolQueries, ALocalAndAParameterStayInTheirFunction) {
    EXPECT_EQ(shown(references(at("circle.cpp", "int |total")).uses),
              (Strings{ "circle.cpp:9 declaration", "circle.cpp:10 write", "circle.cpp:14 read" }));
    const SymbolRename renamed = rename(at("circle.cpp", "= |count;"), "howMany");
    ASSERT_FALSE(renamed.refusal) << renamed.refusal->text();
    ASSERT_EQ(renamed.edit.files.size(), 1u);
    EXPECT_EQ(after(renamed, "circle.cpp"), replaced(kCircleCpp, "count", "howMany"));
}

TEST_F(SymbolQueries, AFreeFunctionIsRenamedWhereItIsDeclaredDefinedAndCalled) {
    const SymbolRename renamed = rename(at("circle.cpp", "|freeArea(c)"), "areaOf");
    ASSERT_FALSE(renamed.refusal) << renamed.refusal->text();
    EXPECT_EQ(after(renamed, "shape.h"), replaced(kShapeH, "freeArea", "areaOf"));
    EXPECT_EQ(after(renamed, "shape.cpp"), replaced(kShapeCpp, "freeArea", "areaOf"));
    EXPECT_EQ(after(renamed, "circle.cpp"), replaced(kCircleCpp, "freeArea", "areaOf"));
}

TEST_F(SymbolQueries, AClassTakesItsConstructorsAndDestructorAlong) {
    const SymbolRename renamed = rename(at("shape.h", "class |Shape"), "Figure");
    ASSERT_FALSE(renamed.refusal) << renamed.refusal->text();
    EXPECT_EQ(after(renamed, "shape.h"), replaced(kShapeH, "Shape", "Figure"));
    EXPECT_EQ(after(renamed, "shape.cpp"), replaced(kShapeCpp, "Shape", "Figure"));
    EXPECT_EQ(after(renamed, "circle.cpp"), replaced(kCircleCpp, "Shape", "Figure"));
}

TEST_F(SymbolQueries, AnEnumeratorIsFoundWithItsDeclaration) {
    EXPECT_EQ(shown(references(at("circle.cpp", "= Color::|red")).uses),
              (Strings{ "circle.cpp:11 read", "circle.cpp:14 read", "shape.h:3 declaration" }));
}

TEST_F(SymbolQueries, UnsavedTextCountsAndTheIndexNeedNotHaveSeenIt) {
    edit("shape.cpp", std::string("// a new first line\n") + kShapeCpp + "int more(Shape& s) { return s.side_; }\n");
    const SymbolReferences found = references(at("shape.h", "int |side_"));
    EXPECT_EQ(shown(found.uses), (Strings{ "shape.cpp:3 write", "shape.cpp:5 read", "shape.cpp:5 read", "shape.cpp:6 read",
                                           "shape.cpp:8 read", "shape.h:10 declaration" }));
}

TEST_F(SymbolQueries, AByteOrderMarkDoesNotShiftTheEdits) {
    write("shape.cpp", std::string("\xEF\xBB\xBF") + kShapeCpp);
    context_.index->updateFile(path("shape.cpp"));
    texts_["shape.cpp"] = kShapeCpp;   // as editors hold it
    const SymbolRename renamed = rename(at("shape.h", "int |side_"), "edge_");
    ASSERT_FALSE(renamed.refusal) << renamed.refusal->text();
    EXPECT_EQ(after(renamed, "shape.cpp"), replaced(kShapeCpp, "side_", "edge_"));
}

TEST_F(SymbolQueries, RefusalsSayWhyAndWhere) {
    const auto why = [this](const SymbolPlace& place, const std::string& name) {
        const SymbolRename renamed = rename(place, name);
        EXPECT_TRUE(renamed.edit.files.empty());
        return renamed.refusal ? renamed.refusal->text() : std::string("renamed");
    };
    EXPECT_EQ(why(at("shape.h", "int |side_"), "1st"), "a name can't start with a digit (shape.h:10)");
    EXPECT_NE(why(at("shape.h", "int |side_"), "area"), "renamed");
    EXPECT_NE(why(at("shape.h", "int |freeArea"), "Shape"), "renamed");
    EXPECT_NE(why(at("circle.cpp", "|TWICE(total)"), "THRICE").find("is a macro"), std::string::npos);
    EXPECT_NE(why(at("circle.cpp", "text.|clear"), "empty").find("outside the open folder"), std::string::npos);
    EXPECT_NE(why(at("circle.cpp", "return| "), "x"), "renamed");
    const RenameStart start = CppSymbolQueries(context_).prepareRename(at("shape.cpp", "Shape::~Sh|ape"));
    EXPECT_FALSE(start.refusal);
    EXPECT_EQ(start.placeholder, "Shape");
    EXPECT_EQ(start.offset, at("shape.cpp", "Shape::~|Shape").offset);
}

TEST_F(SymbolQueries, WhileTheProjectIsBeingIndexedReferencesSaySoAndRenameWaits) {
    context_.indexing = true;
    EXPECT_FALSE(references(at("shape.h", "int |side_")).notSearched.empty());
    EXPECT_NE(CppSymbolQueries(context_).prepareRename(at("shape.h", "int |side_")).refusal, std::nullopt);
    EXPECT_EQ(CppSymbolQueries(context_).prepareRename(at("circle.cpp", "int |total")).refusal, std::nullopt);
}
