// analyzeTemplates: the class and function templates a file instantiates. In-memory sources.

#include "cpptools_analysis/templateanalysis.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

using namespace cpptools_analysis;

namespace {

const char* kPath = "C:/analysis_test/templates.cpp";

const TemplateInfo* find(const TemplateAnalysis& result, const std::string& name) {
    for (const TemplateInfo& info : result.templates) {
        if (info.name == name) return &info;
    }
    return nullptr;
}

bool hasType(const TemplateInfo& info, const std::string& type) {
    return std::any_of(info.instantiations.begin(), info.instantiations.end(),
                       [&](const TemplateInstantiationInfo& i) { return i.type == type; });
}

}  // namespace

// A constructor template is a function template whose specialization is a constructor: clang refuses a plain
// GlobalDecl for one, which used to abort the process (src/lex/cpp_lexer.cpp hit it).
TEST(TemplateAnalysisTest, AConstructorTemplateIsAnalyzedWithAndWithoutAnObjectFile) {
    const std::string source =
        "struct Holder {\n"
        "    template <typename T> Holder(T v) : value(static_cast<int>(v)) {}\n"
        "    int value;\n"
        "};\n"
        "Holder h(2.5);\n";
    const TemplateAnalysis plain = analyzeTemplates(source, kPath);
    ASSERT_TRUE(plain.ok);
    const TemplateInfo* ctor = find(plain, "Holder::Holder");
    ASSERT_NE(ctor, nullptr);
    EXPECT_EQ(ctor->kind, TemplateInfo::Kind::Function);

    const std::string object = std::string(ANALYSIS_TEST_DATA_DIR) + "/box_msvc.obj";
    const TemplateAnalysis withObject = analyzeTemplates(source, kPath, {}, std::string(), object);
    ASSERT_TRUE(withObject.ok);
    EXPECT_NE(find(withObject, "Holder::Holder"), nullptr);
}

TEST(TemplateAnalysisTest, EachDistinctInstantiationOfAClassTemplateIsListedOnce) {
    const TemplateAnalysis result = analyzeTemplates(
        "namespace shapes {\n"
        "template <typename T> struct Box { T value; T get() const { return value; } };\n"
        "}\n"
        "shapes::Box<int> a;\n"
        "shapes::Box<int> b;\n"
        "shapes::Box<double> c;\n", kPath);

    ASSERT_TRUE(result.ok);
    const TemplateInfo* box = find(result, "shapes::Box");
    ASSERT_NE(box, nullptr);
    EXPECT_EQ(box->kind, TemplateInfo::Kind::Class);
    EXPECT_EQ(box->line, 2u);
    ASSERT_EQ(box->instantiations.size(), 2u);
    EXPECT_TRUE(hasType(*box, "shapes::Box<int>"));
    EXPECT_TRUE(hasType(*box, "shapes::Box<double>"));
    EXPECT_TRUE(box->instantiations[0].complete) << "a variable of the type needs its definition";
    EXPECT_EQ(box->instantiations[0].kind, TemplateInstantiationInfo::Kind::Implicit);
}

TEST(TemplateAnalysisTest, ACompleteClassInstantiationKnowsItsSizeAndMembers) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T> struct Pair { T a; T b; T sum() const { return a; } void swap(); };\n"
        "Pair<int> i;\n"
        "Pair<char> c;\n"
        "Pair<double>* named = nullptr;\n", kPath);

    ASSERT_TRUE(result.ok);
    const TemplateInfo* pair = find(result, "Pair");
    ASSERT_NE(pair, nullptr);
    auto of = [&](const std::string& type) -> const TemplateInstantiationInfo& {
        for (const auto& i : pair->instantiations) if (i.type == type) return i;
        ADD_FAILURE() << type;
        return pair->instantiations.front();
    };
    EXPECT_EQ(of("Pair<int>").sizeBytes, 8u);
    EXPECT_EQ(of("Pair<int>").alignBytes, 4u);
    EXPECT_EQ(of("Pair<char>").sizeBytes, 2u);
    EXPECT_EQ(of("Pair<int>").fieldCount, 2u);
    EXPECT_EQ(of("Pair<int>").methodCount, 2u) << "implicit constructors and operators are not counted";
    EXPECT_FALSE(of("Pair<double>").complete);
    EXPECT_EQ(of("Pair<double>").sizeBytes, 0u) << "a bare name has no layout";
}

TEST(TemplateAnalysisTest, DepthCountsHowDeeplyTheArgumentsNest) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T> struct Box { T v; };\n"
        "template <typename A, typename B> struct Two { A a; B b; };\n"
        "template <typename T> T id(T t) { return t; }\n"
        "Box<int> one;\n"
        "Box<Box<int>> two;\n"
        "Two<int, Box<Box<char>>> three;\n"
        "auto f = id<Box<int>>;\n", kPath);

    ASSERT_TRUE(result.ok);
    const TemplateInfo* box = find(result, "Box");
    ASSERT_NE(box, nullptr);
    auto depth = [&](const TemplateInfo* t, const std::string& type) -> std::size_t {
        for (const auto& i : t->instantiations) if (i.type == type) return i.depth;
        ADD_FAILURE() << type;
        return 99;
    };
    EXPECT_EQ(depth(box, "Box<int>"), 1u);
    EXPECT_EQ(depth(box, "Box<Box<int>>"), 2u);
    EXPECT_EQ(depth(find(result, "Two"), "Two<int, Box<Box<char>>>"), 3u);
    const TemplateInfo* id = find(result, "id");
    ASSERT_NE(id, nullptr);
    EXPECT_EQ(id->instantiations.front().depth, 2u) << "a function's arguments nest the same way";
}

TEST(TemplateAnalysisTest, ATemplateKnowsWhereItsDeclarationEnds) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T>\n"
        "struct Box {\n"
        "    T value;\n"
        "};\n"
        "template <typename T> T twice(T x) {\n"
        "    return x + x;\n"
        "}\n"
        "Box<int> b;\n"
        "int n = twice(2);\n", kPath);

    const TemplateInfo* box = find(result, "Box");
    ASSERT_NE(box, nullptr);
    EXPECT_EQ(box->line, 1u) << "the `template <...>` line, not the name's";
    EXPECT_EQ(box->endLine, 4u);
    const TemplateInfo* twice = find(result, "twice");
    ASSERT_NE(twice, nullptr);
    EXPECT_EQ(twice->line, 5u);
    EXPECT_EQ(twice->endLine, 7u);
}

TEST(TemplateAnalysisTest, AnInstantiationKnowsTheExactTextItIsWrittenAs) {
    const TemplateAnalysis result = analyzeTemplates(
        "namespace demo {\n"
        "template <typename T, int N = 1> struct Box { T value; };\n"
        "template <typename T> T twice(T x) { return x + x; }\n"
        "}\n"
        "int x;   demo::Box<int, 2> b;\n"
        "int y = 1 + demo::twice(7);\n", kPath);

    const TemplateInfo* box = find(result, "demo::Box");
    ASSERT_NE(box, nullptr);
    ASSERT_EQ(box->instantiations.size(), 1u);
    EXPECT_EQ(box->instantiations[0].line, 5u);
    EXPECT_EQ(box->instantiations[0].column, 10u) << "from `demo::`, not from `Box` or the variable";
    EXPECT_EQ(box->instantiations[0].endLine, 5u);
    EXPECT_EQ(box->instantiations[0].endColumn, 10u + std::string("demo::Box<int, 2>").size());

    const TemplateInfo* twice = find(result, "demo::twice");
    ASSERT_NE(twice, nullptr);
    ASSERT_EQ(twice->instantiations.size(), 1u);
    EXPECT_EQ(twice->instantiations[0].line, 6u);
    EXPECT_EQ(twice->instantiations[0].column, 13u) << "from `demo::twice`, without its call";
    EXPECT_EQ(twice->instantiations[0].endColumn, 13u + std::string("demo::twice").size());
}

// A deduced call whose result type is another instantiation: the call is where the function is needed.
TEST(TemplateAnalysisTest, ADeducedCallInAnAutoInitializerIsFoundByItsName) {
    const TemplateAnalysis result = analyzeTemplates(
        "namespace demo {\n"
        "template <typename A, typename B> struct Pair { A first; B second; };\n"
        "template <typename A, typename B> Pair<A, B> makePair(A a, B b) { return Pair<A, B>{ a, b }; }\n"
        "}\n"
        "int useB() {\n"
        "    auto made = demo::makePair(1, 2.0);\n"
        "    return static_cast<int>(made.second);\n"
        "}\n", kPath);

    const TemplateInfo* make = find(result, "demo::makePair");
    ASSERT_NE(make, nullptr);
    ASSERT_EQ(make->instantiations.size(), 1u);
    EXPECT_EQ(make->instantiations[0].line, 6u);
    EXPECT_EQ(make->instantiations[0].column, 17u);
    EXPECT_EQ(make->instantiations[0].endColumn, 17u + std::string("demo::makePair").size());
}

TEST(TemplateAnalysisTest, APointerToAnInstantiationIsNotComplete) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T> struct Box { T value; };\n"
        "Box<int>* p = nullptr;\n", kPath);
    const TemplateInfo* box = find(result, "Box");
    ASSERT_NE(box, nullptr);
    ASSERT_EQ(box->instantiations.size(), 1u);
    EXPECT_FALSE(box->instantiations[0].complete);
    EXPECT_EQ(box->instantiations[0].line, 2u) << "a name-only use still knows where it is written";
    EXPECT_EQ(box->instantiations[0].column, 1u);
    EXPECT_EQ(box->instantiations[0].endColumn, 1u + std::string("Box<int>").size());
}

TEST(TemplateAnalysisTest, FunctionTemplatesListTheirArguments) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T> T twice(T x) { return x + x; }\n"
        "int a = twice(1);\n"
        "double b = twice(2.5);\n"
        "int c = twice<int>(3);\n", kPath);

    const TemplateInfo* twice = find(result, "twice");
    ASSERT_NE(twice, nullptr);
    EXPECT_EQ(twice->kind, TemplateInfo::Kind::Function);
    ASSERT_EQ(twice->instantiations.size(), 2u) << "twice<int> once, though written two ways";
    EXPECT_TRUE(hasType(*twice, "<int>"));
    EXPECT_TRUE(hasType(*twice, "<double>"));
}

TEST(TemplateAnalysisTest, ExplicitSpecializationsAndInstantiationsAreToldApart) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T> struct Traits { static const int size = 1; };\n"
        "template <> struct Traits<char> { static const int size = 2; };\n"
        "template struct Traits<long>;\n"
        "int n = Traits<int>::size;\n", kPath);

    const TemplateInfo* traits = find(result, "Traits");
    ASSERT_NE(traits, nullptr);
    auto kindOf = [&](const std::string& type) {
        for (const TemplateInstantiationInfo& i : traits->instantiations) {
            if (i.type == type) return i.kind;
        }
        return TemplateInstantiationInfo::Kind::Implicit;
    };
    EXPECT_EQ(kindOf("Traits<char>"), TemplateInstantiationInfo::Kind::ExplicitSpecialization);
    EXPECT_EQ(kindOf("Traits<long>"), TemplateInstantiationInfo::Kind::ExplicitInstantiation);
    EXPECT_EQ(kindOf("Traits<int>"), TemplateInstantiationInfo::Kind::Implicit);
}

TEST(TemplateAnalysisTest, AnExplicitSpecializationKnowsTheTextItIsDeclaredAs) {
    const TemplateAnalysis result = analyzeTemplates(
        "template <typename T> struct Box { T v; };\n"
        "template <>\n"
        "struct Box<bool> { bool v; };\n", kPath);
    const TemplateInfo* box = find(result, "Box");
    ASSERT_NE(box, nullptr);
    ASSERT_EQ(box->instantiations.size(), 1u);
    const TemplateInstantiationInfo& spec = box->instantiations[0];
    EXPECT_EQ(spec.line, 3u);
    EXPECT_EQ(spec.column, 8u) << "from `Box<bool>` after `struct `";
    EXPECT_EQ(spec.endLine, 3u);
    EXPECT_EQ(spec.endColumn, 8u + std::string("Box<bool>").size());
}

TEST(TemplateAnalysisTest, OnlyTemplatesDeclaredUnderTheFolderAreKept) {
    const std::string source =
        "template <typename T> struct Mine { T v; };\n"
        "Mine<int> m;\n";
    EXPECT_NE(find(analyzeTemplates(source, kPath, {}, "C:/analysis_test"), "Mine"), nullptr);
    EXPECT_EQ(find(analyzeTemplates(source, kPath, {}, "C:/elsewhere"), "Mine"), nullptr);
}

// An include written "../external/ext.h" from inside the folder is not under that folder, though its spelling starts with it.
TEST(TemplateAnalysisTest, ADotDotIncludeIsJudgedByWhereItReallyIs) {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / ("template_dotdot_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(base / "proj");
    fs::create_directories(base / "external");
    std::ofstream(base / "external" / "ext.h") << "#pragma once\ntemplate <typename T> struct Outside { T v; };\n";
    const std::string source = "#include \"../external/ext.h\"\nOutside<int> o;\n";
    const std::string path = (base / "proj" / "m.cpp").generic_string();

    const TemplateAnalysis inside = analyzeTemplates(source, path, {}, (base / "proj").generic_string());
    EXPECT_TRUE(inside.ok);
    EXPECT_EQ(find(inside, "Outside"), nullptr) << "declared beside the folder, not in it";

    const TemplateAnalysis both = analyzeTemplates(source, path, {}, base.generic_string());
    const TemplateInfo* outside = find(both, "Outside");
    ASSERT_NE(outside, nullptr);
    EXPECT_EQ(outside->file.find(".."), std::string::npos) << outside->file;
    EXPECT_EQ(outside->file, (base / "external" / "ext.h").generic_string());

    std::error_code ec;
    fs::remove_all(base, ec);
}

// A use written in a header knows which line of the analyzed file brought the header in, directly or through another.
TEST(TemplateAnalysisTest, AUseInAHeaderKnowsTheIncludeLineThatBroughtItIn) {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / ("template_incline_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(base);
    std::ofstream(base / "box.h") << "#pragma once\ntemplate <typename T> struct Box { T v; };\ntemplate <> struct Box<bool> { bool flag; };\n";
    std::ofstream(base / "wrap.h") << "#pragma once\n#include \"box.h\"\n";
    const std::string source = "// first\n#include \"wrap.h\"\nBox<int> a;\n";
    const TemplateAnalysis result = analyzeTemplates(source, (base / "m.cpp").generic_string());

    const TemplateInfo* box = find(result, "Box");
    ASSERT_NE(box, nullptr);
    for (const TemplateInstantiationInfo& inst : box->instantiations) {
        if (inst.type == "Box<bool>") {
            EXPECT_EQ(inst.file, (base / "box.h").generic_string());
            EXPECT_EQ(inst.line, 3u);
            EXPECT_EQ(inst.includeLine, 2u) << "the main file's `#include \"wrap.h\"`, which reaches box.h";
        } else if (inst.type == "Box<int>") {
            EXPECT_EQ(inst.includeLine, 0u) << "written in the file itself";
        }
    }

    std::error_code ec;
    fs::remove_all(base, ec);
}

// Code size from a real MSVC object: data/box_msvc.obj is `cl /c /Od /EHsc` of data/box_msvc.cpp. Its COMDATs (bytes):
// Box<int>: ctor(int) 42, set 22, dtor 21, get 14, tag 11; Box<double>: ctor() 39, dtor 21, tag 11; twice<int> 17.
namespace {

std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

const TemplateInstantiationInfo* instance(const TemplateInfo& info, const std::string& type) {
    for (const TemplateInstantiationInfo& i : info.instantiations) {
        if (i.type == type) {
            return &i;
        }
    }
    return nullptr;
}

}  // namespace

TEST(TemplateAnalysisTest, CodeBytesAreTheSumOfTheMembersCOMDATsInTheObjectFile) {
    const std::filesystem::path dir(ANALYSIS_TEST_DATA_DIR);
    const TemplateAnalysis result = analyzeTemplates(readFile(dir / "box_msvc.cpp"), (dir / "box_msvc.cpp").generic_string(), {}, "",
                                                     (dir / "box_msvc.obj").generic_string());
    ASSERT_TRUE(result.ok);
    EXPECT_TRUE(result.codeSizesKnown);

    const TemplateInfo* box = find(result, "demo::Box");
    ASSERT_NE(box, nullptr);
    const TemplateInstantiationInfo* ofInt = instance(*box, "demo::Box<int>");
    const TemplateInstantiationInfo* ofDouble = instance(*box, "demo::Box<double>");
    ASSERT_NE(ofInt, nullptr);
    ASSERT_NE(ofDouble, nullptr);
    EXPECT_EQ(ofInt->codeBytes, 42u + 22u + 21u + 14u + 11u);
    EXPECT_EQ(ofDouble->codeBytes, 39u + 21u + 11u) << "only the members the object emitted: the default constructor, not set/get";

    const TemplateInfo* twice = find(result, "demo::twice");
    ASSERT_NE(twice, nullptr);
    ASSERT_EQ(twice->instantiations.size(), 1u);
    EXPECT_EQ(twice->instantiations[0].codeBytes, 17u);
}

TEST(TemplateAnalysisTest, WithoutAnObjectFileCodeBytesAreZeroAndNotKnown) {
    const std::filesystem::path dir(ANALYSIS_TEST_DATA_DIR);
    const TemplateAnalysis none = analyzeTemplates(readFile(dir / "box_msvc.cpp"), (dir / "box_msvc.cpp").generic_string());
    EXPECT_FALSE(none.codeSizesKnown);
    const TemplateAnalysis missing = analyzeTemplates(readFile(dir / "box_msvc.cpp"), (dir / "box_msvc.cpp").generic_string(), {}, "",
                                                      (dir / "nope.obj").generic_string());
    EXPECT_TRUE(missing.ok);
    EXPECT_FALSE(missing.codeSizesKnown);
    const TemplateInfo* box = find(none, "demo::Box");
    ASSERT_NE(box, nullptr);
    EXPECT_EQ(box->instantiations[0].codeBytes, 0u);
}
