// A file libclang crashed on is left alone until its text or flags change (cpptools/quarantine.h).
#include "cpptools/completionsession.h"
#include "cpptools/parser.h"
#include "cpptools/projectindex.h"
#include "cpptools/quarantine.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using cpptools::Quarantine;

namespace {

const std::string kCode = "struct Item { int price; };\nint use(Item item) { return item.price; }\n";
// clang's own way to crash on purpose, in its parser. Not "__debug crash": that one leaves an llvm::Timer of the crashed
// stack in a global list, and the next one writes into it, which now and then ends the process (a stack cookie).
const std::string kCrash = "#pragma clang __debug parser_crash\n" + kCode;

class QuarantineTest : public ::testing::Test {
protected:
    void SetUp() override {
        folder_ = fs::temp_directory_path() / ("cpptools_quarantine_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(folder_);
        a_ = file("a.cpp", kCode);
        b_ = file("b.cpp", kCode);
    }
    void TearDown() override {
        Quarantine::instance().setTestFault({});
        Quarantine::instance().release(a_);
        Quarantine::instance().release(b_);
        std::error_code ignored;
        fs::remove_all(folder_, ignored);
    }
    std::string file(const std::string& name, const std::string& text) const {
        const fs::path path = folder_ / name;
        std::ofstream(path, std::ios::binary) << text;
        return path.generic_u8string();
    }
    // `wanted` crashes on a.cpp's text; every call that would reach libclang is counted.
    void crashIn(const std::string& wanted) {
        Quarantine::instance().setTestFault([this, wanted](const std::string& call, const std::string& path, const std::string&) {
            calls_.push_back(call);
            return path == a_ && call == wanted;
        });
    }

    fs::path folder_;
    std::string a_;
    std::string b_;
    std::vector<std::string> calls_;
};

} // namespace

TEST_F(QuarantineTest, ACrashedTextIsNotParsedAgainByAnyone) {
    crashIn("parse");
    cpptools::Session session;
    EXPECT_TRUE(session.update(a_, kCode).stopped);
    EXPECT_TRUE(Quarantine::instance().isStopped(a_));
    EXPECT_EQ(session.describeAt(kCode.find("price")), "");
    calls_.clear();
    EXPECT_TRUE(session.update(a_, kCode).stopped);
    cpptools::CompletionSession completion;
    EXPECT_FALSE(completion.refresh(a_, kCode));
    cpptools::ProjectIndex index;
    index.setFlagsProvider([](const std::string&) { return cpptools::defaultCompileArgs(); });
    EXPECT_FALSE(index.updateFile(a_, &kCode));
    EXPECT_FALSE(index.updateFile(a_)) << "the same text on disk";
    const std::vector<cpptools::Diagnostic> checked = cpptools::Parser().diagnose(a_, {});
    ASSERT_EQ(checked.size(), 1u) << "no errors would say it is fine";
    EXPECT_EQ(checked[0].severity, cpptools::Severity::Fatal);
    EXPECT_TRUE(calls_.empty()) << calls_.front();

    EXPECT_FALSE(session.update(b_, kCode).stopped) << "another file with the same text";
    EXPECT_FALSE(Quarantine::instance().isStopped(b_));
}

TEST_F(QuarantineTest, NewTextFlagsOrTryAgainLiftIt) {
    crashIn("parse");
    cpptools::Session session;
    ASSERT_TRUE(session.update(a_, kCode).stopped);
    Quarantine::instance().setTestFault({});
    EXPECT_FALSE(session.update(a_, kCode + "int more;\n").stopped);
    EXPECT_FALSE(Quarantine::instance().isStopped(a_));
    EXPECT_TRUE(session.update(a_, kCode).stopped) << "back to the text that crashed (undo)";
    EXPECT_TRUE(Quarantine::instance().isStopped(a_));
    std::vector<std::string> flags = cpptools::defaultCompileArgs();
    flags.push_back("-DOTHER");
    EXPECT_FALSE(session.update(a_, kCode, flags).stopped);
    EXPECT_TRUE(session.update(a_, kCode).stopped);

    const std::uint64_t revision = Quarantine::instance().revision();
    Quarantine::instance().release(a_);
    EXPECT_NE(Quarantine::instance().revision(), revision);
    EXPECT_FALSE(session.update(a_, kCode).stopped);
    EXPECT_NE(session.describeAt(kCode.find("price")), "");
}

TEST_F(QuarantineTest, ReparseCompletionAndIndexCrashesCountToo) {
    for (const std::string call : { "reparse", "completion reparse", "completion", "index" }) {
        Quarantine::instance().release(a_);
        Quarantine::instance().setTestFault({});
        cpptools::Session session;
        cpptools::CompletionSession completion;
        cpptools::ProjectIndex index;
        ASSERT_FALSE(session.update(a_, kCode).stopped);
        if (call != "completion reparse") {
            ASSERT_TRUE(completion.refresh(a_, kCode));
        }
        crashIn(call);
        if (call == "reparse") {
            EXPECT_TRUE(session.update(a_, kCode).stopped);
        }
        else if (call == "completion reparse") {
            EXPECT_FALSE(completion.refresh(a_, kCode));
        }
        else if (call == "completion") {
            EXPECT_TRUE(completion.completeAt(kCode, kCode.find("item.price") + 5).empty());
            EXPECT_FALSE(completion.isFor(a_, cpptools::defaultCompileArgs())) << "the unit is gone";
        }
        else {
            EXPECT_FALSE(index.updateFile(a_, &kCode));
        }
        EXPECT_TRUE(Quarantine::instance().isStopped(a_)) << call;
        if (call != "index") {
            EXPECT_TRUE(session.update(a_, kCode).stopped) << call;
        }
    }
}

// Not a pretended one: libclang recovers, and the process goes on.
TEST_F(QuarantineTest, ARealCrashIsContained) {
    cpptools::Session session;
    ASSERT_FALSE(session.update(a_, kCode).stopped);
    EXPECT_TRUE(session.update(a_, kCrash).stopped) << "in a reparse";
    cpptools::Session fresh;
    file("b.cpp", kCrash);
    EXPECT_TRUE(fresh.update(b_, kCrash).stopped) << "in a first parse";
    EXPECT_FALSE(session.update(a_, kCode).stopped);
    EXPECT_NE(session.describeAt(kCode.find("price")), "");
}
