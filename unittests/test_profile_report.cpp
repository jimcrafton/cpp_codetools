// What profile_list and profile_report say of a profile: made-up profiles over real source files.
#include <profile/ProfileReport.h>

#include <git/changes.h>
#include <mcp/json.h>

#include <gtest/gtest.h>
#include <windows.h>

#include <bcrypt.h>

#include "tempfolder.h"

#include <atomic>
#include <memory>
#include <optional>
#include <string>

using namespace codetools;
using profile::Profile;

namespace {

constexpr std::uint32_t kNone = Profile::kNone;

profile::Checksum checksumOf(std::string text) {
    profile::Checksum checksum;
    checksum.kind = profile::Checksum::Kind::Sha256;
    checksum.bytes.resize(32);
    EXPECT_EQ(::BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(text.data()), static_cast<ULONG>(text.size()), checksum.bytes.data(), 32), 0);
    return checksum;
}

const char* const kWork = "int find(const int* all, int n, int what) {\n"   // 1
                          "    for (int i = 0; i < n; ++i) {\n"             // 2
                          "        if (all[i] == what) {\n"                 // 3
                          "            return i;\n"                         // 4
                          "        }\n"                                     // 5
                          "    }\n"                                         // 6
                          "    return -1;\n"                                // 7
                          "}\n"                                             // 8
                          "template <typename T> T twice(T a) {\n"          // 9
                          "    return a + a;\n"                             // 10
                          "}\n"                                             // 11
                          "int main() {\n"                                  // 12
                          "    while (find(0, 0, 1) < 0) {\n"               // 13
                          "        twice(1);\n"                             // 14
                          "    }\n"                                         // 15
                          "}\n";                                            // 16

// main calls find (700 samples, 600 of them on line 3), twice<int> (150) and twice<double> (50); 100 in a file that is elsewhere.
class ProfileReportTest : public ::testing::Test {
protected:
    void SetUp() override {
        folder_.write("work.cpp", kWork);
        made_.about.program = "app.exe";
        made_.about.preset = "release";
        made_.sampleNs = 1000000;
        made_.modules = {"app.exe", "ntdll.dll"};
        made_.files = {{work(), checksumOf(kWork)}, {"C:\\elsewhere\\secret.cpp", checksumOf("x")}};
        made_.functions = {{0, "main", {}}, {0, "n::find", {"n::seek"}}, {0, "twice<int>", {}}, {0, "twice<double>", {}}, {0, "secret", {}}, {1, "", {}}};
        made_.frames = {{0, 0, 13, false}, {1, 0, 3, false}, {1, 0, 2, false}, {0, 0, 14, false}, {2, 0, 10, true}, {3, 0, 10, true}, {4, 1, 7, false}, {5, kNone, 0, false}};
        made_.nodes = {{kNone, 0}, {0, 1}, {0, 2}, {kNone, 3}, {3, 4}, {3, 5}, {0, 6}, {6, 7}};
        add(1, 600);
        add(2, 100);
        add(4, 150);
        add(5, 50);
        add(6, 60);
        add(7, 40);   // in the system, for secret
    }
    std::string work() const { return (folder_.path() / "work.cpp").u8string(); }
    void add(std::uint32_t node, std::size_t times) {
        for (std::size_t i = 0; i < times; ++i) {
            made_.samples.push_back({made_.samples.size() * 1000000, 1, node});
        }
    }
    std::string ask(const ProfileQuestion& question = {}) {
        ReportedProfile reported("one", std::make_shared<const Profile>(made_), {});
        return profileReport(reported, question, [this](const std::string& path) -> SourceText {
            asked_ += path + "\n";
            if (path != work()) {
                return {std::nullopt, "outside the open folder"};
            }
            std::wstring text;
            EXPECT_TRUE(git::textOf(now_, text));
            return {text, {}};
        });
    }
    std::string of(const std::string& function) {
        ProfileQuestion question;
        question.function = function;
        return ask(question);
    }

    TempFolder folder_{"report"};
    Profile made_;
    std::string now_ = kWork;   // in the editor
    std::string asked_;
};

// The member `key` of the answer as text.
std::string part(const std::string& answer, const char* key) {
    mcp::JsonReply reply;
    json5::from_string(answer, reply.doc());
    return mcp::valueText(mcp::jget(reply.doc(), key));
}

std::string names(const std::string& answer, const char* list, const char* key = "name") {
    mcp::JsonReply reply;
    json5::from_string(answer, reply.doc());
    std::string all;
    const json5::value found = mcp::jget(reply.doc(), list);
    if (!found.is_array()) {
        return "none";
    }
    for (const json5::value& one : json5::array_view(found)) {
        const json5::value value = mcp::jget(one, key);
        all += (all.empty() ? "" : ", ") + (value.is_string() ? std::string(value.get_c_str()) : mcp::valueText(value));
    }
    return all;
}

}  // namespace

TEST_F(ProfileReportTest, TheHotLoopIsNamedWhereItIsNow) {
    now_ = "// one\n// two\n" + now_;   // typed, not saved
    const std::string answer = ask();
    EXPECT_EQ(part(answer, "ok"), "true") << answer;
    EXPECT_EQ(part(answer, "samples"), "1000");
    EXPECT_EQ(names(answer, "functions"), "n::find, twice<...>, secret, main") << answer;
    EXPECT_EQ(names(answer, "functions", "self"), "70, 20, 10, 0");
    EXPECT_EQ(names(answer, "functions", "total"), "70, 20, 10, 100");
    EXPECT_EQ(names(answer, "functions", "line"), "5, 12, null, 15");
    EXPECT_EQ(names(answer, "functions", "compiledLine"), "null, null, 7, null");
    EXPECT_EQ(names(answer, "loops", "line"), "4, 15") << answer;
    EXPECT_EQ(names(answer, "loops", "self"), "70, 0");
    EXPECT_EQ(names(answer, "loops", "total"), "70, 100");
    EXPECT_EQ(names(answer, "loops", "function"), "n::find, main");
    EXPECT_EQ(names(answer, "loops", "text"), "for (int i = 0; i < n; ++i) {, while (find(0, 0, 1) < 0) {");
    EXPECT_NE(part(answer, "notes").find("secret.cpp: outside the open folder"), std::string::npos) << answer;
}

TEST_F(ProfileReportTest, AFunctionWithItsCallersLinesAndLoops) {
    const std::string answer = of("n::find");
    EXPECT_EQ(part(answer, "function"), "\"n::find\"") << answer;
    EXPECT_EQ(part(answer, "self"), "70");
    EXPECT_EQ(part(answer, "sameCodeAs"), "[\"n::seek\"]");
    EXPECT_EQ(names(answer, "callers"), "main");
    EXPECT_EQ(names(answer, "calls"), "");
    EXPECT_EQ(names(answer, "lines", "line"), "3, 2");
    EXPECT_EQ(names(answer, "lines", "self"), "60, 10");
    EXPECT_EQ(names(answer, "lines", "text"), "if (all[i] == what) {, for (int i = 0; i < n; ++i) {");
    EXPECT_EQ(names(answer, "loops", "line"), "2");
    EXPECT_EQ(names(of("main"), "calls"), "n::find, twice<int>, secret, twice<double>");

    const std::string both = of("twice");
    EXPECT_EQ(part(both, "function"), "\"twice<...>\"") << both;
    EXPECT_EQ(part(both, "instances"), "2");
    EXPECT_EQ(part(both, "total"), "20");
    EXPECT_EQ(names(both, "callers", "total"), "20");
    EXPECT_EQ(names(both, "lines", "self"), "20") << "one line for both";
    EXPECT_EQ(part(of("twice<int>"), "total"), "15");
    EXPECT_EQ(part(of("twice<...>"), "total"), "20");
}

TEST_F(ProfileReportTest, AFunctionIsFoundByTheEndOrAPartOfItsName) {
    EXPECT_EQ(part(of("FIND"), "function"), "\"n::find\"");
    EXPECT_EQ(part(of("n::seek"), "function"), "\"n::find\"") << "the linker made them one";
    EXPECT_EQ(part(of("ecre"), "function"), "\"secret\"");
    EXPECT_NE(part(of("nothing"), "error").find("no function called nothing"), std::string::npos);
    EXPECT_NE(part(of("i"), "error").find("functions fit i, give the whole name: main, n::find, twice<...>"), std::string::npos) << of("i");
}

TEST_F(ProfileReportTest, ChangedLinesAndFilesSaySoAndOnlyAllowedOnesAreRead) {
    now_.replace(now_.find("== what"), 7, "!= what");
    const std::string changed = of("n::find");
    EXPECT_EQ(names(changed, "lines", "compiledLine"), "3, null") << changed;
    EXPECT_EQ(names(changed, "lines", "lineNow"), "changed since the recording, null");
    EXPECT_EQ(names(changed, "loops", "self"), "10") << "without the changed line";

    made_.files[0].checksum = checksumOf("another text");
    const std::string gone = of("n::find");
    EXPECT_EQ(names(gone, "lines", "compiledLine"), "3, 2") << gone;
    EXPECT_EQ(names(gone, "loops"), "");
    EXPECT_EQ(gone.find("return -1"), std::string::npos);

    // Its text can't be had, and is not looked for on disk either.
    folder_.write("secret.cpp", "x");
    made_.files[1].path = (folder_.path() / "secret.cpp").u8string();
    const std::string outside = of("secret");
    EXPECT_EQ(names(outside, "lines", "lineNow"), "not known: outside the open folder") << outside;
}

TEST_F(ProfileReportTest, APartOfTheTimeSystemCodeAndRows) {
    ProfileQuestion question;
    question.fromSeconds = 0.7;
    EXPECT_EQ(part(ask(question), "samples"), "300");
    EXPECT_EQ(names(ask(question), "functions"), "twice<...>, secret, main");
    question.toSeconds = 0.8;
    EXPECT_EQ(part(ask(question), "samples"), "100");
    EXPECT_NE(part(ask(question), "notes").find("only 100 samples"), std::string::npos);
    question.fromSeconds = 5;
    EXPECT_NE(part(ask(question), "error").find("0.999 seconds long"), std::string::npos) << ask(question);

    ProfileQuestion some;
    some.rows = 2;
    EXPECT_EQ(names(ask(some), "functions"), "n::find, twice<...>");
    EXPECT_EQ(part(ask(some), "functionsLeftOut"), "2");
    some.rows = 100000;
    some.system = true;
    EXPECT_EQ(names(ask(some), "functions"), "n::find, twice<...>, secret, (no name) in ntdll.dll, main");
}

TEST_F(ProfileReportTest, AnEmptyProfileACancelledQuestionAndTheList) {
    std::atomic<bool> cancelled{true};
    ReportedProfile reported("one", std::make_shared<const Profile>(made_), {});
    EXPECT_NE(part(profileReport(reported, {}, {}, &cancelled), "error").find("given up"), std::string::npos);

    made_.about.note = "this build isn't optimized";
    ProfileSummary damaged;
    damaged.name = "two";
    damaged.error = "not a profile";
    const std::string list = profileListText({summaryOf("one", made_), damaged});
    EXPECT_EQ(names(list, "profiles"), "one, two");
    EXPECT_EQ(names(list, "profiles", "samples"), "1000, null");
    EXPECT_EQ(names(list, "profiles", "note"), "this build isn't optimized, null");
    EXPECT_EQ(names(list, "profiles", "error"), "null, not a profile");

    EXPECT_EQ(part(list, "recording"), "null");
    scripting::ProfileRecording recording;
    recording.state = "failed";
    recording.program = "app.exe";
    recording.error = "no";
    EXPECT_EQ(part(profileListText({}, recording), "recording"), "{\"state\":\"failed\",\"program\":\"app.exe\",\"error\":\"no\"}");

    made_.samples.clear();
    const std::string empty = ask();
    EXPECT_EQ(part(empty, "ok"), "true") << empty;
    EXPECT_EQ(part(empty, "samples"), "0");
}
