// cmakemodel::CMakeFileEditor and the plan* functions: exact before/after text.

#include <cmakemodel/editor.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using namespace cmakemodel;

namespace
{
    // The text after the plan, or a marker naming the status and reason.
    std::wstring after(const std::wstring& text, const EditPlan& plan)
    {
        if (plan.status != EditStatus::Changed)
        {
            return (plan.status == EditStatus::Unchanged ? L"<unchanged: " : L"<refused: ") + plan.reason + L">";
        }
        std::wstring out = text;
        EXPECT_TRUE(applyEdits(out, plan.edits));
        return out;
    }

    std::wstring addSource(const std::wstring& text, const wchar_t* target, const wchar_t* source, std::uint32_t at = 0)
    {
        return after(text, CMakeFileEditor(text).addSource(target, source, at));
    }

    std::wstring removeSource(const std::wstring& text, const wchar_t* target, const wchar_t* source)
    {
        return after(text, CMakeFileEditor(text).removeSource(target, source));
    }

    std::wstring addLink(const std::wstring& text, const wchar_t* target, const wchar_t* item, LinkScope scope = LinkScope::Private)
    {
        return after(text, CMakeFileEditor(text).addLink(target, item, scope));
    }

    std::wstring removeLink(const std::wstring& text, const wchar_t* target, const wchar_t* item)
    {
        return after(text, CMakeFileEditor(text).removeLink(target, item));
    }

    bool startsWith(const std::wstring& s, const wchar_t* prefix)
    {
        return s.rfind(prefix, 0) == 0;
    }
}

// ---- adding sources ----

TEST(CMakeEditor, ANewSourceGoesOnItsOwnLineWhenTheOthersDo)
{
    const std::wstring text = L"add_library(core STATIC\n    src/b.cpp\n    src/a.cpp)\n";
    EXPECT_EQ(addSource(text, L"core", L"src/c.cpp"), L"add_library(core STATIC\n    src/b.cpp\n    src/a.cpp\n    src/c.cpp)\n");
}

TEST(CMakeEditor, ASortedListStaysSorted)
{
    const std::wstring text = L"add_executable(app\n  a.cpp\n  c.cpp\n  d.cpp\n)\n";
    EXPECT_EQ(addSource(text, L"app", L"b.cpp"), L"add_executable(app\n  a.cpp\n  b.cpp\n  c.cpp\n  d.cpp\n)\n");
    EXPECT_EQ(addSource(text, L"app", L"e.cpp"), L"add_executable(app\n  a.cpp\n  c.cpp\n  d.cpp\n  e.cpp\n)\n");
}

TEST(CMakeEditor, AOneLineListStaysOnOneLine)
{
    EXPECT_EQ(addSource(L"add_executable(app main.cpp)\n", L"app", L"util.cpp"), L"add_executable(app main.cpp util.cpp)\n");
    EXPECT_EQ(addSource(L"add_executable(app b.cpp c.cpp)\n", L"app", L"a.cpp"), L"add_executable(app a.cpp b.cpp c.cpp)\n");
}

TEST(CMakeEditor, AnEmptyDeclarationGetsItsFirstSource)
{
    EXPECT_EQ(addSource(L"add_library(core STATIC)\n", L"core", L"a.cpp"), L"add_library(core STATIC a.cpp)\n");
}

TEST(CMakeEditor, ATrailingCommentStaysOnItsLine)
{
    const std::wstring text = L"add_executable(app\n    main.cpp  # entry point\n    )\n";
    EXPECT_EQ(addSource(text, L"app", L"x.cpp"), L"add_executable(app\n    main.cpp  # entry point\n    x.cpp\n    )\n");
}

TEST(CMakeEditor, WindowsLineEndingsAreKept)
{
    const std::wstring text = L"add_executable(app\r\n    b.cpp\r\n    a.cpp)\r\n";
    EXPECT_EQ(addSource(text, L"app", L"c.cpp"), L"add_executable(app\r\n    b.cpp\r\n    a.cpp\r\n    c.cpp)\r\n");
}

TEST(CMakeEditor, APathWithASpaceIsQuoted)
{
    EXPECT_EQ(addSource(L"add_executable(app main.cpp)\n", L"app", L"my file.cpp"), L"add_executable(app main.cpp \"my file.cpp\")\n");
}

TEST(CMakeEditor, AnAlreadyListedSourceIsLeftAlone)
{
    const std::wstring text = L"add_executable(app\n    ./Src/Main.cpp\n    ${CMAKE_CURRENT_SOURCE_DIR}/util.cpp)\n";
    const EditPlan plan = CMakeFileEditor(text).addSource(L"app", L"src/main.cpp");
    EXPECT_EQ(plan.status, EditStatus::Unchanged);
    EXPECT_EQ(plan.line, 2u);
    EXPECT_EQ(CMakeFileEditor(text).addSource(L"app", L"util.cpp").status, EditStatus::Unchanged);
}

TEST(CMakeEditor, SourcesInAVariableGoIntoItsSet)
{
    const std::wstring text = L"set(APP_SOURCES\n    main.cpp\n    window.cpp)\nadd_executable(app ${APP_SOURCES})\n";
    EXPECT_EQ(addSource(text, L"app", L"zoo.cpp"), L"set(APP_SOURCES\n    main.cpp\n    window.cpp\n    zoo.cpp)\nadd_executable(app ${APP_SOURCES})\n");
}

TEST(CMakeEditor, SourcesFromAGlobAreRefused)
{
    const std::wstring text = L"file(GLOB APP_SOURCES src/*.cpp)\nadd_executable(app ${APP_SOURCES})\n";
    const EditPlan plan = CMakeFileEditor(text).addSource(L"app", L"src/x.cpp");
    EXPECT_EQ(plan.status, EditStatus::Refused);
    EXPECT_NE(plan.reason.find(L"APP_SOURCES"), std::wstring::npos);
    EXPECT_EQ(plan.line, 2u);
}

TEST(CMakeEditor, ATargetMadeInALoopIsRefused)
{
    const std::wstring text = L"foreach(t one two)\n  add_executable(one main.cpp)\nendforeach()\n";
    EXPECT_TRUE(startsWith(addSource(text, L"one", L"x.cpp"), L"<refused:"));
}

TEST(CMakeEditor, AnUnknownTargetIsRefused)
{
    EXPECT_TRUE(startsWith(addSource(L"add_executable(app main.cpp)\n", L"other", L"x.cpp"), L"<refused:"));
}

TEST(CMakeEditor, TargetSourcesPrivateIsUsedWhenTheDeclarationListsNone)
{
    const std::wstring text = L"add_library(core)\ntarget_sources(core\n    PUBLIC api.h\n    PRIVATE\n        a.cpp)\n";
    EXPECT_EQ(addSource(text, L"core", L"b.cpp"), L"add_library(core)\ntarget_sources(core\n    PUBLIC api.h\n    PRIVATE\n        a.cpp\n        b.cpp)\n");
}

TEST(CMakeEditor, TheDeclarationLinePicksOneOfTwoDeclarations)
{
    const std::wstring text = L"if(WIN32)\n  add_executable(app win.cpp)\nelse()\n  add_executable(app posix.cpp)\nendif()\n";
    EXPECT_TRUE(startsWith(addSource(text, L"app", L"x.cpp"), L"<refused:"));
    EXPECT_EQ(addSource(text, L"app", L"x.cpp", 4), L"if(WIN32)\n  add_executable(app win.cpp)\nelse()\n  add_executable(app posix.cpp x.cpp)\nendif()\n");
}

TEST(CMakeEditor, AnImportedTargetIsNotADeclaration)
{
    const std::wstring text = L"add_library(ext SHARED IMPORTED)\n";
    EXPECT_TRUE(startsWith(addSource(text, L"ext", L"x.cpp"), L"<refused:"));
}

// ---- removing sources ----

TEST(CMakeEditor, RemovingASourceOnItsOwnLineRemovesTheLine)
{
    const std::wstring text = L"add_executable(app\n    a.cpp\n    b.cpp\n    c.cpp)\n";
    EXPECT_EQ(removeSource(text, L"app", L"b.cpp"), L"add_executable(app\n    a.cpp\n    c.cpp)\n");
    EXPECT_EQ(removeSource(text, L"app", L"c.cpp"), L"add_executable(app\n    a.cpp\n    b.cpp)\n");
}

TEST(CMakeEditor, RemovingFromAOneLineListKeepsTheRest)
{
    EXPECT_EQ(removeSource(L"add_executable(app a.cpp b.cpp c.cpp)\n", L"app", L"b.cpp"), L"add_executable(app a.cpp c.cpp)\n");
    EXPECT_EQ(removeSource(L"add_executable(app a.cpp b.cpp c.cpp)\n", L"app", L"A.CPP"), L"add_executable(app b.cpp c.cpp)\n");
}

TEST(CMakeEditor, RemovingTwoNeighboursMergesTheirRanges)
{
    const std::wstring text = L"add_executable(app\n    a.cpp\n    b.cpp\n    b.cpp)\n";
    EXPECT_EQ(removeSource(text, L"app", L"b.cpp"), L"add_executable(app\n    a.cpp)\n");
}

TEST(CMakeEditor, ACommentBeforeARemovedSourceSurvives)
{
    const std::wstring text = L"add_executable(app\n    a.cpp # main\n    b.cpp)\n";
    EXPECT_EQ(removeSource(text, L"app", L"b.cpp"), L"add_executable(app\n    a.cpp # main\n)\n");
}

TEST(CMakeEditor, RemovingASourceFromItsSetVariable)
{
    const std::wstring text = L"set(SRC a.cpp b.cpp)\nadd_executable(app ${SRC})\n";
    EXPECT_EQ(removeSource(text, L"app", L"a.cpp"), L"set(SRC b.cpp)\nadd_executable(app ${SRC})\n");
}

TEST(CMakeEditor, EmptyingTargetSourcesRemovesTheCall)
{
    const std::wstring text = L"add_library(core a.cpp)\ntarget_sources(core PRIVATE b.cpp)\nmessage(done)\n";
    EXPECT_EQ(removeSource(text, L"core", L"b.cpp"), L"add_library(core a.cpp)\nmessage(done)\n");
}

TEST(CMakeEditor, RemovingASourceThatIsntListed)
{
    EXPECT_TRUE(startsWith(removeSource(L"add_executable(app a.cpp)\n", L"app", L"x.cpp"), L"<unchanged:"));
    const std::wstring globbed = L"file(GLOB SRC *.cpp)\nadd_executable(app ${SRC})\n";
    EXPECT_TRUE(startsWith(removeSource(globbed, L"app", L"x.cpp"), L"<refused:"));
}

// ---- links ----

TEST(CMakeEditor, ALinkJoinsTheMatchingSection)
{
    const std::wstring text = L"add_executable(app main.cpp)\ntarget_link_libraries(app PUBLIC base PRIVATE core)\n";
    EXPECT_EQ(addLink(text, L"app", L"util"), L"add_executable(app main.cpp)\ntarget_link_libraries(app PUBLIC base PRIVATE core util)\n");
    EXPECT_EQ(addLink(text, L"app", L"api", LinkScope::Public), L"add_executable(app main.cpp)\ntarget_link_libraries(app PUBLIC base api PRIVATE core)\n");
}

TEST(CMakeEditor, ALinkWithNoCallGetsANewOneAfterTheTargetsOtherCommands)
{
    const std::wstring text = L"add_executable(app main.cpp)\ntarget_include_directories(app PRIVATE inc)\n\nadd_executable(other o.cpp)\n";
    EXPECT_EQ(addLink(text, L"app", L"core"),
              L"add_executable(app main.cpp)\ntarget_include_directories(app PRIVATE inc)\ntarget_link_libraries(app PRIVATE core)\n\nadd_executable(other o.cpp)\n");
}

TEST(CMakeEditor, ALinkInAConditionalCallDoesNotCount)
{
    const std::wstring text = L"add_executable(app main.cpp)\nif(MSVC)\n  target_link_libraries(app PRIVATE dbghelp)\nendif()\n";
    EXPECT_EQ(addLink(text, L"app", L"core"),
              L"add_executable(app main.cpp)\ntarget_link_libraries(app PRIVATE core)\nif(MSVC)\n  target_link_libraries(app PRIVATE dbghelp)\nendif()\n");
}

TEST(CMakeEditor, ThePlainSignatureIsKept)
{
    const std::wstring text = L"add_executable(app main.cpp)\ntarget_link_libraries(app core)\n";
    EXPECT_EQ(addLink(text, L"app", L"util"), L"add_executable(app main.cpp)\ntarget_link_libraries(app core util)\n");
}

TEST(CMakeEditor, AnExistingLinkIsLeftAlone)
{
    const std::wstring text = L"add_executable(app main.cpp)\ntarget_link_libraries(app PRIVATE core)\n";
    EXPECT_TRUE(startsWith(addLink(text, L"app", L"core"), L"<unchanged:"));
}

TEST(CMakeEditor, RemovingTheLastLinkOfASectionRemovesItsKeyword)
{
    const std::wstring text = L"add_executable(app main.cpp)\ntarget_link_libraries(app PUBLIC base PRIVATE core)\n";
    EXPECT_EQ(removeLink(text, L"app", L"core"), L"add_executable(app main.cpp)\ntarget_link_libraries(app PUBLIC base)\n");
}

TEST(CMakeEditor, RemovingTheOnlyLinkRemovesTheCall)
{
    const std::wstring text = L"add_executable(app main.cpp)\ntarget_link_libraries(app\n    PRIVATE\n        core)\nmessage(x)\n";
    EXPECT_EQ(removeLink(text, L"app", L"core"), L"add_executable(app main.cpp)\nmessage(x)\n");
}

// ---- this repository's own files ----

namespace
{
    std::wstring repoFile(const char* relative)
    {
        const std::optional<std::wstring> text = readCMakeFile(std::filesystem::path(CMAKE_EDITOR_REPO_ROOT) / relative);
        return text ? *text : std::wstring();
    }
}

// Adding a source to every literal-source target in the root CMakeLists.txt and removing it again gives back the
// exact file.
TEST(CMakeEditor, AddThenRemoveRoundTripsOnThisRepositorysCMakeLists)
{
    const std::wstring text = repoFile("CMakeLists.txt");
    ASSERT_FALSE(text.empty());
    const lex::cmake::ParseResult parsed = lex::cmake::parse(text);
    int tried = 0;
    for (const lex::cmake::Command& c : parsed.commands)
    {
        if (!(c.is(L"add_executable") || c.is(L"add_library")) || c.args.size() < 2 || c.args[1].value == L"IMPORTED"
            || c.args[1].value == L"ALIAS")
        {
            continue;
        }
        const std::wstring target = c.args[0].value;
        const EditPlan add = CMakeFileEditor(text).addSource(target, L"src/zz_roundtrip.cpp", c.line + 1);
        if (add.status != EditStatus::Changed)
        {
            continue;
        }
        std::wstring added = text;
        ASSERT_TRUE(applyEdits(added, add.edits));
        const EditPlan remove = CMakeFileEditor(added).removeSource(target, L"src/zz_roundtrip.cpp", c.line + 1);
        ASSERT_EQ(remove.status, EditStatus::Changed) << std::filesystem::path(target).u8string();
        std::wstring removed = added;
        ASSERT_TRUE(applyEdits(removed, remove.edits));
        EXPECT_EQ(removed, text) << std::filesystem::path(target).u8string();
        ++tried;
    }
    EXPECT_GT(tried, 10);
}

TEST(CMakeEditor, AddThenRemoveALinkRoundTripsOnThisRepositorysCMakeLists)
{
    const std::wstring text = repoFile("CMakeLists.txt");
    for (const wchar_t* target : {L"codetools", L"cmakemodel", L"cppbuild", L"testharness"})
    {
        const EditPlan add = CMakeFileEditor(text).addLink(target, L"zz_roundtrip");
        ASSERT_EQ(add.status, EditStatus::Changed) << add.reason.size();
        std::wstring added = text;
        ASSERT_TRUE(applyEdits(added, add.edits));
        const EditPlan remove = CMakeFileEditor(added).removeLink(target, L"zz_roundtrip");
        ASSERT_EQ(remove.status, EditStatus::Changed);
        std::wstring removed = added;
        ASSERT_TRUE(applyEdits(removed, remove.edits));
        EXPECT_EQ(removed, text);
    }
}

// ---- project level ----

namespace
{
    struct TempProject
    {
        std::filesystem::path root;

        TempProject()
        {
            root = std::filesystem::temp_directory_path() / "cmake_editor_test";
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(root / "lib" / "src");
        }
        ~TempProject()
        {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }
        void write(const char* relative, const char* text) const
        {
            std::ofstream(root / relative, std::ios::binary) << text;
        }
    };
}

TEST(CMakeEditor, ThePlanEditsTheFileThatDeclaresTheTargetWithAPathRelativeToIt)
{
    TempProject project;
    project.write("CMakeLists.txt", "add_subdirectory(lib)\n");
    project.write("lib/CMakeLists.txt", "add_library(core STATIC\n    src/a.cpp)\n");

    Model model;
    model.sourceDir = project.root.u8string();
    Target core;
    core.name = "core";
    core.defined = {"lib/CMakeLists.txt", 1, "add_library"};
    core.sources.push_back({"lib/src/a.cpp", false, "Source Files", "", core.defined});
    model.targets.push_back(core);

    const FileEditPlan add = planAddSource(model, "core", project.root / "lib" / "src" / "b.cpp");
    EXPECT_EQ(add.file, (project.root / "lib" / "CMakeLists.txt").lexically_normal());
    std::wstring text = *readCMakeFile(add.file);
    EXPECT_EQ(after(text, add.plan), L"add_library(core STATIC\n    src/a.cpp\n    src/b.cpp)\n");

    const FileEditPlan remove = planRemoveSource(model, "core", "lib/src/a.cpp");
    EXPECT_EQ(after(text, remove.plan), L"add_library(core STATIC)\n");

    const FileEditPlan link = planAddLink(model, "core", "zlib", LinkScope::Public);
    EXPECT_EQ(after(text, link.plan), L"add_library(core STATIC\n    src/a.cpp)\ntarget_link_libraries(core PUBLIC zlib)\n");

    EXPECT_EQ(planAddSource(model, "nope", "x.cpp").plan.status, EditStatus::Refused);
}

TEST(CMakeEditor, ThePlanReadsThroughTheCallersReader)
{
    Model model;
    model.sourceDir = "C:/proj";
    Target app;
    app.name = "app";
    app.defined = {"CMakeLists.txt", 1, "add_executable"};
    model.targets.push_back(app);

    const ReadText unsaved = [](const std::filesystem::path&) -> std::optional<std::wstring> { return L"add_executable(app main.cpp)\n"; };
    const FileEditPlan plan = planAddSource(model, "app", "C:/proj/sub/x.cpp", unsaved);
    EXPECT_EQ(after(L"add_executable(app main.cpp)\n", plan.plan), L"add_executable(app main.cpp sub/x.cpp)\n");
}
