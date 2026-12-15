// CMakeEditService: plans against the live text (open editor, else disk) and applies through the DocumentEditService.

#include <windows.h>

#include <gtest/gtest.h>

#include <atomic>
#include <fstream>
#include <iterator>

#include "../extension/NativeEditControls/CMakeEditService.h"

using namespace CodeToolsVsix;

namespace
{
    class Project
    {
    public:
        Project()
        {
            static std::atomic<int> counter{0};
            root_ = std::filesystem::temp_directory_path()
                    / ("cmakeedit_test_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(counter++));
            std::filesystem::create_directories(root_ / "src");
            model_.sourceDir = root_.u8string();
            cmakemodel::Target app;
            app.name = "app";
            app.defined = {"CMakeLists.txt", 2, "add_executable"};
            model_.targets.push_back(app);
        }
        ~Project()
        {
            std::error_code ignored;
            std::filesystem::remove_all(root_, ignored);
        }
        std::filesystem::path write(const std::string& bytes) const
        {
            std::ofstream(cmakeLists(), std::ios::binary) << bytes;
            return cmakeLists();
        }
        std::string read() const
        {
            std::ifstream in(cmakeLists(), std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::filesystem::path cmakeLists() const { return root_ / "CMakeLists.txt"; }
        const std::filesystem::path& root() const { return root_; }
        const cmakemodel::Model& model() const { return model_; }

    private:
        std::filesystem::path root_;
        cmakemodel::Model model_;
    };

    class Editor : public IEditableDocument
    {
    public:
        explicit Editor(std::wstring text) : text_(std::move(text)) {}
        DocumentSnapshot snapshot() const override
        {
            return {text_, version_};
        }
        EditStatus applyEdits(std::uint64_t expectedVersion, const std::vector<TextEdit>& edits) override
        {
            version_ += changesUnderneath ? 1 : 0;
            if (expectedVersion != version_)
            {
                return EditStatus::VersionMismatch;
            }
            ++steps;
            return applyTextEdits(text_, edits) ? EditStatus::Ok : EditStatus::InvalidEdit;
        }
        const std::wstring& text() const { return text_; }
        bool changesUnderneath = false;   // the text changes between the read and the write
        int steps = 0;

    private:
        std::wstring text_;
        std::uint64_t version_ = 1;
    };

    CMakeEditRequest addSource(const std::string& path)
    {
        return {CMakeEditRequest::Kind::AddSource, "app", path, cmakemodel::LinkScope::Private};
    }
}

TEST(CMakeEditService, AClosedFileIsRewrittenWithItsBomAndLineEndingsKept)
{
    Project project;
    project.write("\xEF\xBB\xBF" "project(p)\r\nadd_executable(app\r\n    src/main.cpp)\r\n");
    DocumentEditService documents;
    CMakeEditService service(documents);

    const CMakeEditOutcome outcome = service.apply(project.model(), addSource((project.root() / "src" / "util.cpp").u8string()));
    ASSERT_EQ(outcome.status, cmakemodel::EditStatus::Changed) << outcome.reason;
    EXPECT_TRUE(outcome.applied) << outcome.reason;
    EXPECT_EQ(outcome.line, 4u);
    EXPECT_EQ(project.read(), "\xEF\xBB\xBF" "project(p)\r\nadd_executable(app\r\n    src/main.cpp\r\n    src/util.cpp)\r\n");
}

TEST(CMakeEditService, AnOpenFileIsEditedInItsEditorAsOneStepAndNotOnDisk)
{
    Project project;
    const std::string onDisk = "project(p)\nadd_executable(app main.cpp)\n";
    project.write(onDisk);
    Editor editor(L"project(p)\nadd_executable(app main.cpp)   # unsaved comment\n");
    DocumentEditService documents;
    documents.registerEditor(project.cmakeLists(), &editor);
    CMakeEditService service(documents);

    const CMakeEditOutcome outcome = service.apply(project.model(), {CMakeEditRequest::Kind::AddLink, "app", "core"});
    ASSERT_TRUE(outcome.applied) << outcome.reason;
    EXPECT_EQ(editor.steps, 1);
    EXPECT_EQ(editor.text(), L"project(p)\nadd_executable(app main.cpp)   # unsaved comment\ntarget_link_libraries(app PRIVATE core)\n");
    EXPECT_EQ(project.read(), onDisk);
    EXPECT_EQ(outcome.line, 3u);
}

TEST(CMakeEditService, ADryRunPlansWithoutWriting)
{
    Project project;
    const std::string text = "project(p)\nadd_executable(app main.cpp)\n";
    project.write(text);
    DocumentEditService documents;
    CMakeEditService service(documents);

    const CMakeEditOutcome outcome = service.plan(project.model(), addSource("src/x.cpp"));
    EXPECT_EQ(outcome.status, cmakemodel::EditStatus::Changed);
    EXPECT_FALSE(outcome.applied);
    ASSERT_EQ(outcome.edits.size(), 1u);
    EXPECT_EQ(outcome.edits[0].text, L" src/x.cpp");
    EXPECT_EQ(outcome.before, L"project(p)\nadd_executable(app main.cpp)\n");
    EXPECT_EQ(project.read(), text);
}

TEST(CMakeEditService, AFileThatChangesUnderneathIsLeftAlone)
{
    Project project;
    project.write("add_executable(app main.cpp)\n");
    Editor editor(L"project(p)\nadd_executable(app main.cpp)\n");
    editor.changesUnderneath = true;
    DocumentEditService documents;
    documents.registerEditor(project.cmakeLists(), &editor);
    CMakeEditService service(documents);

    const CMakeEditOutcome outcome = service.apply(project.model(), addSource("x.cpp"));
    EXPECT_EQ(outcome.status, cmakemodel::EditStatus::Changed);
    EXPECT_FALSE(outcome.applied);
    EXPECT_NE(outcome.reason.find("changed"), std::string::npos);
    EXPECT_EQ(editor.steps, 0);
}

TEST(CMakeEditService, RefusalsAndNoOpsComeBackWithTheirReason)
{
    Project project;
    project.write("project(p)\nadd_executable(app main.cpp)\n");
    DocumentEditService documents;
    CMakeEditService service(documents);

    const CMakeEditOutcome same = service.apply(project.model(), addSource("main.cpp"));
    EXPECT_EQ(same.status, cmakemodel::EditStatus::Unchanged);
    EXPECT_FALSE(same.applied);
    EXPECT_EQ(same.line, 2u);
    EXPECT_STREQ(toString(same.status), "unchanged");

    const CMakeEditOutcome unknown = service.apply(project.model(), {CMakeEditRequest::Kind::RemoveLink, "nope", "core"});
    EXPECT_EQ(unknown.status, cmakemodel::EditStatus::Refused);
    EXPECT_NE(unknown.reason.find("nope"), std::string::npos);

    std::filesystem::remove(project.cmakeLists());
    const CMakeEditOutcome missing = service.apply(project.model(), addSource("y.cpp"));
    EXPECT_EQ(missing.status, cmakemodel::EditStatus::Refused);
}
