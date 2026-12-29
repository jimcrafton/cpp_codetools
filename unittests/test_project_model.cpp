// The Products view's project models: pending rows, the CMake model's names and plans, and the bob model over real files
// (ProjectModel.h, ide/CMakeProjectModel.h, ide/BobProjectModel.h).
#include <BobProjectModel.h>
#include <CMakeProjectModel.h>
#include <NewFile.h>

#include "../3rdparty/newui/unittests/testowner.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <fstream>
#include <iterator>

using namespace codetools;
using namespace CodeToolsVsix;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

struct Folder {
    fs::path path = fs::canonical(fs::temp_directory_path()) / ("project_model_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
    Folder() { fs::create_directories(path); }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const std::string& name, const std::string& text) const {
        fs::create_directories((path / name).parent_path());
        std::ofstream(path / name, std::ios::binary) << text;
    }
    std::string read(const std::string& name) const {
        std::ifstream in(path / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    void apply(const ProjectAddPlan& plan) const {
        ASSERT_EQ(plan.refused, "");
        std::vector<NewFileText> files;
        for (const cmakemodel::NewFile& file : plan.files) {
            files.push_back({ file.path, file.text });
        }
        std::string error;
        ASSERT_TRUE(writeNewFiles(files, error)) << error;
        for (const cmakemodel::FileEdits& file : plan.edits) {
            std::wstring text = cmakemodel::readCMakeFile(file.path).value_or(L"");
            ASSERT_TRUE(cmakemodel::applyEdits(text, file.edits));
            std::ofstream(file.path, std::ios::binary) << fs::path(text).u8string();
        }
    }
};

ProjectAdd toHeading(const std::string& heading, const std::string& kind) {
    ProjectAdd add;
    add.heading = heading;
    add.kind = kind;
    return add;
}

ProjectAdd toList(const std::string& target, const std::string& list) {
    ProjectAdd add;
    add.target = target;
    add.list = list;
    return add;
}

std::shared_ptr<cmakemodel::Model> cmakeProject(const Folder& folder) {
    folder.write("CMakeLists.txt", "project(p)\nadd_library(core STATIC\n    src/a.cpp)\n");
    folder.write("src/a.cpp", "");
    folder.write("src/spare.cpp", "");
    folder.write("src/notes.txt", "");
    auto model = std::make_shared<cmakemodel::Model>();
    model->sourceDir = folder.path.generic_u8string();
    cmakemodel::Target core;
    core.name = "core";
    core.type = cmakemodel::TargetType::StaticLibrary;
    core.kind = cmakemodel::ProductKind::Library;
    core.defined = { "CMakeLists.txt", 2, "add_library" };
    core.sources.push_back({ "src/a.cpp", false, "Source Files", "", core.defined });
    model->targets = { core };
    return model;
}

const char* const kBob = "{\n    // the programs\n    targets: [\n        { name: \"app\", main: \"src/app.bob\" },   // first\n    ],\n}\n";

} // namespace

TEST(ProjectModelTest, APendingRowGoesWhenItIsDescribedOrItsRunIsOver) {
    Folder folder;
    TestOwner owner;
    auto* model = owner.make<CMakeProjectModel>();
    const auto cmake = cmakeProject(folder);
    model->cmakeRead(cmake);
    int changes = 0;
    newui::ScopedConnection changed;
    changed = model->onChanged.add([&changes](newui::Model&) {
        ++changes;
        return newui::SyncReturn::Handled;
    });
    model->setPending({ toHeading("applications", CMakeProjectModel::kExecutable), "app", "configuring..." });
    EXPECT_TRUE(model->pending().has_value());
    EXPECT_EQ(changes, 1);
    model->cmakeRead(cmake);
    EXPECT_TRUE(model->pending().has_value()) << "an older description, the run is still going";
    model->pendingRunDone();
    model->cmakeRead(cmake);
    EXPECT_FALSE(model->pending().has_value()) << "CMake answered without it";

    model->setPending({ toHeading("libraries", CMakeProjectModel::kStatic), "core", "configuring..." });
    EXPECT_FALSE(model->pending().has_value()) << "there already";

    model->setPending({ toList("core", "links"), "ws2_32", "configuring..." });
    ASSERT_TRUE(model->pending().has_value());
    auto linked = std::make_shared<cmakemodel::Model>(*cmake);
    linked->targets[0].links.push_back({ cmakemodel::LinkKind::File, "ws2_32.lib", {} });
    model->cmakeRead(linked);
    EXPECT_FALSE(model->pending().has_value()) << "listed as the linker's file";
}

TEST(ProjectModelTest, CMakeSuggestsFreeNamesAndTheSourcesNoTargetHas) {
    Folder folder;
    TestOwner owner;
    auto* model = owner.make<CMakeProjectModel>();
    EXPECT_TRUE(model->kinds("applications").empty()) << "nothing read yet";
    model->cmakeRead(cmakeProject(folder));
    ASSERT_EQ(model->kinds("applications").size(), 1u);
    EXPECT_EQ(model->kinds("applications")[0].suggestedName, "app");
    folder.write("app/x.txt", "");
    EXPECT_EQ(model->kinds("applications")[0].suggestedName, "app2") << "the folder is taken";
    EXPECT_EQ(model->kinds("libraries").size(), 2u);
    EXPECT_TRUE(model->kinds("tools").empty());
    EXPECT_EQ(model->suggestions(toList("core", "sources"), ""), Names{ "spare.cpp" });
    EXPECT_EQ(model->suggestions(toList("core", "sources"), "SPA"), Names{ "spare.cpp" });
    EXPECT_EQ(model->suggestions(toList("core", "sources"), "zz"), Names{});
    EXPECT_EQ(matching({ "xab", "abc", "c" }, "ab"), (Names{ "abc", "xab" }));
}

TEST(ProjectModelTest, CMakeAddsAnExistingSourceOrMakesANewOne) {
    Folder folder;
    TestOwner owner;
    auto* model = owner.make<CMakeProjectModel>();
    model->cmakeRead(cmakeProject(folder));
    const auto plan = [&](const std::string& name) { return model->plan(toList("core", "sources"), name, cmakemodel::readCMakeFile); };
    EXPECT_TRUE(plan("spare.cpp").files.empty()) << "it is there";
    folder.apply(plan("spare.cpp"));
    folder.apply(plan("sub/fresh.cpp"));
    EXPECT_TRUE(fs::exists(folder.path / "src/sub/fresh.cpp"));
    EXPECT_EQ(folder.read("CMakeLists.txt"), "project(p)\nadd_library(core STATIC\n    src/a.cpp\n    src/spare.cpp\n    src/sub/fresh.cpp)\n");
    for (const char* bad : { "", "../x.cpp", "C:/x.cpp", "a?.cpp", "a.cpp" }) {
        EXPECT_NE(plan(bad).refused, "") << bad;
    }
    EXPECT_NE(model->plan(toHeading("tests", CMakeProjectModel::kGoogleTest), "t", cmakemodel::readCMakeFile).question, "") << "it would download";
    EXPECT_EQ(model->plan(toHeading("applications", CMakeProjectModel::kExecutable), "a", cmakemodel::readCMakeFile).question, "");
}

TEST(ProjectModelTest, BobListsItsTargetsAndTheirModules) {
    Folder folder;
    folder.write("bob.json5", "{ modules: [\"lib\"], targets: [ { name: \"app\", main: \"src/app.bob\" }, { name: \"geo\", main: \"lib/geo.bob\", kind: \"dll\" },\n"
                              "  { name: \"broken\", main: \"src/none.bob\" } ] }\n");
    folder.write("src/app.bob", "program app, 0.1.0\nimport shapes;\n{\n}\n");
    folder.write("lib/shapes.bob", "module shapes, 0.1.0\nimport base;\n{\n}\n");
    folder.write("lib/base.bob", "module base, 0.1.0\n{\n}\n");
    folder.write("lib/geo.bob", "lib geo, 0.1.0\n{\n}\n");
    TestOwner owner;
    auto* model = owner.make<BobProjectModel>();
    model->read(folder.path);
    ASSERT_NE(model->description(), nullptr) << model->message();
    const auto& headings = model->description()->headings;
    ASSERT_EQ(headings.size(), 2u) << "bob has no test kind";
    ASSERT_EQ(headings[0].targets.size(), 2u);
    ASSERT_EQ(headings[1].targets.size(), 1u);
    EXPECT_EQ(headings[1].targets[0].detail, "shared library");
    EXPECT_EQ(headings[0].targets[0].role, ProductRole::Program);
    EXPECT_EQ(headings[1].targets[0].role, ProductRole::Library);
    const ProjectList& modules = headings[0].targets[0].lists.at(0);
    ASSERT_EQ(modules.items.size(), 2u);
    EXPECT_EQ(modules.items[0].text, "base") << "through shapes";
    EXPECT_EQ(modules.items[1].text, "shapes");
    EXPECT_EQ(headings[0].targets[1].lists.at(0).items.at(0).kind, ProjectItem::Kind::Note) << "says what is wrong";

    folder.write("bob.json5", "{ targets: [");
    model->filesChanged();
    EXPECT_EQ(model->description(), nullptr);
    EXPECT_NE(model->message().find("bob.json5"), std::string::npos);
}

TEST(ProjectModelTest, BobAddsATargetAndKeepsTheFilesComments) {
    Folder folder;
    folder.write("bob.json5", kBob);
    folder.write("src/app.bob", "program app, 0.1.0\n{\n}\n");
    TestOwner owner;
    auto* model = owner.make<BobProjectModel>();
    model->read(folder.path);
    EXPECT_EQ(model->kinds("applications").at(0).suggestedName, "app2");
    folder.apply(model->plan(toHeading("libraries", "bobdll"), "geo", cmakemodel::readCMakeFile));
    const std::string text = folder.read("bob.json5");
    EXPECT_NE(text.find("// the programs"), std::string::npos);
    EXPECT_NE(text.find("// first"), std::string::npos) << text;
    EXPECT_NE(text.find("{ name: \"geo\", main: \"src/geo.bob\", kind: \"bobdll\" }"), std::string::npos) << text;
    model->filesChanged();
    ASSERT_NE(model->description(), nullptr) << model->message() << text;
    EXPECT_EQ(model->description()->headings[1].targets.at(0).name, "geo");
    for (const char* bad : { "", "2x", "a-b", "APP", "a.b", "con" }) {
        EXPECT_NE(model->plan(toHeading("applications", "exe"), bad, cmakemodel::readCMakeFile).refused, "") << bad;
    }
}

TEST(ProjectModelTest, BobImportsAModuleOrMakesOne) {
    Folder folder;
    folder.write("bob.json5", kBob);
    folder.write("src/app.bob", "# notes\nprogram app, 0.1.0\n{\n}\n");
    folder.write("src/base.bob", "module base, 0.1.0\n{\n}\n");
    TestOwner owner;
    auto* model = owner.make<BobProjectModel>();
    model->read(folder.path);
    const auto plan = [&](const std::string& name) { return model->plan(toList("app", "modules"), name, cmakemodel::readCMakeFile); };
    EXPECT_EQ(model->suggestions(toList("app", "modules"), ""), Names{ "base" });
    folder.apply(plan("base"));
    EXPECT_EQ(folder.read("src/app.bob"), "# notes\nprogram app, 0.1.0\nimport base;\n{\n}\n");
    EXPECT_NE(plan("base").refused.find("already"), std::string::npos);
    folder.apply(plan("core.io"));
    EXPECT_EQ(folder.read("src/app.bob"), "# notes\nprogram app, 0.1.0\nimport base;\nimport core.io;\n{\n}\n");
    EXPECT_NE(folder.read("src/core.io.bob").find("module core.io, 0.1.0"), std::string::npos);
    model->filesChanged();
    EXPECT_EQ(model->description()->headings[0].targets.at(0).lists.at(0).items.size(), 2u);
    EXPECT_EQ(model->suggestions(toList("app", "modules"), ""), Names{});
    EXPECT_NE(plan("app").refused, "");
    folder.write("src/app.bob", "program app, 0.1.0 {\n}\n");
    EXPECT_NE(plan("base").refused.find("by hand"), std::string::npos);
}

TEST(ProjectModelTest, NewFilesAreTakenBackWithTheFoldersMadeForThem) {
    Folder folder;
    folder.write("there.txt", "mine");
    std::string error;
    EXPECT_FALSE(writeNewFiles({ { folder.path / "a/b/x.txt", "x" }, { folder.path / "there.txt", "y" } }, error));
    EXPECT_NE(error.find("already there"), std::string::npos);
    EXPECT_FALSE(fs::exists(folder.path / "a"));
    EXPECT_EQ(folder.read("there.txt"), "mine");
    std::vector<fs::path> made;
    ASSERT_TRUE(writeNewFiles({ { folder.path / "a/b/x.txt", "x" } }, error, &made)) << error;
    folder.write("a/other.txt", "someone else's");
    removeNewFiles(made);
    EXPECT_FALSE(fs::exists(folder.path / "a/b"));
    EXPECT_TRUE(fs::exists(folder.path / "a/other.txt"));
}
