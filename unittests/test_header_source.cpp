// Switch Header/Source (counterpartsOf): by name, by what declares and defines, and when it has to ask.

#include "../extension/NativeEditControls/HeaderSource.h"

#include <cpptools/projectindex.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using CodeToolsVsix::Counterparts;
using CodeToolsVsix::counterpartsOf;

namespace {

namespace fs = std::filesystem;

class HeaderSource : public testing::Test {
protected:
    HeaderSource() : root_(fs::canonical(fs::temp_directory_path()) / ("codetools_pairs_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
        fs::create_directories(root_);
        index_.setRoots({ root_.string() });
        index_.setFlagsProvider([this](const std::string&) { return std::vector<std::string>{ "-xc++", "-std=c++17", "-I" + root_.string() }; });
    }
    ~HeaderSource() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    void write(const std::string& name, const std::string& text) {
        fs::create_directories((root_ / name).parent_path());
        std::ofstream(root_ / name, std::ios::binary) << text;
        files_.push_back((root_ / name).string());
    }
    // The names found, "?" after them when it has to ask.
    std::string of(const std::string& name, bool indexed = true) {
        if (indexed) {
            index_.indexFiles(files_, {}, 2);
        }
        const auto snapshot = index_.snapshot();
        const Counterparts found = counterpartsOf((root_ / name).string(), files_, indexed ? snapshot.get() : nullptr);
        std::string said;
        for (const std::string& file : found.files) {
            said += (said.empty() ? "" : " ") + fs::path(file).lexically_relative(root_).generic_string();
        }
        return said + (found.certain || found.files.empty() ? "" : "?");
    }

    fs::path root_;
    std::vector<std::string> files_;
    cpptools::ProjectIndex index_;
};

}  // namespace

TEST_F(HeaderSource, TheSameNameNeedsNoIndex) {
    write("shape.hpp", "int area();\n");
    write("shape.cpp", "#include \"shape.hpp\"\nint area() { return 1; }\n");
    EXPECT_EQ(of("shape.cpp", false), "shape.hpp");
    EXPECT_EQ(of("shape.hpp", false), "shape.cpp");
    EXPECT_EQ(of("shape.cpp"), "shape.hpp");
    EXPECT_EQ(of("shape.hpp"), "shape.cpp");
}

TEST_F(HeaderSource, OtherNamesArePairedByWhatTheyDeclareAndDefine) {
    write("api.h", "class Api { public: void one(); void two(); void three(); };\n");
    write("implementation.cpp", "#include \"api.h\"\nvoid Api::one() {}\nvoid Api::two() {}\n");
    write("rest.cpp", "#include \"api.h\"\nvoid Api::three() {}\n");
    EXPECT_EQ(of("api.h"), "implementation.cpp") << "most of them";
    EXPECT_EQ(of("implementation.cpp"), "api.h");
    EXPECT_EQ(of("rest.cpp"), "api.h");
}

TEST_F(HeaderSource, AHeaderDefinedInTwoHalvesAsks) {
    write("api.h", "void one();\nvoid two();\n");
    write("a.cpp", "#include \"api.h\"\nvoid one() {}\n");
    write("b.cpp", "#include \"api.h\"\nvoid two() {}\n");
    EXPECT_EQ(of("api.h"), "a.cpp b.cpp?");
}

TEST_F(HeaderSource, OfHeadersWithItsNameTheOneItIncludesIsIt) {
    write("include/x/shape.h", "int area();\n");
    write("old/shape.h", "int area();\n");
    write("src/shape.cpp", "#include \"include/x/shape.h\"\nint area() { return 1; }\n");
    EXPECT_EQ(of("src/shape.cpp"), "include/x/shape.h");
    EXPECT_EQ(of("src/shape.cpp", false), "include/x/shape.h old/shape.h?") << "without an index it can't tell";
}

TEST_F(HeaderSource, AFileWithNoOtherHalfHasNone) {
    write("main.cpp", "int main() { return 0; }\n");
    write("notes.txt", "x\n");
    EXPECT_EQ(of("main.cpp"), "");
    EXPECT_EQ(of("notes.txt"), "");
}
