// New File's kinds, checks, writing and target choice (ide/NewFile.h).
#include <NewFile.h>

#include <gtest/gtest.h>
#include <json5/json5_input.hpp>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

struct Folder {
    fs::path path = fs::temp_directory_path() / ("new_file_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
    Folder() { fs::create_directories(path); }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const std::string& name, const std::string& text) const { std::ofstream(path / name, std::ios::binary) << text; }
    std::string read(const std::string& name) const {
        std::ifstream in(path / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
};

NewFileRequest request(NewFileKind kind, const std::string& name, const fs::path& folder = "C:\\p") {
    NewFileRequest r;
    r.kind = kind;
    r.name = name;
    r.folder = folder;
    return r;
}

std::vector<std::string> names(const NewFileRequest& r) {
    std::vector<std::string> out;
    for (const NewFileText& file : newFiles(r)) {
        out.push_back(file.path.filename().u8string());
    }
    return out;
}

using Names = std::vector<std::string>;

cmakemodel::Target target(const std::string& name, cmakemodel::TargetType type, const Names& sources) {
    cmakemodel::Target t;
    t.name = name;
    t.type = type;
    t.kind = cmakemodel::ProductKind::Library;
    t.defined = {"CMakeLists.txt", 1, "add_library"};
    for (const std::string& path : sources) {
        cmakemodel::SourceFile s;
        s.path = path;
        t.sources.push_back(s);
    }
    return t;
}

cmakemodel::Model project() {
    cmakemodel::Model m;
    m.sourceDir = "C:/p";
    m.buildDir = "C:/p/out/debug";
    m.targets = {target("app", cmakemodel::TargetType::Executable, {"main.cpp"}),
                 target("few", cmakemodel::TargetType::StaticLibrary, {"src/one.cpp"}),
                 target("many", cmakemodel::TargetType::StaticLibrary, {"C:/P/src/two.cpp", "src/three.cpp"})};
    return m;
}

} // namespace

TEST(NewFile, APairIsAHeaderAndASourceThatIncludesIt) {
    const std::vector<NewFileText> files = newFiles(request(NewFileKind::SourcePair, "widget"));
    ASSERT_EQ(files.size(), 2u);
    EXPECT_EQ(files[0].path, fs::path("C:\\p") / "widget.h");
    EXPECT_EQ(files[0].text, "#pragma once\n\n");
    EXPECT_EQ(files[1].path, fs::path("C:\\p") / "widget.cpp");
    EXPECT_EQ(files[1].text, "#include \"widget.h\"\n\n");
}

TEST(NewFile, ATypedExtensionIsKeptNotDoubled) {
    EXPECT_EQ(names(request(NewFileKind::SourcePair, "a.cpp")), (Names{"a.h", "a.cpp"}));
    EXPECT_EQ(names(request(NewFileKind::SourcePair, "a.hpp")), (Names{"a.hpp", "a.cpp"}));
    EXPECT_EQ(newFiles(request(NewFileKind::SourcePair, "a.hpp"))[1].text, "#include \"a.hpp\"\n\n");
    EXPECT_EQ(names(request(NewFileKind::SourcePair, "a.test")), (Names{"a.test.h", "a.test.cpp"}));
    EXPECT_EQ(names(request(NewFileKind::Header, "a.H")), Names{"a.H"});
    EXPECT_EQ(names(request(NewFileKind::Source, "a.cc")), Names{"a.cc"});
    EXPECT_EQ(names(request(NewFileKind::Json5, "a")), Names{"a.json5"});
    EXPECT_EQ(names(request(NewFileKind::Markdown, "a.md")), Names{"a.md"});
    EXPECT_EQ(names(request(NewFileKind::Plain, ".gitignore")), Names{".gitignore"});
}

TEST(NewFile, EachKindsText) {
    EXPECT_EQ(newFiles(request(NewFileKind::Header, "a"))[0].text, "#pragma once\n\n");
    EXPECT_EQ(newFiles(request(NewFileKind::Source, "a"))[0].text, "");
    EXPECT_EQ(newFiles(request(NewFileKind::Json5, "a"))[0].text, "{\n}\n");
    EXPECT_EQ(newFiles(request(NewFileKind::Markdown, "a.md"))[0].text, "# a\n");
    EXPECT_EQ(newFiles(request(NewFileKind::Plain, "a.txt"))[0].text, "");
    const std::string design = newFiles(request(NewFileKind::Newui, "2 my dialog"))[0].text;
    json5::document doc;
    EXPECT_FALSE(json5::from_string(design, doc)) << design;
    EXPECT_NE(design.find("title: \"2 my dialog\""), std::string::npos) << design;
    EXPECT_NE(design.find("name: \"_2_my_dialog\""), std::string::npos) << design;
}

TEST(NewFile, OnlySourcesGoInATarget) {
    EXPECT_EQ(sourceOf(request(NewFileKind::SourcePair, "a")).filename(), "a.cpp");
    EXPECT_EQ(sourceOf(request(NewFileKind::Source, "a")).filename(), "a.cpp");
    EXPECT_TRUE(sourceOf(request(NewFileKind::Header, "a")).empty());
    EXPECT_TRUE(sourceOf(request(NewFileKind::Newui, "a")).empty());
}

TEST(NewFile, NamesWindowsRefuses) {
    for (const char* good : {"a", "a.b", ".clang-format", "console", "com10", "my file"}) {
        EXPECT_EQ(checkFileName(good), "") << good;
    }
    for (const char* bad : {"", "a/b", "..\\a", "a:b", "a*", "a.", "a ", " a", "..", "con", "NUL.txt", "com1", "a\nb"}) {
        EXPECT_NE(checkFileName(bad), "") << bad;
    }
}

TEST(NewFile, ChecksTheFolderAndWhatIsThere) {
    Folder folder;
    folder.write("there.h", "x");
    EXPECT_EQ(checkNewFile(request(NewFileKind::SourcePair, "fresh", folder.path), {}), "");
    EXPECT_NE(checkNewFile(request(NewFileKind::SourcePair, "there", folder.path), {}).find("there.h"), std::string::npos) << "half a pair is enough";
    EXPECT_EQ(checkNewFile(request(NewFileKind::Source, "there", folder.path), {}), "");
    EXPECT_NE(checkNewFile(request(NewFileKind::Source, "a", folder.path / "missing"), {}).find("No such folder"), std::string::npos);
    EXPECT_NE(checkNewFile(request(NewFileKind::Source, "a", "src"), {}).find("full path"), std::string::npos);
    EXPECT_NE(checkNewFile(request(NewFileKind::Source, "a", "\\\\server\\share"), {}).find("not on this computer"), std::string::npos);
}

TEST(NewFile, WritesAllOrNothingAndNeverOverwrites) {
    Folder folder;
    std::string error;
    ASSERT_TRUE(writeNewFiles(newFiles(request(NewFileKind::SourcePair, "a", folder.path)), error)) << error;
    EXPECT_EQ(folder.read("a.h"), "#pragma once\n\n");
    EXPECT_EQ(folder.read("a.cpp"), "#include \"a.h\"\n\n");

    folder.write("b.cpp", "mine");
    EXPECT_FALSE(writeNewFiles(newFiles(request(NewFileKind::SourcePair, "b", folder.path)), error));
    EXPECT_NE(error.find("already there"), std::string::npos) << error;
    EXPECT_EQ(folder.read("b.cpp"), "mine");
    EXPECT_FALSE(fs::exists(folder.path / "b.h")) << "the half already written is taken back";
}

TEST(NewFileTarget, TheOneWithMostFilesInTheFolder) {
    const TargetChoice choice = targetsFor(project(), "c:\\p\\SRC");
    EXPECT_EQ(choice.targets, (Names{"many", "few", "app"}));
    ASSERT_TRUE(choice.suggested);
    EXPECT_EQ(*choice.suggested, 0u);
}

TEST(NewFileTarget, OneFromAFolderAboveIsFirstButNotSuggested) {
    const TargetChoice choice = targetsFor(project(), "C:/p/src/deep/er/");
    EXPECT_EQ(choice.targets, (Names{"many", "few", "app"}));
    EXPECT_FALSE(choice.suggested);
}

TEST(NewFileTarget, NoFilesNear) {
    const TargetChoice choice = targetsFor(project(), "D:/elsewhere");
    EXPECT_EQ(choice.targets, (Names{"app", "few", "many"}));
    EXPECT_FALSE(choice.suggested);
    EXPECT_TRUE(targetsFor(cmakemodel::Model(), "C:/p").targets.empty());
}

TEST(NewFileTarget, OnlyTargetsThatCompileThisProjectsFiles) {
    using cmakemodel::TargetType;
    cmakemodel::Model m = project();
    m.targets.push_back(target("stamp", TargetType::Utility, {"src/a.txt", "src/b.txt", "src/c.txt"}));
    m.targets.push_back(target("headers", TargetType::InterfaceLibrary, {"src/a.h", "src/b.h", "src/c.h"}));
    m.targets.push_back(target("fetched", TargetType::StaticLibrary, {"src/x.cpp", "src/y.cpp", "src/z.cpp"}));
    m.targets.back().defined.file = "C:/p/out/debug/_deps/fetched-src/CMakeLists.txt";
    // Files that come through an object library, or are generated, don't count.
    m.targets[1].sources.resize(5, m.targets[1].sources[0]);
    m.targets[1].sources[1].via = m.targets[1].sources[2].via = "objects";
    m.targets[1].sources[3].generated = m.targets[1].sources[4].generated = true;
    EXPECT_EQ(targetsFor(m, "C:/p/src").targets, (Names{"many", "few", "app"}));
}
