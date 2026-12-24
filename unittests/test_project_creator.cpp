// New File, Add Target and New Project as the dialogs, MCP and Python call them (ide/ProjectCreator.h): refusals, dry runs and
// what is written, for CMake and bob, over real files and a made-up window.
#include <BobProjectModel.h>
#include <CMakeProjectModel.h>
#include <ProjectCreator.h>

#include "../3rdparty/newui/unittests/testowner.h"

#include <newui/utils.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <fstream>
#include <iterator>

using namespace codetools;
using namespace scripting;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

struct Folder {
    fs::path path = fs::canonical(fs::temp_directory_path()) / ("creator_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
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
    bool has(const std::string& name) const { return fs::exists(path / name); }
    std::string at(const std::string& name) const { return (path / fs::u8path(name)).make_preferred().u8string(); }
    std::size_t count() const {
        return static_cast<std::size_t>(std::distance(fs::recursive_directory_iterator(path), fs::recursive_directory_iterator()));
    }
};

// The window: what it was asked to do.
class Creator : public ProjectCreator {
public:
    std::map<std::string, fs::path> namedFolders() const override { return named; }

    fs::path open;
    std::shared_ptr<const cmakemodel::Model> model;
    CodeToolsVsix::ProjectModel* project = nullptr;
    TemplateFolders from{fs::u8path(IDE_TEST_TEMPLATES), {}};
    std::map<std::string, fs::path> named;
    bool leaves = true;
    std::string configureError;
    Names shown;
    Names saved;
    mutable Names logged;
    std::size_t configures = 0;
    fs::path opened;

protected:
    fs::path folder() const override { return open; }
    std::shared_ptr<const cmakemodel::Model> cmake() const override { return model; }
    CodeToolsVsix::ProjectModel* projectModel() const override { return project; }
    TemplateFolders templateFolders() const override { return from; }
    void log(const std::string& line) const override { logged.push_back(line); }
    bool unsaved(const fs::path&) const override { return false; }
    void show(const fs::path& file) override { shown.push_back(file.filename().u8string()); }
    void projectFilesEdited() override {}
    void save(const fs::path& file) override { saved.push_back(file.filename().u8string()); }
    bool configure(std::string& error) override {
        ++configures;
        error = configureError;
        return error.empty();
    }
    bool mayLeaveFolder() override { return leaves; }
    void openProject(const fs::path& at, const NewProject&) override { opened = at; }
    bool openedWithCMake() const override { return fs::exists(opened / "CMakeLists.txt"); }
};

template <class Call> std::string errorOf(Call&& call) {
    try {
        call();
    } catch (const HostError& e) {
        return e.what();
    }
    return "";
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

class ProjectCreatorTest : public ::testing::Test {
protected:
    void SetUp() override { creator.open = folder.path; }

    void useCMake() {
        folder.write("CMakeLists.txt", "project(p)\nadd_library(core STATIC\n    src/a.cpp)\n");
        folder.write("src/a.cpp", "");
        auto model = std::make_shared<cmakemodel::Model>();
        model->sourceDir = folder.path.generic_u8string();
        cmakemodel::Target core;
        core.name = "core";
        core.type = cmakemodel::TargetType::StaticLibrary;
        core.kind = cmakemodel::ProductKind::Library;
        core.defined = {"CMakeLists.txt", 2, "add_library"};
        core.sources.push_back({"src/a.cpp", false, "Source Files", "", core.defined});
        model->targets = {core};
        creator.model = model;
        auto* products = owner.make<CMakeProjectModel>();
        products->cmakeRead(model);
        creator.project = products;
    }
    void useBob() {
        folder.write("bob.json5", "{\n    // the programs\n    targets: [\n        { name: \"app\", main: \"src/app.bob\" },   // first\n    ],\n}\n");
        folder.write("src/app.bob", "unit app;\n");
        auto* products = owner.make<BobProjectModel>();
        products->read(folder.path);
        creator.project = products;
    }
    CreateResult newFile(const std::string& path, const std::string& kind = "", const std::string& target = "", bool dryRun = false) {
        return creator.newFile({path, kind, target}, dryRun);
    }

    Folder folder;
    TestOwner owner;
    Creator creator;
};

} // namespace

TEST_F(ProjectCreatorTest, NewFileRefuses) {
    useCMake();
    const std::size_t before = folder.count();
    for (const char* bad : {"src/a?.cpp", "src/nul.cpp", "src/", "src/a.cpp", "none/b.cpp", "\\\\server\\share\\b.cpp"}) {
        EXPECT_NE(errorOf([&] { newFile(bad); }), "") << bad;
    }
    EXPECT_TRUE(contains(errorOf([&] { newFile("src/b.cpp", "class"); }), "pair, header, source"));
    EXPECT_TRUE(contains(errorOf([&] { newFile("notes.md", "", "core"); }), "Only a C++ source"));
    EXPECT_TRUE(contains(errorOf([&] { newFile("src/b.cpp", "", "nothing"); }), "Can't add to nothing"));
    EXPECT_EQ(folder.count(), before) << "a refusal writes nothing";
    creator.model = nullptr;
    EXPECT_NE(errorOf([&] { newFile("src/b.cpp", "", "core"); }), "");
    creator.open.clear();
    EXPECT_TRUE(contains(errorOf([&] { newFile("b.cpp"); }), "No folder is open"));
    EXPECT_EQ(folder.count(), before);
}

TEST_F(ProjectCreatorTest, NewFileGoesInTheFoldersTarget) {
    useCMake();
    const CreateResult plan = newFile("src/b.cpp", "pair", NewFileSpec::kAutoTarget, true);
    EXPECT_FALSE(plan.applied);
    EXPECT_EQ(plan.target, "core");
    ASSERT_EQ(plan.files.size(), 3u);
    EXPECT_FALSE(folder.has("src/b.cpp"));
    EXPECT_EQ(creator.configures, 0u);

    const CreateResult made = newFile("src/b.cpp", "pair", NewFileSpec::kAutoTarget);
    EXPECT_TRUE(made.applied);
    EXPECT_TRUE(made.configuring);
    EXPECT_EQ(made.summary, "Created b.h and b.cpp, added to core");
    ASSERT_EQ(made.files.size(), 3u);
    EXPECT_TRUE(made.files[0].created && made.files[1].created && !made.files[2].created);
    EXPECT_EQ(made.files[1].after, plan.files[1].after);
    EXPECT_EQ(newui::wideToUtf8(made.files[2].after), folder.read("CMakeLists.txt"));
    EXPECT_TRUE(contains(folder.read("CMakeLists.txt"), "src/b.cpp"));
    EXPECT_EQ(creator.shown, (Names{"b.h", "b.cpp"}));
    EXPECT_EQ(creator.configures, 1u);

    creator.configureError = "a build is running";
    EXPECT_EQ(newFile("src/c.cpp", "", "core").summary, "Created c.cpp, added to core (not configured: a build is running)");
    EXPECT_EQ(newFile("src/d.cpp").target, "") << "only when asked";
    EXPECT_FALSE(contains(folder.read("CMakeLists.txt"), "d.cpp"));
}

TEST_F(ProjectCreatorTest, NewFileInABobFolder) {
    useBob();
    const CreateResult made = newFile("src/shape.bob", "", NewFileSpec::kAutoTarget);
    EXPECT_TRUE(made.applied);
    EXPECT_EQ(made.target, "");
    EXPECT_EQ(made.summary, "Created shape.bob");
    EXPECT_TRUE(folder.has("src/shape.bob"));
    EXPECT_EQ(creator.configures, 0u);
}

TEST_F(ProjectCreatorTest, AddTargetRefuses) {
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "tool"}, false, false); }), "") << "no project";
    useCMake();
    const std::size_t before = folder.count();
    EXPECT_TRUE(contains(errorOf([&] { creator.addTarget({"program", "tool"}, false, false); }), "executable"));
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "core"}, false, false); }), "") << "taken";
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "a b"}, false, false); }), "");
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "tool", (folder.path.parent_path() / "elsewhere").u8string()}, false, false); }), "");
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "tool", "", {"../../main.cpp"}}, false, false); }), "");
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "tool", "", {"only.h"}}, false, false); }), "") << "nothing to compile";
    EXPECT_NE(errorOf([&] { creator.addTarget({"executable", "tool", "", {}, {"a;b"}}, false, false); }), "");
    EXPECT_EQ(folder.count(), before);
}

TEST_F(ProjectCreatorTest, AddTargetWithCMake) {
    useCMake();
    const NewTargetSpec spec{"executable", "tool", folder.at("tools"), {"main.cpp", "help.cpp", folder.at("src/a.cpp")}, {"core"}};
    const CreateResult plan = creator.addTarget(spec, true, false);
    EXPECT_FALSE(plan.applied);
    EXPECT_FALSE(folder.has("tools"));

    const CreateResult made = creator.addTarget(spec, false, false);
    EXPECT_TRUE(made.applied);
    EXPECT_TRUE(made.configuring);
    EXPECT_EQ(made.summary, "Added tool");
    EXPECT_EQ(made.files.size(), plan.files.size());
    EXPECT_EQ(made.files.front().madeFolder, folder.at("tools"));
    const std::string list = folder.read("tools/tool/CMakeLists.txt");
    EXPECT_TRUE(contains(list, "main.cpp") && contains(list, "help.cpp") && contains(list, "a.cpp") && contains(list, "core")) << list;
    EXPECT_TRUE(folder.has("tools/tool/main.cpp") && folder.has("tools/tool/help.cpp"));
    EXPECT_EQ(folder.read("src/a.cpp"), "") << "it was there";
    EXPECT_TRUE(contains(folder.read("CMakeLists.txt"), "add_subdirectory(tools/tool)")) << folder.read("CMakeLists.txt");
    ASSERT_TRUE(creator.project->pending().has_value());
    EXPECT_EQ(creator.project->pending()->row, "tool");
}

TEST_F(ProjectCreatorTest, AddTargetRightAfterTheFirstConfigure) {
    useCMake();
    creator.project = owner.make<CMakeProjectModel>();   // the view has read nothing yet
    EXPECT_TRUE(creator.addTarget({"executable", "tool"}, false, false).applied);
}

TEST_F(ProjectCreatorTest, ATargetsQuestionIsNotAnsweredForTheUser) {
    useCMake();
    const std::size_t before = folder.count();
    const CreateResult asked = creator.addTarget({"googletest", "core_tests"}, false, false);
    EXPECT_FALSE(asked.applied);
    EXPECT_NE(asked.question, "");
    EXPECT_EQ(folder.count(), before);
    const CreateResult made = creator.addTarget({"googletest", "core_tests"}, false, true);
    EXPECT_TRUE(made.applied);
    EXPECT_EQ(made.question, asked.question);
    EXPECT_GT(folder.count(), before);
}

TEST_F(ProjectCreatorTest, AddTargetWithBob) {
    useBob();
    EXPECT_NE(errorOf([&] { creator.addTarget({"exe", "tool", "", {"tool.bob"}}, false, false); }), "") << "bob finds its sources";
    EXPECT_NE(errorOf([&] { creator.addTarget({"exe", "tool", "", {}, {"no_such_module"}}, false, false); }), "");
    EXPECT_EQ(creator.addTarget({"exe", "tool"}, true, false).files.size(), 2u);
    EXPECT_FALSE(contains(folder.read("bob.json5"), "tool"));

    const CreateResult made = creator.addTarget({"exe", "tool", "src"}, false, false);
    EXPECT_TRUE(made.applied);
    EXPECT_FALSE(made.configuring);
    EXPECT_TRUE(contains(folder.read("bob.json5"), "tool")) << folder.read("bob.json5");
    EXPECT_TRUE(folder.has("src/tool.bob"));
    EXPECT_EQ(creator.saved, (Names{"bob.json5"}));
    EXPECT_EQ(creator.configures, 0u);
}

TEST_F(ProjectCreatorTest, TemplatesAreTheShippedOnesThenTheUsers) {
    folder.write("own/mine/template.json5", "{name: \"Mine\", description: \"d\", names: \"cmake\", open: \"a.txt\"}");
    folder.write("own/mine/a.txt", "{{name}}");
    folder.write("own/broken/template.json5", "{");
    creator.from.own = folder.path / "own";
    creator.named["bob"] = "C:\\bob";
    const std::vector<ProjectTemplateInfo> all = creator.templates();
    ASSERT_GE(all.size(), 2u);
    EXPECT_EQ(all.front().id, "console");
    EXPECT_FALSE(all.front().options.empty());
    EXPECT_EQ(all.back().id, "user/mine") << creator.logged.front();
    EXPECT_FALSE(creator.logged.empty()) << "the broken one";
    std::size_t bobFields = 0;
    for (const ProjectTemplateInfo& t : all) {
        for (const ProjectTemplateField& field : t.fields) {
            bobFields += field.id == "bob" && field.value == "C:\\bob" ? 1 : 0;
        }
    }
    EXPECT_GT(bobFields, 0u);
}

TEST_F(ProjectCreatorTest, NewProjectRefuses) {
    const std::string at = folder.path.u8string();
    folder.write("full/x.txt", "x");
    const std::size_t before = folder.count();
    EXPECT_TRUE(contains(errorOf([&] { creator.newProject({"nothing", "a", at}, false); }), "console"));
    EXPECT_NE(errorOf([&] { creator.newProject({"console", "..", at}, false); }), "");
    EXPECT_NE(errorOf([&] { creator.newProject({"console", "a", "relative"}, false); }), "");
    EXPECT_NE(errorOf([&] { creator.newProject({"console", "a", "\\\\server\\share"}, false); }), "");
    EXPECT_NE(errorOf([&] { creator.newProject({"console", "full", at}, false); }), "");
    EXPECT_NE(errorOf([&] { creator.newProject({"console", "a", at, {{"nope", true}}}, false); }), "");
    EXPECT_NE(errorOf([&] { creator.newProject({"console", "a", at, {}, {{"nope", "C:\\x"}}}, false); }), "");
    creator.leaves = false;
    const CreateResult stayed = creator.newProject({"console", "a", at}, false);
    EXPECT_FALSE(stayed.applied);
    EXPECT_NE(stayed.note, "");
    EXPECT_EQ(folder.count(), before);
}

TEST_F(ProjectCreatorTest, NewProjectOpensAndConfigures) {
    const std::string at = folder.path.u8string();
    const CreateResult plan = creator.newProject({"console", "shapes", at}, true);
    EXPECT_FALSE(plan.applied);
    EXPECT_EQ(plan.folder, folder.at("shapes"));
    EXPECT_FALSE(folder.has("shapes"));

    const CreateResult made = creator.newProject({"Console app", "shapes", at}, false);
    EXPECT_TRUE(made.applied && made.configuring);
    EXPECT_EQ(made.files.size(), plan.files.size());
    EXPECT_EQ(creator.opened, folder.path / "shapes");
    EXPECT_EQ(creator.shown, (Names{"main.cpp"}));
    EXPECT_EQ(made.summary, "Created " + folder.at("shapes"));

    creator.opened.clear();
    EXPECT_TRUE(creator.newProject({"console", "quiet", at, {}, {}, false, true}, false).applied);
    EXPECT_TRUE(creator.opened.empty());
    EXPECT_TRUE(creator.newProject({"console", "plain", at, {}, {}, true, false}, false).applied);
    EXPECT_EQ(creator.opened, folder.path / "plain");
    EXPECT_TRUE(creator.newProject({"bob", "prog", at}, false).applied);
    EXPECT_EQ(creator.configures, 1u) << "only the first asked for it and is CMake's";
}
