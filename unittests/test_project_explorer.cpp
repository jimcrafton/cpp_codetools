// ProjectExplorer: the explorer's chrome (Resources/explorer.newui), its four views, the filter and what a
// double-click opens, over a folder on disk. No window: the controller's own API and the controls' delegates
// are exercised, not synthetic mouse or keyboard input. Indexing runs on the test's own thread
// (setBackground(false)) since there is no run loop to deliver a background result.

#include "../extension/NativeEditControls/CppDiagnostics.h"
#include "../extension/NativeEditControls/ProjectExplorer.h"
#include "../extension/NativeEditControls/WorkspaceInfo.h"
#include "test_args.h"

#include <cmakemodel/fileapi.h>
#include <cmakemodel/model.h>
#include <cpptools/compileflags.h>
#include <cpptools/projectindex.h>

#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <any>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>

using namespace CodeToolsVsix;
namespace fs = std::filesystem;

namespace {

// Every explorer in these tests would otherwise save its index under the real %LOCALAPPDATA%, one file per temp folder.
class PrivateCacheFolder : public ::testing::Environment {
public:
    void SetUp() override {
        folder_ = fs::temp_directory_path() / ("explorer_test_cache_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ProjectExplorer::setCacheFolder(folder_.string());
    }
    void TearDown() override {
        ProjectExplorer::setCacheFolder(std::string());
        std::error_code ec;
        fs::remove_all(folder_, ec);
    }

private:
    fs::path folder_;
};

const ::testing::Environment* const privateCacheFolder = ::testing::AddGlobalTestEnvironment(new PrivateCacheFolder);

struct Opened
{
    std::string path;
    std::size_t line = 0;
    std::size_t endLine = 0;
    std::size_t column = 0;
    std::size_t endColumn = 0;
    int calls = 0;
};

class ProjectExplorerTest : public ::testing::Test {
protected:
    void SetUp() override {
        static int counter = 0;
        dir_ = fs::temp_directory_path() / ("project_explorer_" + std::to_string(++counter) + "_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir_);
        write("a.h",
            "#pragma once\n"
            "namespace shapes {\n"
            "class Shape { public: virtual ~Shape(); virtual double area() const = 0; };\n"
            "class Circle : public Shape { public: double area() const override; };\n"
            "}\n");
        write("b.cpp", "#include \"a.h\"\nnamespace shapes { Shape::~Shape() {} double Circle::area() const { return 1.0; } }\n");
        write("docs/readme.md", "hello");

        root_ = std::make_unique<newui::RootView>(nullptr, newui::Rect(0, 0, 380, 700), "explorerTest");
        root_->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        explorer_ = std::make_unique<ProjectExplorer>(*root_);
        explorer_->setBackground(false);
        explorer_->setOpenHandler([this](const std::string& path, std::size_t line, std::size_t endLine, std::size_t column,
                                            std::size_t endColumn) {
            opened_.endColumn = endColumn;
            opened_.path = path;
            opened_.line = line;
            opened_.endLine = endLine;
            opened_.column = column;
            ++opened_.calls;
            return true;
        });
    }

    void TearDown() override {
        explorer_.reset();
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    void write(const std::string& relative, const std::string& text) {
        fs::create_directories((dir_ / relative).parent_path());
        std::ofstream(dir_ / relative, std::ios::binary | std::ios::trunc) << text;
    }

    // What CMake would have written for a build under dir_/build: the small fixture reply.
    void addCMakeReply(const std::string& buildDir = "build") {
        fs::create_directories(dir_ / buildDir);
        fs::copy(fs::path(EXPLORER_TEST_FIXTURES) / "ninja" / ".cmake", dir_ / buildDir / ".cmake",
                 fs::copy_options::recursive);
    }

    std::vector<std::string> rows(const std::vector<std::size_t>& parent = {}) {
        ExplorerTreeModel* model = explorer_->model();
        std::vector<std::string> shown;
        for (std::size_t i = 0; i < model->childCount(parent); ++i) {
            std::vector<std::size_t> path = parent;
            path.push_back(i);
            shown.push_back(std::any_cast<std::string>(model->value(path)));
        }
        return shown;
    }

    bool hasRow(const std::vector<std::string>& shown, const std::string& prefix) {
        for (const std::string& row : shown) {
            if (row.compare(0, prefix.size(), prefix) == 0) return true;
        }
        return false;
    }

    fs::path dir_;
    std::unique_ptr<newui::RootView> root_;
    std::unique_ptr<ProjectExplorer> explorer_;
    Opened opened_;
};

}  // namespace

TEST_F(ProjectExplorerTest, LoadsItsChromeAndOffersTheFourViews) {
    ASSERT_TRUE(explorer_->loaded());
    ASSERT_NE(explorer_->modeControl(), nullptr);
    ASSERT_EQ(explorer_->modeControl()->segments().size(), 4u);
    EXPECT_EQ(explorer_->modeControl()->segments()[0], "Files");
    EXPECT_EQ(explorer_->modeControl()->segments()[2], "Products");
    EXPECT_NE(explorer_->filterField(), nullptr);
    EXPECT_NE(explorer_->treeView(), nullptr);
    EXPECT_EQ(explorer_->mode(), ExplorerMode::Symbols) << "the default view setting";
    EXPECT_EQ(explorer_->modeControl()->selectedIndex(), 1u);
}

TEST_F(ProjectExplorerTest, WithNothingOpenItSaysSo) {
    EXPECT_EQ(explorer_->statusText(), "No folder or solution is open.");
    EXPECT_EQ(explorer_->rootName(), "");
    const auto shown = rows();
    ASSERT_EQ(shown.size(), 1u);
    EXPECT_NE(shown[0].find("Open a folder"), std::string::npos);
}

TEST_F(ProjectExplorerTest, TheRootBarNamesTheFolderAndItsPath) {
    explorer_->setRoot(dir_.generic_string());

    EXPECT_EQ(explorer_->rootName(), dir_.filename().string());
    EXPECT_EQ(explorer_->rootPath(), dir_.string());
    EXPECT_EQ(explorer_->root(), dir_.generic_string());
}

TEST_F(ProjectExplorerTest, SymbolsComeFromTheIndexAndTheStatusSaysHowMany) {
    explorer_->setRoot(dir_.generic_string());

    const auto top = rows();
    ASSERT_EQ(top.size(), 1u);
    EXPECT_EQ(top[0], "namespace shapes");
    const auto inside = rows({ 0 });
    EXPECT_TRUE(hasRow(inside, "class Circle"));
    EXPECT_TRUE(hasRow(inside, "class Shape"));
    EXPECT_NE(explorer_->statusText().find("files,"), std::string::npos) << explorer_->statusText();
    EXPECT_NE(explorer_->statusText().find("symbols"), std::string::npos);
    EXPECT_NE(explorer_->statusText().find("No CMake build tree"), std::string::npos);
}

TEST_F(ProjectExplorerTest, TheFilesViewListsTheFolderWithoutBuildOutput) {
    write("build/junk.txt", "x");
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Files);

    const auto shown = rows();
    EXPECT_TRUE(hasRow(shown, "docs/"));
    EXPECT_TRUE(hasRow(shown, "a.h"));
    EXPECT_TRUE(hasRow(shown, "b.cpp"));
    EXPECT_FALSE(hasRow(shown, "build/"));
    EXPECT_FALSE(hasRow(shown, "b.cpp   not built")) << "without a CMake model nothing can be called not built";
}

TEST_F(ProjectExplorerTest, WithACMakeModelFilesNoProductBuildsAreFlagged) {
    addCMakeReply();
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Files);

    const auto shown = rows();
    EXPECT_TRUE(hasRow(shown, "b.cpp   not built"));
    EXPECT_FALSE(hasRow(shown, "a.h   not built")) << "a header is not judged";
    EXPECT_NE(explorer_->statusText().find("CMake: build"), std::string::npos) << explorer_->statusText();
}

TEST_F(ProjectExplorerTest, TheProductsViewShowsWhatCMakeDescribes) {
    addCMakeReply();
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Products);

    const auto groups = rows();
    ASSERT_EQ(groups.size(), 4u);
    EXPECT_EQ(groups[0], "Applications   (1)");
    EXPECT_EQ(groups[1], "Libraries   (1)") << "core; the 'objs' object library is an input, not a product";
    EXPECT_EQ(groups[2], "Tests   (1)");
    EXPECT_EQ(groups[3], "Tools   (1)");
}

TEST_F(ProjectExplorerTest, TheSelectedProductIsAProgramOrNothing) {
    addCMakeReply();
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Products);
    EXPECT_EQ(explorer_->selectedProduct(), "");
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0 });
    const std::string app = explorer_->model()->nodeAt({ 0, 0 })->text;
    EXPECT_EQ(explorer_->selectedProduct(), app);
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 1, 0 });
    EXPECT_EQ(explorer_->selectedProduct(), "") << "a library";
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0 });
    explorer_->setMode(ExplorerMode::Files);
    EXPECT_EQ(explorer_->selectedProduct(), "") << "another view";
}

TEST_F(ProjectExplorerTest, WithoutACMakeBuildTreeProductsExplainsWhy) {
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Products);

    const auto shown = rows();
    ASSERT_EQ(shown.size(), 1u);
    EXPECT_NE(shown[0].find("No CMake build folder"), std::string::npos);
}

// A preset may build anywhere (out/ninja-debug here), and the folder is often opened before its first configure.
TEST_F(ProjectExplorerTest, TheHostsBuildFolderIsReadOnceItIsConfigured) {
    const std::string buildDir = (dir_ / "out" / "ninja-debug").generic_string();
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Products);
    explorer_->setBuildDir(buildDir);
    ASSERT_EQ(rows().size(), 1u) << "not configured yet";
    EXPECT_NE(rows()[0].find("No CMake build folder"), std::string::npos);

    addCMakeReply("out/ninja-debug");
    explorer_->setBuildDir(buildDir);   // the host's configure ended
    ASSERT_EQ(rows().size(), 4u);
    EXPECT_EQ(rows()[0], "Applications   (1)");
    EXPECT_NE(explorer_->statusText().find("CMake: ninja-debug"), std::string::npos) << explorer_->statusText();
}

TEST_F(ProjectExplorerTest, TheHostsBuildFolderWinsOverTheUsualPlacesAndEndsWithItsFolder) {
    addCMakeReply();   // build/
    addCMakeReply("out/release");
    explorer_->setRoot(dir_.generic_string());
    EXPECT_NE(explorer_->statusText().find("CMake: build"), std::string::npos) << explorer_->statusText();
    explorer_->setBuildDir((dir_ / "out" / "release").generic_string());
    EXPECT_NE(explorer_->statusText().find("CMake: release"), std::string::npos) << explorer_->statusText();
    explorer_->setRoot(dir_.generic_string());
    EXPECT_NE(explorer_->statusText().find("CMake: build"), std::string::npos) << "setRoot forgets it: " << explorer_->statusText();
}

TEST_F(ProjectExplorerTest, AConfiguredButUndescribedBuildGetsAQueryAndAnExplanation) {
    write("build/CMakeCache.txt", "# configured\n");
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Products);

    const auto shown = rows();
    ASSERT_EQ(shown.size(), 1u);
    EXPECT_NE(shown[0].find("configure the project once"), std::string::npos);
    EXPECT_TRUE(fs::exists(dir_ / "build" / ".cmake" / "api" / "v1" / "query" / "codemodel-v2"))
        << "so its next configure writes the reply";
}

TEST_F(ProjectExplorerTest, AnalysisIncludesRanksHeadersByWhatTheyRebuildAndHintsAtUnneededIncludes) {
    write("unused.h", "#pragma once\ninline int unusedFn() { return 0; }\n");
    write("user.cpp", "#include \"a.h\"\n#include \"unused.h\"\nint main() { shapes::Circle c; (void)c; return 0; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);

    const auto groups = rows();
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_TRUE(hasRow(groups, "Most expensive headers"));
    EXPECT_TRUE(hasRow(groups, "Includes that may be unneeded"));
    const auto headers = rows({ 0 });
    ASSERT_GE(headers.size(), 2u);
    EXPECT_TRUE(hasRow({ headers[0] }, "a.h")) << "included by b.cpp and user.cpp: first";
    EXPECT_EQ(headers[0], "a.h   2") << "the translation units it reaches: b.cpp and user.cpp";
    const auto includers = rows({ 0, 0 });
    EXPECT_EQ(includers.size(), 2u);
    const auto hints = rows({ 1 });
    ASSERT_EQ(hints.size(), 1u);
    EXPECT_NE(hints[0].find("user.cpp"), std::string::npos);
    EXPECT_NE(hints[0].find("unused.h"), std::string::npos);
}

TEST_F(ProjectExplorerTest, AnalysisIncludesPerFileOpensOntoWhatAFileIncludes) {
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setIncludeView(IncludeView::PerFile);

    const auto files = rows();
    ASSERT_TRUE(hasRow(files, "b.cpp"));
    std::size_t at = 0;
    while (files[at].compare(0, 5, "b.cpp") != 0) ++at;
    const auto includes = rows({ at });
    ASSERT_EQ(includes.size(), 1u);
    EXPECT_EQ(includes[0].compare(0, 3, "a.h"), 0) << includes[0];

    explorer_->setFilter(L"a.h");
    EXPECT_EQ(rows().size(), 1u) << "only the file whose path matches";
}

TEST_F(ProjectExplorerTest, TheDetailPaneGrowsToFitAPlainTextCardWithinALimit) {
    for (const char* name : { "c1.cpp", "c2.cpp", "c3.cpp", "c4.cpp", "c5.cpp" }) write(name, "#include \"a.h\"\nint f() { return 0; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);

    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0 });   // a.h: seven includers
    const float grown = explorer_->cardHost()->desiredSize().height;
    EXPECT_GT(grown, ProjectExplorer::kCardMinHeight) << "its includers need more lines than the usual pane has";
    EXPECT_LE(grown, ProjectExplorer::kCardMaxHeight);

    explorer_->setAnalysisTab(AnalysisTab::Macros);
    write("m.cpp", "#define ONE 1\nint a = ONE;\n");
    explorer_->setActiveFile((dir_ / "m.cpp").generic_string());
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0, 0 });   // a macro use: a tinted card
    EXPECT_EQ(explorer_->cardHost()->desiredSize().height, ProjectExplorer::kCardMinHeight) << "the other cards keep the usual height";
}

TEST_F(ProjectExplorerTest, IncludesCardOfAHeaderNamesTheFilesThatMayNotNeedIt) {
    write("unused.h", "#pragma once\ninline int unusedFn() { return 0; }\n");
    write("user.cpp", "#include \"a.h\"\n#include \"unused.h\"\nint main() { shapes::Circle c; (void)c; return 0; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);

    const auto headers = rows({ 0 });
    ASSERT_GE(headers.size(), 2u);
    ASSERT_TRUE(headers[0].compare(0, 3, "a.h") == 0 && headers[1].compare(0, 8, "unused.h") == 0) << "by translation units: a.h, then unused.h";

    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 1 });   // unused.h
    std::wstring text = newui::toWideString(explorer_->cardText()->model().text());
    EXPECT_NE(text.find(L"May not need this include"), std::wstring::npos) << "a hint, worded as one";
    EXPECT_NE(text.find(L"user.cpp, line 2"), std::wstring::npos);

    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0 });   // a.h: everything uses it
    text = newui::toWideString(explorer_->cardText()->model().text());
    EXPECT_EQ(text.find(L"May not need"), std::wstring::npos);
    EXPECT_EQ(text.find(L"may not need"), std::wstring::npos);
}

TEST_F(ProjectExplorerTest, IncludesCardOfASourceFileListsItsIncludesItMayNotNeed) {
    write("unused.h", "#pragma once\ninline int unusedFn() { return 0; }\n");
    write("user.cpp", "#include \"a.h\"\n#include \"unused.h\"\nint main() { shapes::Circle c; (void)c; return 0; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setIncludeView(IncludeView::PerFile);

    const auto files = rows();
    std::size_t user = 0;
    while (user < files.size() && files[user].compare(0, 8, "user.cpp") != 0) ++user;
    ASSERT_LT(user, files.size());
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ user });
    std::wstring text = newui::toWideString(explorer_->cardText()->model().text());
    EXPECT_NE(text.find(L"Includes it may not need"), std::wstring::npos);
    EXPECT_NE(text.find(L"unused.h, line 2"), std::wstring::npos);
    EXPECT_EQ(text.find(L"a.h, line"), std::wstring::npos) << "a.h is used";

    std::size_t b = 0;
    while (b < files.size() && files[b].compare(0, 5, "b.cpp") != 0) ++b;
    ASSERT_LT(b, files.size());
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ b });
    EXPECT_EQ(newui::toWideString(explorer_->cardText()->model().text()).find(L"may not need"), std::wstring::npos) << "nothing to prune in b.cpp";
}

TEST_F(ProjectExplorerTest, AnalysisMacrosListsTheMacrosOfTheActiveFileFirst) {
    write("macros.cpp",
        "#define MIN(a, b) ((a) < (b) ? (a) : (b))\n"
        "#define MAX(a, b) ((a) > (b) ? (a) : (b))\n"
        "#define CLAMP(v, lo, hi) MAX((lo), MIN((v), (hi)))\n"
        "#define FEATURE 0\n"
        "int i = 0, j = 1;\n"
        "int w = CLAMP(i, 0, 9);\n"
        "int m = MAX(i++, j);\n"
        "#if FEATURE\n"
        "int off;\n"
        "#endif\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Macros);
    explorer_->setActiveFile((dir_ / "macros.cpp").generic_string());

    const auto groups = rows();
    ASSERT_EQ(groups.size(), 3u) << "the macros, the inactive regions, the arguments evaluated twice";
    EXPECT_TRUE(hasRow(groups, "Macros used in macros.cpp"));
    EXPECT_TRUE(hasRow(groups, "Inactive regions"));
    EXPECT_TRUE(hasRow(groups, "Evaluated more than once"));

    const auto macros = rows({ 0 });
    ASSERT_GE(macros.size(), 2u);
    EXPECT_NE(macros[0].find("CLAMP"), std::string::npos) << "first met: " << macros[0];
    EXPECT_NE(macros[0].find("1 use · 3 levels"), std::string::npos) << macros[0];
    EXPECT_NE(macros[1].find("MAX"), std::string::npos) << macros[1];
    const auto dependencies = rows({ 0, 0, 0 });
    ASSERT_EQ(dependencies.size(), 2u) << "under the CLAMP use: the macros its body brought in";
    EXPECT_EQ(dependencies[0].compare(0, 3, "MAX"), 0) << dependencies[0];
    EXPECT_EQ(dependencies[1].compare(0, 3, "MIN"), 0) << dependencies[1];
    EXPECT_EQ(explorer_->model()->nodeAt({ 0, 0, 0, 1 })->line, 1u) << "MIN opens its #define";
    EXPECT_TRUE(explorer_->model()->nodeAt({ 0, 0, 0, 1 })->openOnSelect);
    const auto uses = rows({ 0, 1 });
    ASSERT_EQ(uses.size(), 1u);
    EXPECT_NE(uses[0].find("MAX(i++, j)"), std::string::npos) << uses[0];

    ExplorerTreeModel* model = explorer_->model();
    EXPECT_EQ(model->nodeAt({ 0, 1 })->line, 2u) << "a macro opens its #define";
    EXPECT_TRUE(model->nodeAt({ 0, 1 })->openOnSelect);
    EXPECT_EQ(explorerIconFor(*model->nodeAt({ 0, 1 })).name, "symbols/macro");
    EXPECT_EQ(model->nodeAt({ 0, 1, 0 })->line, 7u) << "a use opens its file at its line";
    EXPECT_TRUE(model->nodeAt({ 0, 1, 0 })->openOnSelect) << "one click, like the rest";
    EXPECT_TRUE(model->nodeAt({ 1, 0 })->openOnSelect) << "an inactive region";
    EXPECT_EQ(model->nodeAt({ 0, 1, 0 })->path, (dir_ / "macros.cpp").generic_string());
    EXPECT_NE(rows({ 1 })[0].find("#if FEATURE"), std::string::npos);
}

TEST_F(ProjectExplorerTest, SelectingAUseShowsWhatItBecameTintedByMacroAndOpensItsMacros) {
    write("macros.cpp",
        "#define MIN(a, b) ((a) < (b) ? (a) : (b))\n"
        "#define MAX(a, b) ((a) > (b) ? (a) : (b))\n"
        "#define CLAMP(v, lo, hi) MAX((lo), MIN((v), (hi)))\n"
        "int w = CLAMP(width, 0, 9);\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Macros);
    explorer_->setActiveFile((dir_ / "macros.cpp").generic_string());

    EXPECT_FALSE(explorer_->cardHost()->isVisible()) << "nothing selected";
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0, 0 });   // the CLAMP use
    EXPECT_TRUE(explorer_->cardHost()->isVisible());
    EXPECT_FALSE(explorer_->cardStepsControl()->isVisible());
    const std::wstring text = newui::toWideString(explorer_->cardText()->model().text());
    EXPECT_NE(text.find(L"width"), std::wstring::npos);
    EXPECT_EQ(text.find(L"MIN"), std::wstring::npos) << "fully expanded";
    EXPECT_FALSE(explorer_->cardText()->styledRanges().empty()) << "parts tinted by the macro that wrote them";
    EXPECT_TRUE(explorer_->treeView()->controller().isExpanded({ 0, 0, 0 })) << "its macros open";

    explorer_->treeView()->clearSelection();
    EXPECT_FALSE(explorer_->cardHost()->isVisible());
}

TEST_F(ProjectExplorerTest, AnalysisTemplatesListsTheProjectTemplatesTheActiveFileInstantiates) {
    write("external/ext.h", "#pragma once\ntemplate <typename T> struct Outside { T v; };\n");   // not under the project root
    write("proj/boxes.cpp",
        "#include \"../external/ext.h\"\n"
        "template <typename T> struct Box { T value; T get() const { return value; } };\n"
        "template <typename T> T twice(T x) { return x + x; }\n"
        "int main() {\n"
        "    Box<int> a; Box<double> b; Box<int> again; Outside<int> o;\n"
        "    return a.get() + twice(2) + static_cast<int>(b.get()) + again.get() + o.v;\n"
        "}\n");
    explorer_->setBackground(false);
    explorer_->setRoot((dir_ / "proj").generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Templates);
    explorer_->setActiveFile((dir_ / "proj" / "boxes.cpp").generic_string());

    const auto groups = rows();
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_TRUE(hasRow(groups, "Templates instantiated"));
    const auto templates = rows({ 0 });
    ASSERT_EQ(templates.size(), 2u) << "Box and twice; Outside is declared beyond the project root";
    EXPECT_EQ(templates[0], "class Box   2") << "two distinct instantiations, most first";
    EXPECT_TRUE(hasRow(templates, "function twice") || hasRow(templates, "twice"));
    for (const std::string& row : templates) EXPECT_EQ(row.find("Outside"), std::string::npos) << row;
    const auto boxes = rows({ 0, 0 });
    ASSERT_EQ(boxes.size(), 2u) << "Box<int> once, though it is made twice";
    EXPECT_NE(boxes[0].find("Box<int>"), std::string::npos) << boxes[0];
    EXPECT_NE(boxes[1].find("Box<double>"), std::string::npos) << boxes[1];

    ExplorerTreeModel* model = explorer_->model();
    EXPECT_EQ(model->nodeAt({ 0, 0 })->path, (dir_ / "proj" / "boxes.cpp").generic_string()) << "a template opens where it is declared";
    EXPECT_EQ(model->nodeAt({ 0, 0 })->line, 2u);
    EXPECT_EQ(model->nodeAt({ 0, 0 })->endLine, 2u) << "the declaration is one line, which is also what gets highlighted";
    ASSERT_TRUE(explorer_->activate({ 0, 0 }));
    EXPECT_EQ(opened_.line, 2u);
    EXPECT_EQ(opened_.endLine, 2u) << "the declaration's lines travel with the open request";

    ASSERT_TRUE(explorer_->activate({ 0, 0, 0 }));   // Box<int>, the first use: `Box<int> a;` on line 5 of the source
    EXPECT_EQ(opened_.line, 5u);
    EXPECT_EQ(opened_.column, 5u) << "where `Box<int>` starts, after `    `";
    EXPECT_EQ(opened_.endLine, 5u);
    EXPECT_EQ(opened_.endColumn, 13u) << "and just past its `>`: the exact text travels with the open request";

    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0 });
    EXPECT_TRUE(explorer_->cardHost()->isVisible());
    const std::wstring text = newui::toWideString(explorer_->cardText()->model().text());
    EXPECT_NE(text.find(L"declared at boxes.cpp:2"), std::wstring::npos);
    EXPECT_NE(text.find(L"2 distinct instantiations"), std::wstring::npos);
    EXPECT_NE(text.find(L"Box<double>"), std::wstring::npos);
}

TEST_F(ProjectExplorerTest, AnalysisTemplatesFollowTheUnsavedTextOfTheEditor) {
    const std::string source =
        "template <typename T> struct Box { T value; };\n"
        "int main() {\n"
        "    Box<int> a;\n"
        "    return a.value;\n"
        "}\n";
    write("proj/boxes.cpp", source);
    explorer_->setBackground(false);
    explorer_->setRoot((dir_ / "proj").generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Templates);
    const std::string path = (dir_ / "proj" / "boxes.cpp").generic_string();
    explorer_->setActiveFile(path);
    ExplorerTreeModel* model = explorer_->model();
    ASSERT_EQ(rows({ 0, 0 }).size(), 1u);
    EXPECT_EQ(model->nodeAt({ 0, 0, 0 })->line, 3u);

    // A line typed above, and another instantiation: the explorer shows the text in the editor, not the one on disk.
    WorkspaceInfo::instance().setUnsavedText(path, std::make_shared<const std::string>("\n" + source + "Box<char> c;\n"));
    EXPECT_EQ(rows({ 0, 0 }).size(), 2u);
    EXPECT_EQ(model->nodeAt({ 0, 0, 0 })->line, 4u) << "the use moved down with the new line";

    WorkspaceInfo::instance().setUnsavedText(path, nullptr);   // saved or closed: the disk again
    EXPECT_EQ(rows({ 0, 0 }).size(), 1u);
    EXPECT_EQ(explorer_->model()->nodeAt({ 0, 0, 0 })->line, 3u);
}

TEST_F(ProjectExplorerTest, AnalysisTemplatesMergesTheFilesOfAFolderAndCountsThem) {
    write("one.cpp", "template <typename T> struct Box { T v; };\nint a() { Box<int> x; (void)x; return 0; }\n");
    write("two.cpp", "template <typename T> struct Box { T v; };\nint b() { Box<int> x; Box<char> y; (void)x; (void)y; return 0; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Templates);
    explorer_->setMacroScope(MacroScope::Folder);
    explorer_->setActiveFile((dir_ / "one.cpp").generic_string());

    const auto templates = rows({ 0 });
    ASSERT_EQ(templates.size(), 1u) << "one template, declared in each file";
    EXPECT_EQ(templates[0], "class Box   2");
    const auto instances = rows({ 0, 0 });
    ASSERT_EQ(instances.size(), 2u);
    EXPECT_NE(instances[0].find("Box<int>"), std::string::npos);
    EXPECT_NE(instances[0].find("2 TUs"), std::string::npos) << instances[0];
    EXPECT_NE(instances[1].find("1 TU"), std::string::npos) << instances[1];

    const auto units = rows({ 0, 0, 0 });   // Box<int>: one row per translation unit, each at its own use
    ASSERT_EQ(units.size(), 2u);
    EXPECT_NE(units[0].find("one.cpp"), std::string::npos) << units[0];
    EXPECT_NE(units[1].find("two.cpp"), std::string::npos) << units[1];
    EXPECT_TRUE(rows({ 0, 0, 1 }).empty()) << "Box<char> is in one unit: nothing to choose between";
    ASSERT_TRUE(explorer_->activate({ 0, 0, 0, 1 }));
    EXPECT_EQ(opened_.path, (dir_ / "two.cpp").generic_string());
    EXPECT_EQ(opened_.line, 2u);
}

TEST_F(ProjectExplorerTest, AnalysisTemplatesFilterKeepsTemplatesByNameOrInstantiation) {
    write("boxes.cpp",
        "template <typename T> struct Box { T v; };\n"
        "template <typename T> struct Crate { T v; };\n"
        "int a() { Box<int> x; Crate<double> y; (void)x; (void)y; return 0; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Templates);
    explorer_->setActiveFile((dir_ / "boxes.cpp").generic_string());
    ASSERT_EQ(rows({ 0 }).size(), 2u);

    explorer_->setFilter(L"crate");
    EXPECT_EQ(rows({ 0 }).size(), 1u);
    explorer_->setFilter(L"<int>");
    const auto byInstance = rows({ 0 });
    ASSERT_EQ(byInstance.size(), 1u) << "matched by one of its instantiations";
    EXPECT_NE(byInstance[0].find("Box"), std::string::npos);
}

TEST_F(ProjectExplorerTest, AnalysisMacrosCanCoverTheWholeFolder) {
    write("one.cpp", "#define ONE 1\nint a = ONE;\n");
    write("two.cpp", "#define TWO 2\nint b = TWO; int c = TWO;\n");
    write("docs/other.cpp", "#define ELSEWHERE 3\nint d = ELSEWHERE;\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Macros);
    explorer_->setActiveFile((dir_ / "one.cpp").generic_string());
    EXPECT_TRUE(hasRow(rows(), "Macros used in one.cpp"));

    explorer_->setMacroScope(MacroScope::Folder);
    const auto macros = rows({ 0 });
    EXPECT_TRUE(hasRow(rows(), "Macros used in this folder"));
    ASSERT_EQ(macros.size(), 2u) << "ONE and TWO; ELSEWHERE is in another folder";
    EXPECT_EQ(macros[0].compare(0, 3, "TWO"), 0) << "two uses first";
    EXPECT_NE(rows({ 0, 0 })[0].find("two.cpp:"), std::string::npos) << "uses name their file";
}

TEST_F(ProjectExplorerTest, AnalysisMacrosWithNoActiveFileAsksForOne) {
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Macros);
    ASSERT_EQ(rows().size(), 1u);
    EXPECT_NE(rows()[0].find("Open a C++ file"), std::string::npos);

    explorer_->setActiveFile((dir_ / "b.cpp").generic_string());
    EXPECT_NE(rows({ 0 })[0].find("No macros"), std::string::npos);
}

TEST_F(ProjectExplorerTest, AnalysisTemplatesAsksForAFileWhenNoneIsOpen) {
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Analysis);
    explorer_->setAnalysisTab(AnalysisTab::Templates);
    ASSERT_EQ(rows().size(), 1u);
    EXPECT_NE(rows()[0].find("Open a C++ file"), std::string::npos);
    EXPECT_NE(rows()[0].find("templates"), std::string::npos);

    explorer_->setActiveFile((dir_ / "b.cpp").generic_string());
    EXPECT_NE(rows({ 0 })[0].find("No template of the project"), std::string::npos);
}

TEST_F(ProjectExplorerTest, TheAnalysisSubTabsShowOnlyWhileAnalysisIsTheMode) {
    EXPECT_FALSE(explorer_->analysisControl()->parent()->isVisible());
    explorer_->setMode(ExplorerMode::Analysis);
    EXPECT_TRUE(explorer_->analysisControl()->parent()->isVisible());
    EXPECT_TRUE(explorer_->includeViewControl()->parent()->isVisible()) << "Includes is the first sub-tab";
    explorer_->setAnalysisTab(AnalysisTab::Macros);
    EXPECT_FALSE(explorer_->includeViewControl()->parent()->isVisible());
    explorer_->setMode(ExplorerMode::Symbols);
    EXPECT_FALSE(explorer_->analysisControl()->parent()->isVisible());
}

TEST_F(ProjectExplorerTest, TheModeControlSwitchesTheView) {
    explorer_->setRoot(dir_.generic_string());
    ASSERT_EQ(rows()[0], "namespace shapes");

    explorer_->modeControl()->setSelectedIndex(0);   // Files
    EXPECT_EQ(explorer_->mode(), ExplorerMode::Files);
    EXPECT_TRUE(hasRow(rows(), "docs/"));

    explorer_->modeControl()->setSelectedIndex(1);
    EXPECT_EQ(explorer_->mode(), ExplorerMode::Symbols);
    EXPECT_EQ(rows()[0], "namespace shapes");
}

TEST_F(ProjectExplorerTest, TheFilterNarrowsTheCurrentView) {
    explorer_->setRoot(dir_.generic_string());

    explorer_->setFilter(L"circ");
    auto top = rows();
    ASSERT_EQ(top.size(), 1u);
    EXPECT_EQ(top[0], "namespace shapes");
    const auto inside = rows({ 0 });
    ASSERT_EQ(inside.size(), 1u);
    EXPECT_TRUE(hasRow(inside, "class Circle"));

    explorer_->setMode(ExplorerMode::Files);
    EXPECT_NE(rows()[0].find("No file name contains"), std::string::npos) << "a filter in Files searches by name";
    explorer_->setFilter(L"readme");
    const auto found = rows();
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(hasRow(found, "readme.md"));

    explorer_->setFilter(L"");
    EXPECT_TRUE(hasRow(rows(), "docs/")) << "cleared: the tree again";
}

TEST_F(ProjectExplorerTest, ARowOpensItsFileAtItsLineThroughTheHandler) {
    explorer_->setRoot(dir_.generic_string());

    EXPECT_FALSE(explorer_->activate({ 0 })) << "a namespace opens nothing";
    // namespace shapes > class Circle (a.h line 4)
    ASSERT_TRUE(explorer_->activate({ 0, 0 }));
    EXPECT_EQ(opened_.calls, 1);
    EXPECT_EQ(fs::path(opened_.path).filename().string(), "a.h");
    EXPECT_EQ(opened_.line, 4u);
}

TEST_F(ProjectExplorerTest, AFolderRowOpensNothingAndAFileRowOpensTheFile) {
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Files);

    EXPECT_FALSE(explorer_->activate({ 0 })) << "docs/";
    EXPECT_EQ(opened_.calls, 0);
    ASSERT_TRUE(explorer_->activate({ 1 }));   // a.h
    EXPECT_EQ(fs::path(opened_.path).filename().string(), "a.h");
    EXPECT_EQ(opened_.line, 0u) << "a plain file opens without moving the caret";
}

TEST_F(ProjectExplorerTest, NoHandlerMeansNothingOpens) {
    explorer_->setOpenHandler(nullptr);
    explorer_->setRoot(dir_.generic_string());

    EXPECT_FALSE(explorer_->activate({ 0, 0 }));
}

TEST_F(ProjectExplorerTest, ChangingTheRootStartsOverAndClosingItEmptiesTheViews) {
    explorer_->setRoot(dir_.generic_string());
    ASSERT_EQ(rows()[0], "namespace shapes");

    const fs::path other = dir_ / "docs";
    explorer_->setRoot(other.generic_string());
    EXPECT_EQ(explorer_->rootName(), "docs");
    EXPECT_NE(rows()[0].find("Nothing is indexed"), std::string::npos) << "no C++ under docs";

    explorer_->setRoot("");
    EXPECT_NE(rows()[0].find("Open a folder"), std::string::npos);
    EXPECT_EQ(explorer_->rootName(), "");
}

TEST(WorkspaceInfoTest, AChangeIsAnnouncedOnceAndOnlyWhenSomethingChanged) {
    WorkspaceInfo info;
    int heard = 0;
    auto connection = info.onChanged.add([&heard](WorkspaceInfo&) {
        ++heard;
        return newui::SyncReturn::Ignored;
    });

    info.set({ "C:/proj" }, "Debug");
    info.set({ "C:/proj" }, "Debug");
    EXPECT_EQ(heard, 1);
    EXPECT_EQ(info.primaryRoot(), "C:/proj");
    EXPECT_EQ(info.configuration(), "Debug");

    info.set({ "C:/proj" }, "Release");
    EXPECT_EQ(heard, 2);
    info.set({}, "");
    EXPECT_EQ(heard, 3);
    EXPECT_TRUE(info.roots().empty());
    EXPECT_EQ(info.primaryRoot(), "");

    info.onChanged.remove(connection);
    info.set({ "D:/other" }, "");
    EXPECT_EQ(heard, 3) << "a listener that disconnected is not called";
}

namespace {

bool hasArg(const cpptools::CompileFlags& flags, const std::string& arg) {
    return std::find(flags.args.begin(), flags.args.end(), arg) != flags.args.end();
}

std::shared_ptr<const cmakemodel::CompileSettingsIndex> fixtureSettings() {
    static const cmakemodel::LoadResult loaded = cmakemodel::loadFileApi(std::string(EXPLORER_TEST_FIXTURES) + "/ninja", "");
    return loaded.ok() ? std::make_shared<const cmakemodel::CompileSettingsIndex>(loaded.model) : nullptr;
}

}  // namespace

TEST(WorkspaceInfoTest, TheBuildsOwnIncludesAndDefinitionsAreAddedToAFilesFlags) {
    auto settings = fixtureSettings();
    ASSERT_NE(settings, nullptr);

    WorkspaceInfo info;
    const std::string file = "C:/proj/tools/main.cpp";   // the fixture's `app`: -IC:/proj/include, WIN32, UNICODE
    EXPECT_EQ(info.compileSettingsVersion(), 0u);
    EXPECT_FALSE(hasArg(info.compileFlagsFor(file), "-DWIN32")) << "nothing known yet";

    info.setCompileSettings(settings);
    EXPECT_EQ(info.compileSettingsVersion(), 1u);
    const cpptools::CompileFlags flags = info.compileFlagsFor(file);
    EXPECT_TRUE(hasArg(flags, "-DWIN32"));
    EXPECT_TRUE(hasArg(flags, "-DUNICODE"));
    EXPECT_TRUE(hasArg(flags, "-IC:/proj/include"));
    EXPECT_NE(flags.origin.find("CMake target app"), std::string::npos) << flags.origin;
    EXPECT_FALSE(hasArg(info.compileFlagsFor("C:/elsewhere/x.cpp"), "-DWIN32")) << "a file no target claims is left as it was";

    info.setCompileSettings(nullptr);
    EXPECT_EQ(info.compileSettingsVersion(), 2u);
    EXPECT_FALSE(hasArg(info.compileFlagsFor(file), "-DWIN32"));
}

TEST(WorkspaceInfoTest, AnEditorsCachedFlagsAreLookedUpAgainWhenTheBuildSettingsChange) {
    auto settings = fixtureSettings();
    ASSERT_NE(settings, nullptr);

    auto document = std::make_shared<CppDocument>();
    document->setPath("C:/proj/tools/main.cpp");
    EXPECT_FALSE(hasArg(document->flags(), "-DWIN32"));

    WorkspaceInfo::instance().setCompileSettings(settings);   // the explorer finished reading CMake
    EXPECT_TRUE(hasArg(document->flags(), "-DWIN32")) << "the cached flags noticed";
    EXPECT_NE(document->flags().origin.find("CMake target app"), std::string::npos);

    WorkspaceInfo::instance().setCompileSettings(nullptr);   // leave the shared instance as found
    EXPECT_FALSE(hasArg(document->flags(), "-DWIN32"));
}

TEST_F(ProjectExplorerTest, AMissingHeaderAndItsKnockOnErrorsAreOnlyAWarningOnTheFile) {
    write("broken.cpp", "#include \"does_not_exist.h\"\nMissingType value;\n");   // the second line fails because of the first
    write("really_broken.cpp", "int f() { return undeclared_name; }\n");           // an error of its own
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Files);

    ExplorerTreeModel* model = explorer_->model();
    auto badgeOf = [&](const std::string& name) {
        for (std::size_t i = 0; i < model->childCount({}); ++i) {
            const ExplorerNode* node = model->nodeAt({ i });
            if (node != nullptr && node->text == name) return node->badge;
        }
        return ExplorerNode::Badge::None;
    };
    EXPECT_EQ(badgeOf("broken.cpp"), ExplorerNode::Badge::Warning) << "unresolved include: the flags, not the code";
    EXPECT_EQ(badgeOf("really_broken.cpp"), ExplorerNode::Badge::Error);
    EXPECT_EQ(badgeOf("b.cpp"), ExplorerNode::Badge::None);

    const ProjectStats& stats = explorer_->stats();
    EXPECT_EQ(stats.filesWithUnresolvedIncludes, 1u);
    EXPECT_EQ(stats.filesWithErrors, 1u) << "the knock-on error is counted with the include, not as an error";
}

TEST_F(ProjectExplorerTest, AHeaderNothingIncludesIsMarkedUnreferenced) {
    write("orphan.h", "int orphan();\n");
    write("used.h", "int used();\n");
    write("user_of_used.cpp", "#include \"used.h\"\nint g() { return used(); }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Files);

    ExplorerTreeModel* model = explorer_->model();
    auto badgeOf = [&](const std::string& name) {
        for (std::size_t i = 0; i < model->childCount({}); ++i) {
            const ExplorerNode* node = model->nodeAt({ i });
            if (node != nullptr && node->text == name) return node->badge;
        }
        return ExplorerNode::Badge::None;
    };
    EXPECT_EQ(badgeOf("orphan.h"), ExplorerNode::Badge::Unreferenced);
    EXPECT_EQ(badgeOf("used.h"), ExplorerNode::Badge::None);
}

namespace {

// A CMake reply for a build under dir/build whose source dir is dir itself: core (b.cpp, in the root list) and
// app (tools/main.cpp plus the extra source, in tools/CMakeLists.txt).
void writeReplyFor(const fs::path& dir, const std::string& appExtraSource) {
    const fs::path reply = dir / "build" / ".cmake" / "api" / "v1" / "reply";
    fs::create_directories(reply);
    const std::string root = dir.generic_string();
    auto put = [&](const std::string& name, const std::string& text) { std::ofstream(reply / name, std::ios::binary) << text; };
    put("index-2026-10-04T00-00-00-0000.json",
        R"({"cmake":{"version":{"string":"4.3.1"},"generator":{"multiConfig":false,"name":"Ninja"}},)"
        R"("objects":[{"kind":"codemodel","version":{"major":2,"minor":10},"jsonFile":"codemodel-v2-1.json"}],"reply":{}})");
    put("codemodel-v2-1.json",
        R"({"kind":"codemodel","version":{"major":2,"minor":10},"paths":{"source":")" + root + R"(","build":")" + root + R"(/build"},)"
        R"("configurations":[{"name":"Debug","directories":[{"source":".","build":"."},{"source":"tools","build":"tools"}],)"
        R"("projects":[{"name":"proj","directoryIndexes":[0,1]}],"targets":[)"
        R"({"name":"app","id":"app::@1","directoryIndex":1,"projectIndex":0,"jsonFile":"target-app-Debug.json"},)"
        R"({"name":"core","id":"core::@1","directoryIndex":0,"projectIndex":0,"jsonFile":"target-core-Debug.json"}]}]})");
    put("target-app-Debug.json",
        R"({"name":"app","id":"app::@1","type":"EXECUTABLE","nameOnDisk":"app.exe","artifacts":[{"path":"tools/app.exe"}],"backtrace":1,)"
        R"("backtraceGraph":{"files":["tools/CMakeLists.txt"],"commands":["add_executable"],"nodes":[{"file":0},{"command":0,"file":0,"line":2,"parent":0}]},)"
        R"("sources":[{"path":"tools/main.cpp","compileGroupIndex":0,"sourceGroupIndex":0,"backtrace":1},)"
        R"({"path":"tools/)" + appExtraSource + R"(","compileGroupIndex":0,"sourceGroupIndex":0,"backtrace":1}],)"
        R"("sourceGroups":[{"name":"Source Files","sourceIndexes":[0,1]}],)"
        R"("compileGroups":[{"language":"CXX","sourceIndexes":[0,1]}]})");
    put("target-core-Debug.json",
        R"({"name":"core","id":"core::@1","type":"STATIC_LIBRARY","nameOnDisk":"core.lib","artifacts":[{"path":"core.lib"}],"backtrace":1,)"
        R"("backtraceGraph":{"files":["CMakeLists.txt"],"commands":["add_library"],"nodes":[{"file":0},{"command":0,"file":0,"line":2,"parent":0}]},)"
        R"("sources":[{"path":"b.cpp","compileGroupIndex":0,"sourceGroupIndex":0,"backtrace":1}],)"
        R"("sourceGroups":[{"name":"Source Files","sourceIndexes":[0]}],)"
        R"("compileGroups":[{"language":"CXX","sourceIndexes":[0]}]})");
}

}  // namespace

TEST_F(ProjectExplorerTest, ACMakeListsWhoseTargetNamesAMissingSourceIsMarkedAndSoIsItsFolder) {
    write("CMakeLists.txt", "add_library(core b.cpp)\nadd_subdirectory(tools)\n");
    write("tools/CMakeLists.txt", "add_executable(app main.cpp ghost.cpp)\n");
    write("tools/main.cpp", "int main() { return 0; }\n");   // ghost.cpp is never written
    writeReplyFor(dir_, "ghost.cpp");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Files);

    ExplorerTreeModel* model = explorer_->model();
    auto badgeIn = [&](const std::vector<std::size_t>& parent, const std::string& prefix) {
        for (std::size_t i = 0; i < model->childCount(parent); ++i) {
            std::vector<std::size_t> path = parent;
            path.push_back(i);
            const ExplorerNode* node = model->nodeAt(path);
            if (node != nullptr && node->text.compare(0, prefix.size(), prefix) == 0) return std::make_pair(true, node->badge);
        }
        return std::make_pair(false, ExplorerNode::Badge::None);
    };
    auto indexOf = [&](const std::string& prefix) -> std::size_t {
        for (std::size_t i = 0; i < model->childCount({}); ++i) {
            const ExplorerNode* node = model->nodeAt({ i });
            if (node != nullptr && node->text.compare(0, prefix.size(), prefix) == 0) return i;
        }
        return std::size_t(-1);
    };

    const std::size_t tools = indexOf("tools");
    ASSERT_NE(tools, std::size_t(-1));
    EXPECT_EQ(model->nodeAt({ tools })->badge, ExplorerNode::Badge::Error) << "the folder holding the broken list";
    const auto toolsList = badgeIn({ tools }, "CMakeLists.txt");
    ASSERT_TRUE(toolsList.first);
    EXPECT_EQ(toolsList.second, ExplorerNode::Badge::Error);
    EXPECT_EQ(badgeIn({ tools }, "main.cpp").second, ExplorerNode::Badge::None) << "the source that exists is fine";
    EXPECT_EQ(badgeIn({}, "CMakeLists.txt").second, ExplorerNode::Badge::None) << "core's sources are all there";
}

TEST_F(ProjectExplorerTest, ACMakeListsWhoseSourcesAllExistIsNotMarked) {
    write("CMakeLists.txt", "add_library(core b.cpp)\nadd_subdirectory(tools)\n");
    write("tools/CMakeLists.txt", "add_executable(app main.cpp extra.cpp)\n");
    write("tools/main.cpp", "int main() { return 0; }\n");
    write("tools/extra.cpp", "int extra() { return 0; }\n");
    writeReplyFor(dir_, "extra.cpp");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setMode(ExplorerMode::Files);

    ExplorerTreeModel* model = explorer_->model();
    for (std::size_t i = 0; i < model->childCount({}); ++i) {
        const ExplorerNode* node = model->nodeAt({ i });
        ASSERT_NE(node, nullptr);
        EXPECT_NE(node->badge, ExplorerNode::Badge::Error) << node->text;
    }
}

// Run by name (--gtest_also_run_disabled_tests): this repo's own files that reported errors, indexed with the flags the
// explorer now builds from the real build/ tree. Prints to stdout.
TEST(ProjectExplorerRepo, DISABLED_TheRepoFilesThatNeededTheBuildsFlags) {
    const fs::path repo = fs::path(EXPLORER_TEST_FIXTURES).parent_path().parent_path().parent_path();
    const cmakemodel::LoadResult loaded = cmakemodel::loadFileApi((repo / "build").generic_string(), "Debug");
    if (!loaded.ok()) GTEST_SKIP() << loaded.error;
    auto settings = std::make_shared<cmakemodel::CompileSettingsIndex>(loaded.model);

    auto provider = [settings](const std::string& file) {
        std::vector<std::string> args = cpptools::compileFlagsFor(file).args;
        if (const cmakemodel::CompileSettings* found = settings->find(file)) {
            for (std::string& extra : found->toArgs()) args.push_back(std::move(extra));
        }
        return args;
    };
    const std::vector<std::string> names = {
        "unittests/test_explorer_model.cpp", "unittests/test_cmakemodel.cpp", "unittests/test_projectindex.cpp",
        "unittests/lex/cmake_lexer_tests.cpp", "unittests/test_delegatebindings.cpp", "unittests/test_editor_file_kinds.cpp",
        "src/codegen/methodinsertion.cpp", "src/codegen/accessmerge.cpp", "extension/NativeEditControls/NativeEditor.cpp",
        "include/cpptools/diagnostic.h", "include/cpptools_codegen/classbuilder.h", "src/cmakemodel/model.cpp" };

    for (const bool withBuildFlags : { false, true }) {
        cpptools::ProjectIndex index;
        index.setRoots({ repo.generic_string() });
        if (withBuildFlags) index.setFlagsProvider(provider);
        std::vector<std::string> files;
        for (const std::string& name : names) files.push_back((repo / name).generic_string());
        index.indexFiles(files, {}, 4);
        std::printf("--- %s\n", withBuildFlags ? "with the build's flags added" : "compile_commands.json only");
        for (const std::string& name : names) {
            const cpptools::ProjectIndex::Problems p = index.problemsIn((repo / name).generic_string());
            std::printf("  %-50s errors %u  warnings %u  unresolved %u%s\n", name.c_str(), p.errors, p.warnings, p.unresolvedIncludes,
                        p.samples.empty() ? "" : ("   first: " + p.samples[0].message).c_str());
        }
    }
}

TEST_F(ProjectExplorerTest, ACountInTheInfoPanelOpensOntoTheFilesBehindItAndTheyOpen) {
    write("really_broken.cpp", "int f() { return undeclared_name; }\n");
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();
    explorer_->setInfoShown(true);

    ExplorerTreeModel* model = explorer_->model();
    ASSERT_GE(model->childCount({}), 3u);   // Timing, Top-level folders, Index, CMake
    std::size_t errorRow = model->childCount({ 2 });
    for (std::size_t i = 0; i < model->childCount({ 2 }); ++i) {
        const ExplorerNode* row = model->nodeAt({ 2, i });
        if (row != nullptr && row->text == "Files with errors") errorRow = i;
    }
    ASSERT_LT(errorRow, model->childCount({ 2 }));
    ASSERT_EQ(model->childCount({ 2, errorRow }), 1u);
    const ExplorerNode* file = model->nodeAt({ 2, errorRow, 0 });
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->text, "really_broken.cpp");

    EXPECT_TRUE(explorer_->activate({ 2, errorRow, 0 })) << "a double-click on it opens the file";
    EXPECT_NE(opened_.path.find("really_broken.cpp"), std::string::npos);
}

TEST_F(ProjectExplorerTest, TheInfoButtonShowsHowLongThingsTookAndWhatIsWhere) {
    explorer_->setBackground(false);
    explorer_->setRoot(dir_.generic_string());
    explorer_->waitForIndexing();

    const ProjectStats& stats = explorer_->stats();
    EXPECT_TRUE(stats.complete);
    EXPECT_EQ(stats.filesToIndex, 2u);
    EXPECT_GE(stats.symbols, 3u);
    EXPECT_EQ(stats.scan.rootFiles, 2u);
    ASSERT_EQ(stats.scan.folders.size(), 1u);
    EXPECT_EQ(stats.scan.folders[0].name, "docs");
    EXPECT_GT(stats.indexThreads, 0u);

    explorer_->setMode(ExplorerMode::Files);
    EXPECT_FALSE(explorer_->infoShown());
    explorer_->setInfoShown(true);
    EXPECT_TRUE(explorer_->infoShown());
    const std::vector<std::string> groups = rows();
    ASSERT_EQ(groups.size(), 4u);
    EXPECT_TRUE(hasRow(groups, "Timing"));
    EXPECT_TRUE(hasRow(groups, "Top-level folders"));
    EXPECT_TRUE(hasRow(rows({ 1 }), "docs/"));

    explorer_->modeControl()->setSelectedIndex(1);   // picking a view leaves the info
    EXPECT_FALSE(explorer_->infoShown());
    EXPECT_FALSE(hasRow(rows(), "Timing"));
}

namespace {
    newui::FileWatcher::Change change(newui::FileWatcher::Action action, const std::string& path) {
        newui::FileWatcher::Change result;
        result.action = action;
        result.path = path;
        return result;
    }
}

TEST(ProjectExplorerDiskChanges, EditingASourceOrHeaderIsAModification) {
    using Action = newui::FileWatcher::Action;
    const ProjectExplorer::DiskChanges summary = ProjectExplorer::summarizeChanges(
        { change(Action::Modified, "C:/p/a.cpp"), change(Action::Modified, "C:/p/inc/b.H") });

    EXPECT_FALSE(summary.full);
    EXPECT_EQ(summary.modified, (std::set<std::string>{ "C:/p/a.cpp", "C:/p/inc/b.H" }));
}

TEST(ProjectExplorerDiskChanges, AFileComingGoingOrMovingNeedsAFullRefresh) {
    using Action = newui::FileWatcher::Action;
    EXPECT_TRUE(ProjectExplorer::summarizeChanges({ change(Action::Added, "C:/p/new.cpp") }).full);
    EXPECT_TRUE(ProjectExplorer::summarizeChanges({ change(Action::Removed, "C:/p/readme.md") }).full);
    EXPECT_TRUE(ProjectExplorer::summarizeChanges({ change(Action::Renamed, "C:/p/b.cpp") }).full);
    EXPECT_TRUE(ProjectExplorer::summarizeChanges({ change(Action::Overflow, "C:/p") }).full);
}

TEST(ProjectExplorerDiskChanges, EditingCMakeInputsNeedsAFullRefresh) {
    using Action = newui::FileWatcher::Action;
    const ProjectExplorer::DiskChanges lists = ProjectExplorer::summarizeChanges({ change(Action::Modified, "C:/p/app/CMakeLists.txt") });
    EXPECT_TRUE(lists.full);
    EXPECT_TRUE(lists.modified.empty());
    EXPECT_TRUE(ProjectExplorer::summarizeChanges({ change(Action::Modified, "C:/p/cmake/Tools.cmake") }).full);
}

TEST(ProjectExplorerDiskChanges, EditingAFileTheExplorerDoesNotShowIsNothing) {
    using Action = newui::FileWatcher::Action;
    EXPECT_FALSE(ProjectExplorer::summarizeChanges({ change(Action::Modified, "C:/p/docs/readme.md"),
                                                     change(Action::Modified, "C:/p/docs") }).any());
}

TEST(ProjectExplorerWatchIgnores, DotBuildAndDependencyFoldersAreIgnored) {
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/.git/index"));
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/build/CMakeCache.txt"));
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/build-ninja/x/y.obj"));
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/3rdparty/newui/a.h"));
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/src/out"));   // a skipped folder itself
}

TEST(ProjectExplorerWatchIgnores, BuildOutputAndTempFilesAreIgnored) {
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/src/a.obj"));
    EXPECT_TRUE(ProjectExplorer::watchIgnores("C:/p", "C:/p/src/a.cpp.tmp"));
}

TEST(ProjectExplorerWatchIgnores, ProjectFilesAreNot) {
    EXPECT_FALSE(ProjectExplorer::watchIgnores("C:/p", "C:/p/src/a.cpp"));
    EXPECT_FALSE(ProjectExplorer::watchIgnores("C:\\p\\", "C:/p/CMakeLists.txt"));   // a root spelled with backslashes
    EXPECT_FALSE(ProjectExplorer::watchIgnores("C:/p", "C:/p/docs/readme.md"));
}

TEST_F(ProjectExplorerTest, ARebuildKeepsTheOpenFoldersAndTheSelectionEvenWhenRowsShift) {
    write("docs/guide.md", "g");
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Files);
    ASSERT_TRUE(hasRow(rows(), "docs/"));
    newui::TreeController& controller = explorer_->treeView()->controller();
    controller.setExpanded({ 0 }, true);   // docs, the only folder
    ASSERT_FALSE(rows({ 0 }).empty());
    explorer_->treeView()->setSelectedPath(std::vector<std::size_t>{ 0, 0 });

    write("adir/x.txt", "x");   // a new folder sorts before docs, so docs moves down a row
    explorer_->setMode(ExplorerMode::Files);   // the same view again: a rebuild

    EXPECT_TRUE(hasRow(rows(), "adir/"));
    EXPECT_FALSE(controller.isExpanded({ 0 })) << "adir was never opened";
    EXPECT_TRUE(controller.isExpanded({ 1 })) << "docs is still open, one row lower";
    ASSERT_TRUE(explorer_->treeView()->selectedPath().has_value());
    EXPECT_EQ(*explorer_->treeView()->selectedPath(), (std::vector<std::size_t>{ 1, 0 }));
}

TEST_F(ProjectExplorerTest, SwitchingViewsStartsWithEverythingClosed) {
    write("docs/guide.md", "g");
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Files);
    explorer_->treeView()->controller().setExpanded({ 0 }, true);

    explorer_->setMode(ExplorerMode::Symbols);
    explorer_->setMode(ExplorerMode::Files);

    EXPECT_FALSE(explorer_->treeView()->controller().isExpanded({ 0 }));
}

TEST(ProjectExplorerReply, TheNewestIndexIsFoundByItsStampedName) {
    const fs::path dir = fs::temp_directory_path() / ("reply_" + std::to_string(::GetCurrentProcessId()));
    fs::create_directories(dir / "reply");
    for (const char* name : { "index-2026-10-01T10-00-00-0000.json", "index-2026-10-06T09-30-00-0000.json",
                              "codemodel-v2-abc.json", "index-2026-10-03T08-00-00-0000.json" }) {
        std::ofstream(dir / "reply" / name) << "{}";
    }

    EXPECT_EQ(ProjectExplorer::latestReplyIndex(dir.generic_string()), "index-2026-10-06T09-30-00-0000.json");
    EXPECT_EQ(ProjectExplorer::latestReplyIndex((dir / "nope").generic_string()), "");

    std::error_code ec;
    fs::remove_all(dir, ec);
}

// A developer's profile of a real folder, skipped unless --profile-root=<folder> is on the command line: loads it
// the way the explorer does (inline, so every UI-thread step shows up in the "took N ms on the UI thread" log
// lines) and then times a rebuild of each view.
TEST(ProjectExplorerProfile, ARealFolder) {
    std::string root;
    if (!testargs::find("profile-root", root)) GTEST_SKIP() << "pass --profile-root=<folder> to profile a folder";
    newui::RootView view(nullptr, newui::Rect(0, 0, 380, 700), "profile");
    view.setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    ProjectExplorer explorer(view);
    explorer.setBackground(false);
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point since) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count(); };
    explorer.setMode(ExplorerMode::Files);
    const auto start = Clock::now();
    explorer.setRoot(root);
    std::printf("PROFILE total load (job + UI steps, inline): %lld ms\n", static_cast<long long>(ms(start)));
    const ProjectStats& stats = explorer.stats();
    std::printf("PROFILE files %zu, parsed %zu, up to date %zu, failed %zu; cache load %.0f ms, index %.0f ms\n",
                stats.filesToIndex, stats.parsed, stats.upToDate, stats.failed, stats.cacheLoadMs, stats.indexMs);
    for (ExplorerMode mode : { ExplorerMode::Files, ExplorerMode::Symbols, ExplorerMode::Products, ExplorerMode::Analysis,
                               ExplorerMode::Files, ExplorerMode::Symbols, ExplorerMode::Products, ExplorerMode::Analysis }) {
        const auto began = Clock::now();
        explorer.setMode(mode);
        std::printf("PROFILE rebuild mode %d: %lld ms\n", static_cast<int>(mode), static_cast<long long>(ms(began)));
    }
}

TEST_F(ProjectExplorerTest, ClickingAModeRebuildsTheTreeOnce) {
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Files);
    int rebuilds = 0;
    explorer_->model()->onChanged.add([&rebuilds](newui::Model&) {
        ++rebuilds;
        return newui::SyncReturn::Ignored;
    });

    explorer_->modeControl()->setSelectedIndex(1);   // what a click does

    EXPECT_EQ(rebuilds, 1);
}

TEST_F(ProjectExplorerTest, ARevisitedViewShowsTheSameTreeAndANewIndexShowsWhatChanged) {
    explorer_->setRoot(dir_.generic_string());
    explorer_->setMode(ExplorerMode::Symbols);
    const std::vector<std::string> first = rows();
    ASSERT_FALSE(first.empty());

    explorer_->setMode(ExplorerMode::Files);
    explorer_->setMode(ExplorerMode::Symbols);   // from the kept tree
    EXPECT_EQ(rows(), first);

    write("c.h", "#pragma once\nclass Brandnew {};\n");
    explorer_->setRoot(dir_.generic_string());   // a new index: the kept tree must not be reused
    explorer_->setMode(ExplorerMode::Symbols);
    EXPECT_TRUE(hasRow(rows(), "class Brandnew"));
}

// ---- the class view in the Symbols view (docs/class-view-plan.md §3.1, CL-1) ----------------------------------------

namespace {

const char* kClassesHeader =
    "#pragma once\n"
    "#include <memory>\n"
    "#include <vector>\n"
    "#include \"a.h\"\n"
    "namespace shapes {\n"
    "#define DECLARE_FLAG(name) bool name##_ = false;\n"
    "class Canvas {\n"
    "public:\n"
    "    void draw() const;\n"
    "    static int count();\n"
    "    DECLARE_FLAG(dirty)\n"
    "#if 1\n"
    "    int debug_ = 0;\n"
    "#endif\n"
    "private:\n"
    "    std::unique_ptr<Shape> owned_;\n"
    "    Shape* raw_ = nullptr;\n"
    "    std::vector<Shape*> all_;\n"
    "};\n"
    "int helper();\n"
    "}\n";

} // namespace

class ClassRowsTest : public ProjectExplorerTest {
protected:
    void SetUp() override {
        ProjectExplorerTest::SetUp();
        write("classes.h", kClassesHeader);
        explorer_->setRoot(dir_.generic_string());
        explorer_->waitForIndexing();
        explorer_->setMode(ExplorerMode::Symbols);
    }
    // The path of the row whose display() starts with each of `prefixes` in turn, from the top.
    std::vector<std::size_t> pathTo(const std::vector<std::string>& prefixes) {
        std::vector<std::size_t> path;
        for (const std::string& prefix : prefixes) {
            const std::vector<std::string> shown = rows(path);
            bool found = false;
            for (std::size_t i = 0; i < shown.size() && !found; ++i) {
                if (shown[i].compare(0, prefix.size(), prefix) == 0) {
                    path.push_back(i);
                    found = true;
                }
            }
            if (!found) {
                ADD_FAILURE() << "no row " << prefix << " among " << ::testing::PrintToString(shown);
                return {};
            }
        }
        return path;
    }
    std::string rowAt(const std::vector<std::string>& prefixes) {
        const std::vector<std::size_t> path = pathTo(prefixes);
        return path.empty() ? std::string() : std::any_cast<std::string>(explorer_->model()->value(path));
    }
    std::string headerPath() const { return cpptools::ProjectIndex::normalizePath((dir_ / "classes.h").generic_string()); }
};

TEST_F(ClassRowsTest, AClassShowsItsSectionsMembersAndBadges) {
    const std::vector<std::string> canvas{ "namespace shapes", "class Canvas" };
    EXPECT_EQ(rows(pathTo(canvas)), (std::vector<std::string>{ "public   (4)", "private   (3)", "Derived" }));

    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "owned_" }), "owned_   unique_ptr<Shape>   owns");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }), "raw_   Shape *   refers 0..1");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "all_" }), "all_   vector<Shape *>   refers *");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "public", "dirty_" }), "dirty_   bool   macro");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "public", "debug_" }), "debug_   int   #if");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "public", "draw()" }), "draw()   void draw() const   no definition");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "public", "count()" }), "count()   static int count()   static   no definition");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Shape", "public", "area()" }), "area()   double area() const   pure");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Circle", "public", "area()" }), "area()   double area() const   override");
    // Fields come first in a section.
    EXPECT_EQ(rows(pathTo({ "namespace shapes", "class Canvas", "public" })).front().compare(0, 6, "dirty_"), 0);
}

TEST_F(ClassRowsTest, BasesAndDerivedAndTheMenusCommands) {
    EXPECT_EQ(rows(pathTo({ "namespace shapes", "class Circle", "Bases" })), (std::vector<std::string>{ "class shapes::Shape" }));
    const std::vector<std::size_t> shape = pathTo({ "namespace shapes", "class Shape" });
    std::vector<std::size_t> derived = pathTo({ "namespace shapes", "class Shape", "Derived" });
    EXPECT_EQ(rows(derived), (std::vector<std::string>{ "class shapes::Circle" })) << "loaded when opened";

    ASSERT_TRUE(explorer_->findDerivedClasses(shape));
    EXPECT_EQ(explorer_->treeView()->selectedPath(), std::optional<std::vector<std::size_t>>(derived));
    EXPECT_TRUE(explorer_->treeView()->controller().isExpanded(derived));

    // Go to Definition: a method defined in another file opens there; Go to Declaration, its line in the class.
    const std::vector<std::size_t> area = pathTo({ "namespace shapes", "class Circle", "public", "area()" });
    ASSERT_TRUE(explorer_->goToDefinition(area));
    EXPECT_NE(opened_.path.find("b.cpp"), std::string::npos) << opened_.path;
    ASSERT_TRUE(explorer_->goToDeclaration(area));
    EXPECT_NE(opened_.path.find("a.h"), std::string::npos) << opened_.path;
    EXPECT_FALSE(explorer_->goToDefinition(pathTo({ "namespace shapes", "class Canvas", "public", "draw()" })))
        << "declared, never defined";
}

TEST_F(ClassRowsTest, TheChips) {
    SymbolsOptions options;
    options.classesOnly = true;
    explorer_->setSymbolsOptions(options);
    EXPECT_EQ(rows().front(), "1 function or variable hidden (Classes only)");
    for (const std::string& row : rows(pathTo({ "namespace shapes" }))) {
        EXPECT_EQ(row.find("helper"), std::string::npos) << "a free function is hidden";
    }
    explorer_->setFilter(L"canvas");
    EXPECT_EQ(rows().front(), "namespace shapes") << "nothing the filter shows is hidden";
    explorer_->setFilter(L"help");
    EXPECT_EQ(rows(), (std::vector<std::string>{ "No symbol contains \"help\"." }));
    explorer_->setFilter(L"");

    options.classesOnly = false;
    options.nonPublic = false;
    explorer_->setSymbolsOptions(options);
    EXPECT_EQ(rows(pathTo({ "namespace shapes", "class Canvas" })), (std::vector<std::string>{ "public   (4)", "Derived" }));

    options.nonPublic = true;
    options.inherited = true;
    explorer_->setSymbolsOptions(options);
    const std::vector<std::size_t> circlePublic = pathTo({ "namespace shapes", "class Circle", "public" });
    const std::vector<std::string> shown = rows(circlePublic);
    ASSERT_EQ(shown.size(), 2u) << ::testing::PrintToString(shown);
    EXPECT_EQ(shown[1], "area()   double area() const   from shapes::Shape   pure");
    std::vector<std::size_t> inherited = circlePublic;
    inherited.push_back(1);
    EXPECT_TRUE(explorer_->model()->nodeAt(inherited)->muted) << "inherited rows are greyed";
}

TEST_F(ClassRowsTest, OpeningAClassOpensItsPublicSectionButNotItsPrivateOne) {
    newui::TreeController& tree = explorer_->treeView()->controller();
    const std::vector<std::size_t> canvas = pathTo({ "namespace shapes", "class Canvas" });
    tree.setExpanded({ canvas.front() }, true);
    tree.setExpanded(canvas, true);
    EXPECT_TRUE(tree.isExpanded(pathTo({ "namespace shapes", "class Canvas", "public" })));
    EXPECT_FALSE(tree.isExpanded(pathTo({ "namespace shapes", "class Canvas", "private" })));
}

TEST_F(ClassRowsTest, AnEditedBufferUpdatesItsRowsAndKeepsTheTreeAsItWas) {
    newui::TreeController& tree = explorer_->treeView()->controller();
    const std::vector<std::size_t> canvas = pathTo({ "namespace shapes", "class Canvas" });
    tree.setExpanded({ canvas.front() }, true);
    tree.setExpanded(canvas, true);
    const std::vector<std::size_t> privateSection = pathTo({ "namespace shapes", "class Canvas", "private" });
    tree.setExpanded(privateSection, true);
    explorer_->treeView()->setSelectedPath(pathTo({ "namespace shapes", "class Canvas", "private", "raw_" }));

    // raw_ is now owned: typed, not saved.
    std::string edited = kClassesHeader;
    edited.replace(edited.find("Shape* raw_ = nullptr;"), std::string("Shape* raw_ = nullptr;").size(),
                   "std::unique_ptr<Shape> raw_;");
    std::vector<std::vector<std::string>> fired;
    explorer_->classView()->onTypesChanged.add([&fired](ClassViewModel&, const std::vector<std::string>& ids) {
        fired.push_back(ids);
        return newui::SyncReturn::Ignored;
    });
    WorkspaceInfo::instance().setUnsavedText(headerPath(), std::make_shared<const std::string>(edited));
    explorer_->setSymbolsOptions(explorer_->symbolsOptions());   // a rebuild, as the typing pause makes one

    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }), "raw_   unique_ptr<Shape>   owns");
    EXPECT_TRUE(tree.isExpanded(canvas));
    EXPECT_TRUE(tree.isExpanded(pathTo({ "namespace shapes", "class Canvas", "private" })));
    const auto selected = explorer_->treeView()->selectedPath();
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(std::any_cast<std::string>(explorer_->model()->value(*selected)), "raw_   unique_ptr<Shape>   owns");
    ASSERT_EQ(fired.size(), 1u);
    EXPECT_EQ(fired[0], (std::vector<std::string>{ "c:@N@shapes@S@Canvas" }));

    WorkspaceInfo::instance().setUnsavedText(headerPath(), nullptr);   // closed without saving: the file again
    explorer_->setSymbolsOptions(explorer_->symbolsOptions());
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }), "raw_   Shape *   refers 0..1");
}

// CL-3a: every edited tab reaches the model, not only the last one typed in.
TEST_F(ClassRowsTest, TwoEditedTabsBothReachTheModel) {
    std::string header = kClassesHeader;
    header.replace(header.find("Shape* raw_ = nullptr;"), std::string("Shape* raw_ = nullptr;").size(), "std::unique_ptr<Shape> raw_;");
    const std::string shapesPath = cpptools::ProjectIndex::normalizePath((dir_ / "a.h").generic_string());
    const std::string shapes =
        "#pragma once\n"
        "namespace shapes {\n"
        "class Shape { public: virtual ~Shape(); virtual double area() const = 0; };\n"
        "class Circle : public Shape { public: double area() const override; void spin(); };\n"
        "}\n";
    WorkspaceInfo::instance().setUnsavedText(headerPath(), std::make_shared<const std::string>(header));
    WorkspaceInfo::instance().setUnsavedText(shapesPath, std::make_shared<const std::string>(shapes));
    EXPECT_EQ(WorkspaceInfo::instance().unsavedTexts().size(), 2u);
    explorer_->setSymbolsOptions(explorer_->symbolsOptions());   // a rebuild, as the typing pause makes one

    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }), "raw_   unique_ptr<Shape>   owns");
    EXPECT_EQ(rowAt({ "namespace shapes", "class Circle", "public", "spin()" }).compare(0, 6, "spin()"), 0);

    // One saved (its buffer given back): the other's edits stay.
    WorkspaceInfo::instance().setUnsavedText(shapesPath, nullptr);
    explorer_->setSymbolsOptions(explorer_->symbolsOptions());
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }), "raw_   unique_ptr<Shape>   owns");
    EXPECT_EQ(rows(pathTo({ "namespace shapes", "class Circle", "public" })).size(), 1u) << "spin() went with the buffer";

    WorkspaceInfo::instance().setUnsavedText(headerPath(), nullptr);
    explorer_->setSymbolsOptions(explorer_->symbolsOptions());
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }), "raw_   Shape *   refers 0..1");
}

// CL-3a: what the checks after a class edit found shows on the member's row, until they are cleared.
TEST_F(ClassRowsTest, AMembersProblemsShowOnItsRow) {
    const std::vector<std::size_t> path = pathTo({ "namespace shapes", "class Canvas", "private", "raw_" });
    ASSERT_FALSE(path.empty());
    const ExplorerNode* row = explorer_->model()->nodeAt(path);
    ASSERT_NE(row, nullptr);
    ASSERT_FALSE(row->symbolId.empty());
    const std::string id = row->symbolId;
    EXPECT_TRUE(row->problems.empty());

    explorer_->classView()->setProblems({ { id, { "first", "second" } } });
    row = explorer_->model()->nodeAt(pathTo({ "namespace shapes", "class Canvas", "private", "raw_" }));
    ASSERT_NE(row, nullptr);
    EXPECT_EQ(row->problems, "first\nsecond");
    EXPECT_EQ(row->badge, ExplorerNode::Badge::Error);
    EXPECT_NE(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }).find("2 errors"), std::string::npos);
    // The diagrams read the snapshot: it carries them too.
    ASSERT_TRUE(explorer_->classView()->snapshot()->problems);
    EXPECT_EQ(explorer_->classView()->snapshot()->problems->count(id), 1u);

    explorer_->classView()->setProblems({});
    row = explorer_->model()->nodeAt(pathTo({ "namespace shapes", "class Canvas", "private", "raw_" }));
    ASSERT_NE(row, nullptr);
    EXPECT_TRUE(row->problems.empty());
    EXPECT_EQ(rowAt({ "namespace shapes", "class Canvas", "private", "raw_" }).find("errors"), std::string::npos);
}

TEST_F(ClassRowsTest, FollowCaretSelectsTheMemberAtTheCaret) {
    // Line 17 is `Shape* raw_ = nullptr;`, line 18 the vector.
    explorer_->setCaret(headerPath(), 17);
    auto selected = explorer_->treeView()->selectedPath();
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(std::any_cast<std::string>(explorer_->model()->value(*selected)).compare(0, 4, "raw_"), 0);
    explorer_->setCaret(headerPath(), 7);   // `class Canvas {`
    selected = explorer_->treeView()->selectedPath();
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(std::any_cast<std::string>(explorer_->model()->value(*selected)), "class Canvas   classes.h");

    explorer_->setFollowsCaret(false);
    explorer_->setCaret(headerPath(), 17);
    EXPECT_EQ(std::any_cast<std::string>(explorer_->model()->value(*explorer_->treeView()->selectedPath())),
              "class Canvas   classes.h") << "not followed";
}

// CL-3a: the declarations' extents. A caret anywhere in a method's body selects it; between two members, neither.
class ClassRowsWithSourceTest : public ClassRowsTest {
protected:
    void SetUp() override {
        ProjectExplorerTest::SetUp();
        write("classes.h", kClassesHeader);
        write("canvas.cpp",
              "#include \"classes.h\"\n"     // 1
              "namespace shapes {\n"           // 2
              "void Canvas::draw() const\n"    // 3
              "{\n"                            // 4
              "    int x = 0;\n"               // 5
              "\n"                             // 6
              "    (void)x;\n"                 // 7
              "}\n"                            // 8
              "\n"                             // 9
              "int Canvas::count() { return 0; }\n"   // 10
              "}\n");
        explorer_->setRoot(dir_.generic_string());
        explorer_->waitForIndexing();
        explorer_->setMode(ExplorerMode::Symbols);
    }
    std::string sourcePath() const { return cpptools::ProjectIndex::normalizePath((dir_ / "canvas.cpp").generic_string()); }
    std::string selectedText() {
        const auto selected = explorer_->treeView()->selectedPath();
        return selected ? std::any_cast<std::string>(explorer_->model()->value(*selected)) : std::string("<none>");
    }
};

TEST_F(ClassRowsWithSourceTest, FollowCaretUsesWhereEachDeclarationAndDefinitionEnds) {
    explorer_->setCaret(sourcePath(), 6);   // the blank line inside draw()'s body
    EXPECT_EQ(selectedText().compare(0, 6, "draw()"), 0) << selectedText();
    explorer_->setCaret(sourcePath(), 8);   // its closing brace
    EXPECT_EQ(selectedText().compare(0, 6, "draw()"), 0) << selectedText();
    explorer_->setCaret(sourcePath(), 10);
    EXPECT_EQ(selectedText().compare(0, 7, "count()"), 0) << selectedText();
    explorer_->setCaret(sourcePath(), 9);   // between the two definitions: neither, so the selection stays
    EXPECT_EQ(selectedText().compare(0, 7, "count()"), 0) << selectedText();

    explorer_->setCaret(headerPath(), 15);   // `private:`, between two members: the class
    EXPECT_EQ(selectedText(), "class Canvas   classes.h");
    explorer_->setCaret(headerPath(), 9);    // `void draw() const;`
    EXPECT_EQ(selectedText().compare(0, 6, "draw()"), 0) << selectedText();
}

TEST(WorkspaceInfoTest, TheUsersIncludeFoldersReachTheEditorWhateverTheCommandLine) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("workspace_includes_" + std::to_string(::GetCurrentProcessId()));
    const auto write = [&root](const std::string& name, const std::string& text) {
        fs::create_directories((root / name).parent_path());
        std::ofstream(root / name, std::ios::binary) << text;
    };
    write("shared/shared.h", "#pragma once\n#define FROM 1\n");
    write("own/shared.h", "#pragma once\n#define FROM 2\n");
    const std::string text = "#include <shared.h>\nint a[FROM == 1 ? 1 : -1];\n";
    write("plain/a.cpp", text);
    write("plain/compile_flags.txt", "-std=c++17\n");
    write("cl/a.cpp", text);
    write("cl/compile_commands.json", "[{\"directory\": \"" + (root / "cl").generic_u8string() + "\", \"command\": \"cl.exe /nologo /std:c++17 /c a.cpp\", \"file\": \"a.cpp\"}]");
    const auto errors = [&](const std::string& name) {
        const std::string file = (root / name).generic_u8string();
        return cpptools::Parser().parseBuffer(file, text, WorkspaceInfo::instance().compileFlagsFor(file).args).diagnostics.size();
    };
    EXPECT_GT(errors("plain/a.cpp"), 0u);
    EXPECT_GT(errors("cl/a.cpp"), 0u);

    const unsigned before = WorkspaceInfo::instance().compileSettingsVersion();
    WorkspaceInfo::instance().setIncludeFolders({ (root / "shared").u8string() });
    EXPECT_NE(WorkspaceInfo::instance().compileSettingsVersion(), before) << "open editors look their flags up again";
    EXPECT_EQ(errors("plain/a.cpp"), 0u);
    EXPECT_EQ(errors("cl/a.cpp"), 0u);
    // A project's own folder comes first.
    write("plain/compile_flags.txt", "-std=c++17\n-I" + (root / "own").generic_u8string() + "\n");
    EXPECT_GT(errors("plain/a.cpp"), 0u) << "FROM is 2";

    WorkspaceInfo::instance().setIncludeFolders({});
    std::error_code ec;
    fs::remove_all(root, ec);
}

// CL-6: another language's types come from outside (bob's from BobClassesController), under their module.
TEST_F(ClassRowsTest, ProvidedTypesGetRowsOfTheirOwn) {
    const auto type = [](const std::string& name, classmodel::TypeKind kind) {
        classmodel::Type t;
        t.id = "bob:scene::" + name;
        t.name = name;
        t.qualifiedName = "scene." + name;
        t.language = "bob";
        t.kind = kind;
        t.accessLevels = { classmodel::Access::Public, classmodel::Access::Private };
        t.decl.file = "C:/bob/scene.bob";
        t.decl.line = 3;
        t.definition = t.decl;
        return t;
    };
    classmodel::Type item = type("Item", classmodel::TypeKind::Class);
    classmodel::Type list = type("List", classmodel::TypeKind::Class);
    list.fields.resize(1);
    list.fields[0].id = list.id + "/items";
    list.fields[0].name = "items";
    list.fields[0].access = classmodel::Access::Private;
    classmodel::TypeRef target;
    target.kind = classmodel::TypeRef::Kind::Named;
    target.name = "scene.Item";
    target.id = item.id;
    classmodel::TypeRef held = target;
    held.name = "class";
    held.id.clear();
    held.arguments = { target };
    list.fields[0].type.kind = classmodel::TypeRef::Kind::Named;
    list.fields[0].type.name = "array";
    list.fields[0].type.spelling = "array of: Item";
    list.fields[0].type.arguments = { held };
    list.methods.resize(1);
    list.methods[0].id = list.id + "/-at:";
    list.methods[0].name = "at:";
    list.methods[0].signature = "at: (i: int32) -> Item";
    list.methods[0].access = classmodel::Access::Public;
    list.methods[0].definition = list.decl;

    explorer_->provideTypes("bob", { { "C:/bob/scene.bob", { item, list, type("Tint", classmodel::TypeKind::Enum) } } });
    EXPECT_EQ(rowAt({ "namespace scene", "class List", "private", "items" }), "items   array of: Item   owns *");
    EXPECT_EQ(rowAt({ "namespace scene", "class List", "public", "at:" }), "at:   at: (i: int32) -> Item") << "no () on a selector";
    EXPECT_FALSE(rowAt({ "namespace scene", "enum Tint" }).empty());
    EXPECT_FALSE(rowAt({ "namespace shapes", "class Canvas" }).empty()) << "C++'s stay";

    explorer_->setFilter(L"scene.list");
    EXPECT_FALSE(rowAt({ "namespace scene", "class List" }).empty());
    explorer_->setFilter(L"");

    explorer_->provideTypes("bob", { { "C:/bob/scene.bob", { item } } });
    EXPECT_EQ(rows(pathTo({ "namespace scene" })).size(), 1u) << "List and Tint are gone";
    explorer_->provideTypes("bob", { { "C:/bob/scene.bob", {} } });
    EXPECT_FALSE(hasRow(rows(), "namespace scene"));

    explorer_->setTypesNote("No bob classes: why");
    EXPECT_EQ(rows().front(), "No bob classes: why");
    EXPECT_FALSE(rowAt({ "namespace shapes", "class Canvas" }).empty()) << "C++'s stay";
    explorer_->setTypesNote("");
    EXPECT_FALSE(hasRow(rows(), "No bob classes: why"));
}

TEST_F(ProjectExplorerTest, AMissingCompilerIsSaidInsteadOfNothingIndexed) {
    const std::filesystem::path empty = dir_ / "only_bob";
    std::filesystem::create_directories(empty);
    explorer_->setRoot(empty.generic_string());
    EXPECT_EQ(rows(), std::vector<std::string>{ "Nothing is indexed yet." });
    explorer_->setTypesNote("No bob classes: why");
    EXPECT_EQ(rows(), std::vector<std::string>{ "No bob classes: why" });
}
