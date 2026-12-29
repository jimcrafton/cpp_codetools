// clang never reads a file on another computer (cpptools/localfiles.h, docs/ide-mcp-security.md 7).
#include "cpptools/compileflags.h"
#include "cpptools/localfiles.h"
#include "cpptools/parser.h"
#include "cpptools/projectindex.h"

#include <paths/paths.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using cpptools::LocalFiles;

namespace {

bool has(const std::vector<std::string>& args, const std::string& part) {
    return std::any_of(args.begin(), args.end(), [&](const std::string& arg) { return arg.find(part) != std::string::npos; });
}

class LocalFilesTest : public ::testing::Test {
protected:
    void SetUp() override {
        folder_ = fs::canonical(fs::temp_directory_path()) / ("cpptools_localfiles_" + std::to_string(::GetCurrentProcessId()));
        fs::create_directories(folder_ / "project" / "lib");
        fs::create_directories(folder_ / "away");
        write("away/far.h", "struct Far { int x; };\n");
        write("project/lib/near.h", "struct Near { int x; };\n");
        main_ = (folder_ / "project" / "main.cpp").generic_u8string();
        // This computer by its network name: the same files, by a path that says "another computer".
        const std::string local = (folder_ / "away").generic_u8string();
        share_ = "//localhost/" + local.substr(0, 1) + "$" + local.substr(2);
    }
    void TearDown() override {
        LocalFiles::instance().setRoots({});
        ::RemoveDirectoryW((folder_ / "project" / "link").c_str());
        std::error_code ignored;
        fs::remove_all(folder_, ignored);
    }
    void write(const std::string& name, const std::string& text) const { std::ofstream(folder_ / name, std::ios::binary) << text; }
    bool shareAnswers() const {
        std::error_code ignored;
        return fs::exists(fs::u8path(share_ + "/far.h"), ignored);
    }
    // Whether a parse of `text` sees struct Far.
    bool seesFar(const std::string& text, std::vector<std::string> flags = {}) {
        std::vector<std::string> args = cpptools::defaultCompileArgs();
        args.insert(args.end(), flags.begin(), flags.end());
        cpptools::Session session;
        const std::string all = text + "Far far;\n";
        session.update(main_, all, args);
        return session.describeAt(all.rfind("Far far")).find("Far") != std::string::npos;
    }

    fs::path folder_;
    std::string main_;
    std::string share_;
};

} // namespace

TEST_F(LocalFilesTest, FlagsThatLeadAwayAreDropped) {
    const std::vector<std::string> args{ "--driver-mode=cl", "-IC:/inc", "/I//server/a", "-I", "\\\\server\\b", "-isystem", "//server/c", "-imsvc//server/d",
        "/FI//server/e.h", "--sysroot=//server/f", "-fmodule-map-file=//server/g", "-ivfsoverlay", "C:/mine.yaml", "-DURL=\"//server/kept\"", "-D", "P=//server/kept2",
        "-Irelative", "-std=c++17", "-IC:/two//slashes", "/TP" };
    const std::vector<std::string> out = LocalFiles::instance().guard(main_, args);
    const std::vector<std::string> expected{ "--driver-mode=cl", "-IC:/inc", "-DURL=\"//server/kept\"", "-D", "P=//server/kept2", "-Irelative", "-std=c++17",
        "-IC:/two//slashes", "/TP", "-Xclang", "-ivfsoverlay", "-Xclang" };
    ASSERT_EQ(out.size(), expected.size() + 1);
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), out.begin())) << ::testing::PrintToString(out);
}

TEST_F(LocalFilesTest, AnIncludeOnAnotherComputerIsNotRead) {
    if (!shareAnswers()) {
        GTEST_SKIP() << "no " << share_;
    }
    ASSERT_TRUE(seesFar("#include \"" + (folder_ / "away" / "far.h").generic_u8string() + "\"\n"));
    const std::string name = "\"" + share_ + "/far.h\"";
    EXPECT_FALSE(seesFar("#include " + name + "\n"));
    EXPECT_FALSE(seesFar("#define WHERE " + name + "\n#include WHERE\n"));
    EXPECT_FALSE(seesFar("#include \"//?/UNC" + share_.substr(1) + "/far.h\"\n"));
    EXPECT_FALSE(seesFar("#if __has_include(" + name + ")\nstruct Far {};\n#endif\n"));
    EXPECT_FALSE(seesFar("#include <far.h>\n", { "-I" + share_ }));
    EXPECT_FALSE(seesFar("", { "-include", share_ + "/far.h" }));
    write("project/lib/evil.h", "#include " + name + "\n");
    EXPECT_FALSE(seesFar("#include \"lib/evil.h\"\n")) << "nor by a header";

    // The same through the C++ driver's cl mode, which is what an MSVC project's flags use.
    cpptools::Session session;
    const std::string text = "#include \"lib/near.h\"\n#include " + name + "\nNear near;\nFar far;\n";
    session.update(main_, text, { "--driver-mode=cl", "/std:c++17", "/TP" });
    EXPECT_NE(session.describeAt(text.find("Near near")).find("Near"), std::string::npos);
    EXPECT_EQ(session.describeAt(text.find("Far far")).find("struct Far"), std::string::npos);

    // Go to Definition on the #include has nowhere to go; on the local one it does.
    cpptools::SymbolLocation found;
    EXPECT_FALSE(session.definitionAt(text.find("far.h"), found)) << found.path;
    EXPECT_TRUE(session.definitionAt(text.find("near.h"), found));

    cpptools::ProjectIndex index;
    index.setFlagsProvider([](const std::string&) { return cpptools::defaultCompileArgs(); });
    write("project/main.cpp", text);
    ASSERT_TRUE(index.updateFile(main_));
    for (const std::string& file : index.files()) {
        EXPECT_EQ(file.find("far.h"), std::string::npos) << file;
    }
}

TEST_F(LocalFilesTest, AFileOnAnotherComputerReadsItsOwnShare) {
    if (!shareAnswers()) {
        GTEST_SKIP() << "no " << share_;
    }
    cpptools::Session session;
    const std::string text = "#include \"far.h\"\nFar far;\n";
    session.update(share_ + "/main.cpp", text);
    EXPECT_NE(session.describeAt(text.find("Far far")).find("Far"), std::string::npos);
}

// A link paths::CheckedPath can't call local, but that Windows does follow: by the volume's name.
TEST_F(LocalFilesTest, ALinkInTheFolderThatLeadsAwayIsNotFollowed) {
    wchar_t volume[64] = {};
    const std::wstring drive = folder_.root_path().wstring();
    ASSERT_TRUE(::GetVolumeNameForVolumeMountPointW(drive.c_str(), volume, 64));
    const std::wstring link = (folder_ / "project" / "link").wstring();
    const std::wstring target = volume + (folder_ / "away").relative_path().wstring();
    const std::wstring command = L"mklink /J \"" + link + L"\" \"" + target + L"\" >nul 2>nul";
    if (_wsystem(command.c_str()) != 0) {
        GTEST_SKIP() << "no junction by a volume's name";
    }
    ASSERT_FALSE(paths::CheckedPath::check(link).isLocal());
    const std::string text = "#include \"link/far.h\"\n";
    if (!seesFar(text)) {
        GTEST_SKIP() << "Windows doesn't follow it";
    }
    LocalFiles::instance().setRoots({ (folder_ / "project").generic_u8string() });
    EXPECT_FALSE(seesFar(text));
    EXPECT_FALSE(seesFar("#include \"lib/../LINK/far.h\"\n"));
    EXPECT_FALSE(seesFar("#include <far.h>\n", { "-I" + (folder_ / "project" / "link").generic_u8string() }));
}
