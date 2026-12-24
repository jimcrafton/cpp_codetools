// What one allowed script reaches (ide/scripting/ScriptScope): the files it can import, and its handlers when a folder closes.

#include "scripting/ScriptScope.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

class ScriptScope : public testing::Test {
protected:
    ScriptScope() : root_(fs::temp_directory_path() / ("scriptscope_" + std::to_string(::GetCurrentProcessId()))) {
        fs::remove_all(root_);
        fs::create_directories(root_);
    }
    ~ScriptScope() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    void write(const fs::path& path, const std::string& text) const {
        fs::create_directories((root_ / path).parent_path());
        std::ofstream(root_ / path, std::ios::binary) << text;
    }
    std::vector<std::string> names(const std::vector<scripting::ScriptFile>& files) const {
        std::vector<std::string> result;
        for (const scripting::ScriptFile& file : files) {
            result.push_back(fs::u8path(file.path).lexically_relative(root_).generic_u8string());
        }
        return result;
    }
    fs::path root_;
};

} // namespace

TEST_F(ScriptScope, TheOtherPythonFilesOfTheScriptsFolderAreWhatItCanImport) {
    write("s/run.py", "import _util\n");
    write("s/_util.py", "x = 1\r\n");
    write("s/B.PY", "");
    write("s/pkg/deep/mod.py", "y = 2\n");
    write("s/pkg/__init__.py", "");
    write("s/notes.txt", "");
    write("s/.venv/lib.py", "");
    write("above.py", "");
    const std::vector<scripting::ScriptFile> files = codetools::scriptModules((root_ / "s" / "RUN.py").u8string());
    EXPECT_EQ(names(files), (std::vector<std::string>{"s/B.PY", "s/_util.py", "s/pkg/__init__.py", "s/pkg/deep/mod.py"}));
    ASSERT_EQ(files.size(), 4u);
    EXPECT_EQ(files[1].text, "x = 1\r\n");
}

TEST_F(ScriptScope, FilesBeyondTheLimitsAreLeftOutTheNearestKept) {
    write("s/run.py", "");
    write("s/near.py", "");
    write("s/big.py", std::string(static_cast<std::size_t>(codetools::kMaxScriptModuleBytes) + 1, '#'));
    for (std::size_t i = 0; i < codetools::kMaxScriptModules; ++i) {
        write("s/a/m" + std::to_string(i) + ".py", "");
    }
    const std::vector<std::string> found = names(codetools::scriptModules((root_ / "s" / "run.py").u8string()));
    ASSERT_EQ(found.size(), codetools::kMaxScriptModules);
    EXPECT_EQ(found[0], "s/near.py");
    EXPECT_EQ(found[1], "s/a/m0.py");
}

TEST_F(ScriptScope, AFileChangedOrDeletedSinceIsNoticed) {
    write("s/run.py", "");
    write("s/_util.py", "x = 1\n");
    const std::vector<scripting::ScriptFile> files = codetools::scriptModules((root_ / "s" / "run.py").u8string());
    ASSERT_EQ(files.size(), 1u);
    EXPECT_TRUE(codetools::sameOnDisk(files[0]));
    write("s/_util.py", "x = 2\n");
    EXPECT_FALSE(codetools::sameOnDisk(files[0]));
    fs::remove(root_ / "s" / "_util.py");
    EXPECT_FALSE(codetools::sameOnDisk(files[0]));
}

TEST_F(ScriptScope, HandlersOfScriptFilesLeaveWithTheFolder) {
    const std::string scripts = "C:\\proj\\.codetools\\scripts";
    const auto leaves = [&scripts](const char* event, const char* file, bool fromMcp = false) {
        scripting::ScriptHandler handler;
        handler.event = event;
        handler.file = file;
        handler.fromMcp = fromMcp;
        return codetools::leavesWithFolder(handler, scripts);
    };
    EXPECT_TRUE(leaves("file_saved", "C:\\proj\\.codetools\\scripts\\watch.py"));
    EXPECT_TRUE(leaves("folder_opened", "c:\\Proj\\.codetools\\scripts\\sub\\watch.py"));
    EXPECT_TRUE(leaves("file_saved", "C:\\tools\\watch.py"));
    EXPECT_FALSE(leaves("folder_opened", "C:\\tools\\watch.py"));
    EXPECT_FALSE(leaves("folder_opened", "C:\\proj\\.codetools\\scripts2\\watch.py"));
    EXPECT_FALSE(leaves("file_saved", "")) << "the console's";
    EXPECT_FALSE(leaves("file_saved", "C:\\proj\\.codetools\\scripts\\watch.py", true)) << "goes with its run";
}
