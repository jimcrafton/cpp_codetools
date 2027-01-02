// A profile's numbers on the code as it is now: finding the text that was compiled, lines after edits, loops, and templates as one.
#include <profile/ProfileCode.h>
#include <profile/ProfileHeat.h>

#include <git/client.h>
#include <git/history.h>

#include <gtest/gtest.h>
#include <windows.h>

#include <bcrypt.h>

#include "tempfolder.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace codetools;
using profile::Profile;

namespace {

constexpr std::uint32_t kNone = Profile::kNone;
constexpr lex::cpp::Loop::Kind kFor = lex::cpp::Loop::Kind::For;

profile::Checksum checksumOf(std::string text) {
    profile::Checksum checksum;
    checksum.kind = profile::Checksum::Kind::Sha256;
    checksum.bytes.resize(32);
    EXPECT_EQ(::BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(text.data()), static_cast<ULONG>(text.size()), checksum.bytes.data(), 32), 0);
    return checksum;
}

// Frames given as {function, line} of file 0; stacks outermost first.
struct Made {
    Profile profile;
    std::uint32_t frame(std::uint32_t function, std::uint32_t line, bool inlined = false, std::uint32_t file = 0) {
        profile.frames.push_back({function, file, line, inlined});
        return static_cast<std::uint32_t>(profile.frames.size() - 1);
    }
    void stack(const std::vector<std::uint32_t>& frames, std::size_t times = 1) {
        std::uint32_t caller = kNone;
        for (const std::uint32_t frame : frames) {
            profile.nodes.push_back({caller, frame});
            caller = static_cast<std::uint32_t>(profile.nodes.size() - 1);
        }
        for (std::size_t i = 0; i < times; ++i) {
            profile.samples.push_back({profile.samples.size() * 100, 1, caller});
        }
    }
};

std::string textOf(const SourceCost& cost) {
    std::string text;
    for (const SourceCost::Line& line : cost.lines) {
        text += std::to_string(line.line) + ": " + std::to_string(line.samples.own) + "/" + std::to_string(line.samples.total) + "\n";
    }
    for (const SourceCost::Loop& loop : cost.loops) {
        text += "loop " + std::to_string(loop.extent.line) + ": " + std::to_string(loop.samples.own) + "/" + std::to_string(loop.samples.total) + "\n";
    }
    return text;
}

profile::CallTree treeOf(const Profile& profile) {
    profile::CallTree::Options options;
    options.inlined = true;
    return profile::CallTree(profile, options);
}

cpptools::IndexedSymbol symbol(const std::string& name, std::size_t first, std::size_t last, cpptools::SymbolKind kind = cpptools::SymbolKind::Function) {
    cpptools::IndexedSymbol made;
    made.usr = "usr:" + name;
    made.name = name.substr(name.rfind(':') + 1);
    made.qualifiedName = name;
    made.kind = kind;
    made.extentStart.line = first;
    made.extentEnd.line = last;
    made.isDefinition = true;
    return made;
}

} // namespace

TEST(ProfileSourceTest, LinesFollowEditsAndChangedOnesAreGone) {
    const std::wstring before = L"a\r\nb\r\nc\r\nd\r\ne\r\n";
    const LineMap same;
    EXPECT_EQ(same.now(7), 7u);
    EXPECT_FALSE(same.now(0));
    const LineMap above(before, L"new\nnew\na\nb\nc\nd\ne\n");   // and other line ends
    EXPECT_EQ(above.now(1), 3u);
    EXPECT_EQ(above.now(5), 7u);
    const LineMap inside(before, L"a\r\nb\r\nC!\r\nd\r\ne\r\n");
    EXPECT_EQ(inside.now(2), 2u);
    EXPECT_FALSE(inside.now(3));
    EXPECT_EQ(inside.now(4), 4u);
    const LineMap across(before, L"a\r\ne\r\nf\r\n");   // b to d taken out, one added below
    EXPECT_EQ(across.now(1), 1u);
    EXPECT_FALSE(across.now(2));
    EXPECT_FALSE(across.now(4));
    EXPECT_EQ(across.now(5), 2u);
}

TEST(ProfileSourceTest, TheCompiledTextIsFoundOnDiskKeptOrCommitted) {
    const TempFolder folder("profile_code");
    const std::string first = "int a;\nint b;\n";
    const std::string firstWindows = "int a;\r\nint b;\r\n";
    folder.write("repo/Src/Main.cpp", first);
    folder.write("repo/Src/Other.cpp", first);
    folder.git({"init", "-q", "repo"});
    folder.git({"-C", "repo", "add", "-A"});
    folder.git({"-C", "repo", "commit", "-q", "-m", "first"});
    const git::Found found = git::findRepository(folder.path() / "repo");
    ASSERT_TRUE(found.found) << found.problem;
    SourcePlaces places;
    places.git = std::make_shared<git::Client>(git::findGit(build::currentEnvironment(), {}), found.repository, folder.path() / "empty");
    places.commit = git::headOf(*places.git);
    places.kept = folder.path() / "kept";
    ASSERT_EQ(places.commit.size(), 40u);

    const std::string path = (folder.path() / "repo" / "Src" / "Main.cpp").u8string();
    const Profile::SourceFile committed{path, checksumOf(first)};
    EXPECT_EQ(compiledSource(committed, {}), first) << "still on disk";

    // Profiled with changes no commit has: only that file is kept, and system sources never are.
    const std::string second = "int a;\nint b2;\n";
    folder.write("repo/Src/Main.cpp", second);
    folder.write("Windows Kits/10/x.h", second);
    folder.write("repo/new.cpp", "new\n");
    Profile profile;
    std::string lower = path;   // as some PDBs have it
    std::transform(lower.begin(), lower.end(), lower.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    std::string other = lower;
    other.replace(other.rfind("main"), 4, "other");
    profile.files = {{path, checksumOf(second)},
                     {other, checksumOf(first)},
                     {(folder.path() / "Windows Kits" / "10" / "x.h").u8string(), checksumOf(second)},
                     {(folder.path() / "repo" / "new.cpp").u8string(), checksumOf("new\n")},
                     {(folder.path() / "repo" / "gone.cpp").u8string(), checksumOf("gone")},
                     {(folder.path() / "repo" / "new.cpp").u8string(), {}}};
    EXPECT_EQ(keepSources(profile, places), 2u);
    EXPECT_EQ(keepSources(profile, places), 0u) << "they are there";

    folder.write("repo/Src/Main.cpp", "something else\n");
    folder.write("repo/Src/Other.cpp", "something else\n");
    EXPECT_EQ(compiledSource(profile.files[0], places), second);
    EXPECT_EQ(compiledSource(committed, places), first) << "from the commit";
    EXPECT_EQ(compiledSource({path, checksumOf(firstWindows)}, places), firstWindows) << "checked out with CRLF";
    EXPECT_EQ(compiledSource(profile.files[1], places), first) << "whatever the case of its name";
    EXPECT_FALSE(compiledSource({path, checksumOf("never seen")}, places));
    EXPECT_FALSE(compiledSource({path, {}}, places)) << "no checksum";
    EXPECT_FALSE(compiledSource({(folder.path() / "outside.cpp").u8string(), checksumOf(first)}, places));
    places.commit = "--output=x";
    EXPECT_FALSE(compiledSource(committed, places)) << "not a commit's id";
}

// Stands for a host: its repository is another folder than the copy here, and only it runs git.
class OtherFolder : public git::Runner {
public:
    git::Output run(const Call& call) override {
        ++calls;
        git::Output output;
        build::ProcessOptions options;
        options.args = call.args;
        options.cwd = std::filesystem::u8path(call.cwd);
        options.rawOutput = [&output](const char* data, std::size_t size) { output.out.append(data, size); };
        std::vector<std::string> errors;
        output.exitCode = build::runAndCapture(options, errors, output.err);
        output.started = output.err.empty();
        return output;
    }
    void stop() override {}

    int calls = 0;
};

TEST(ProfileSourceTest, OfAFolderOnAHostTheCommittedTextComesFromThere) {
    const TempFolder folder("profile_there");
    const std::string first = "int a;\nint b;\n";
    folder.write("there/Src/Main.cpp", first);
    folder.git({"init", "-q", "there"});
    folder.git({"-C", "there", "add", "-A"});
    folder.git({"-C", "there", "commit", "-q", "-m", "first"});
    folder.write("copy/Src/Main.cpp", "edited\n");   // has no .git
    const std::string there = (folder.path() / "there").generic_u8string();
    git::Repository repository;
    repository.root = folder.path() / "copy";
    repository.there = {there, there + "/.git", there + "/.git"};
    const auto runner = std::make_shared<OtherFolder>();
    SourcePlaces places;
    places.git = std::make_shared<git::Client>(runner, repository);
    places.commit = git::headOf(*places.git);
    ASSERT_EQ(places.commit.size(), 40u);

    runner->calls = 0;
    EXPECT_EQ(compiledSource({(folder.path() / "copy" / "Src" / "Main.cpp").u8string(), checksumOf(first)}, places), first);
    EXPECT_GT(runner->calls, 0);
    runner->calls = 0;
    EXPECT_FALSE(compiledSource({(folder.path() / "there" / "Src" / "Other.cpp").u8string(), checksumOf(first)}, places));
    EXPECT_FALSE(compiledSource({"\\\\localhost\\C$\\x.cpp", checksumOf(first)}, places));
    EXPECT_EQ(runner->calls, 0) << "not of the copy: the host isn't asked";
}

// A share gets the user's Windows sign-in, so a profile that names one must not make us look there.
TEST(ProfileSourceTest, OnlyFilesOnADriveAreRead) {
    TempFolder folder("drive");
    folder.write("a.cpp", "int a;\n");
    const std::string here = (folder.path() / "a.cpp").u8string();
    EXPECT_EQ(readSource(here), "int a;\n");
    EXPECT_TRUE(mayRead(here));
    LineCounts counts;
    for (const char* path : {"\\\\localhost\\C$\\a.cpp", "//localhost/C$/a.cpp", "\\\\?\\UNC\\localhost\\C$\\a.cpp", "\\\\.\\pipe\\a", "a.cpp", ""}) {
        EXPECT_FALSE(mayRead(std::filesystem::u8path(path))) << path;
        EXPECT_EQ(readSource(path), std::nullopt) << path;
        EXPECT_EQ(counts.of(path), std::nullopt) << path;
        EXPECT_EQ(sourceState({path, checksumOf("int a;\n")}), SourceState::Missing) << path;
        EXPECT_EQ(compiledSource({path, checksumOf("int a;\n")}, {folder.path(), nullptr, {}}), std::nullopt) << path;
    }
}

TEST(ProfileCodeTest, LinesAndLoopsAddUpWithInliningAndRecursion) {
    // 1 int f() {  2 for {  3 for {  4 g();  5 } }  6 h(); }   g inlined, at 10; h at 20 calls f again.
    Made made;
    made.profile.modules = {"a.exe"};
    made.profile.files = {{"C:\\code\\a.cpp", {}}, {"C:\\code\\b.cpp", {}}};
    made.profile.functions = {{0, "f", {}}, {0, "g", {}}, {0, "h", {}}, {0, "other", {}}};
    const std::uint32_t outer = made.frame(0, 2);
    const std::uint32_t call = made.frame(0, 4);
    const std::uint32_t inlined = made.frame(1, 10, true);
    const std::uint32_t callH = made.frame(0, 6);
    const std::uint32_t h = made.frame(2, 20);
    const std::uint32_t other = made.frame(3, 4, false, 1);
    made.stack({outer}, 1);
    made.stack({call, inlined}, 5);
    made.stack({callH, h, call, inlined}, 2);
    made.stack({call, inlined, call, inlined}, 3);   // recursion: once
    made.stack({other}, 7);                          // another file's line 4
    const std::vector<lex::cpp::Loop> loops = {{kFor, 2, 5, 1}, {kFor, 3, 5, 2}, {kFor, 40, 50, 1}};
    const profile::CallTree tree = treeOf(made.profile);
    EXPECT_EQ(textOf(*costOf(made.profile, tree, {}, {{0u, LineMap()}}, loops)),
              "2: 1/1\n4: 0/10\n6: 0/2\n10: 10/10\n20: 0/2\nloop 2: 1/11\nloop 3: 0/10\n");

    // Two lines added above, and the inner loop's call changed since: its heat goes, and what is left stays right.
    const std::wstring before = L"f\nfor\nfor\ng();\n}\nh();\n7\n8\n9\ng\n";
    const LineMap moved(before, L"x\ny\nf\nfor\nfor\ng(1);\n}\nh();\n7\n8\n9\ng\n");
    EXPECT_EQ(textOf(*costOf(made.profile, tree, {}, {{0u, moved}}, {{kFor, 4, 7, 1}, {kFor, 5, 7, 2}})),
              "4: 1/1\n8: 0/2\n12: 10/10\n22: 0/2\nloop 4: 1/1\n");

    // A part of the time.
    profile::Selection selection;
    selection.toNs = 300;
    EXPECT_EQ(textOf(*costOf(made.profile, tree, selection, {{0u, LineMap()}}, loops)), "2: 1/1\n4: 0/2\n10: 2/2\nloop 2: 1/3\nloop 3: 0/2\n");
    EXPECT_EQ(textOf(*costOf(made.profile, tree, {}, {}, loops)), "");
    const std::atomic<bool> cancelled{true};
    EXPECT_FALSE(costOf(made.profile, tree, {}, {{0u, LineMap()}}, loops, &cancelled));
}

TEST(ProfileCodeTest, InstancesOfATemplateAndLambdasAreOneDeclaration) {
    Made made;
    made.profile.modules = {"a.exe"};
    made.profile.files = {{"C:\\code\\a.h", {}}, {"C:\\Program Files\\Windows Kits\\10\\x.h", {}}};
    made.profile.functions = {{0, "sum<int>", {}}, {0, "sum<float>", {}}, {0, "run::<lambda_1>::operator()", {}}, {0, "run", {}},
                              {0, "A::set", {}},   {0, "A::get", {}},     {0, "std::sort", {}},                    {0, "A::A", {}}};
    const std::uint32_t ofInt = made.frame(0, 3);
    const std::uint32_t ofFloat = made.frame(1, 4);
    const std::uint32_t lambda = made.frame(2, 12);
    const std::uint32_t run = made.frame(3, 14);
    made.frame(4, 20);
    made.frame(5, 20);
    made.frame(6, 3, false, 1);
    made.frame(7, 18);   // generated: the class's line
    made.stack({run, lambda, ofInt}, 2);
    made.stack({run, ofFloat, ofInt}, 3);   // one calls the other: once
    const std::vector<cpptools::IndexedSymbol> symbols = {
        symbol("sum", 2, 6), symbol("run", 10, 15), symbol("A", 18, 30, cpptools::SymbolKind::Class),
        symbol("A::set", 20, 20, cpptools::SymbolKind::Method), symbol("A::get", 20, 20, cpptools::SymbolKind::Method)};
    std::vector<std::string> asked;
    const ProfileDeclarations found = declarationsOf(
        made.profile,
        [&](const std::string& path) {
            asked.push_back(path);
            return symbols;
        },
        [](std::uint32_t, std::size_t line) { return std::optional<std::size_t>(line); });
    EXPECT_EQ(asked, std::vector<std::string>{"C:\\code\\a.h"}) << "once, and never for the system's";
    ASSERT_EQ(found.all.size(), 4u);
    EXPECT_EQ(found.ofFunction, (std::vector<std::uint32_t>{0, 0, 1, 1, 2, 3, kNone, kNone}));
    EXPECT_EQ(found.all[0].functions, (std::vector<std::uint32_t>{0, 1}));
    EXPECT_EQ(found.all[1].usr, "usr:run");
    EXPECT_EQ(found.all[2].name, "A::set");

    std::vector<std::uint32_t> groupOf;
    for (const Profile::Frame& frame : made.profile.frames) {
        groupOf.push_back(found.ofFunction[frame.function]);
    }
    const std::vector<profile::GroupSamples> samples = *profile::samplesOf(made.profile, treeOf(made.profile), {}, groupOf, found.all.size());
    EXPECT_EQ(samples[0].own, 5u);
    EXPECT_EQ(samples[0].total, 5u);
    EXPECT_EQ(samples[1].own, 0u);
    EXPECT_EQ(samples[1].total, 5u);

    // A line that is gone names nothing.
    const ProfileDeclarations gone = declarationsOf(made.profile, [&](const std::string&) { return symbols; }, [](std::uint32_t, std::size_t) { return std::nullopt; });
    EXPECT_TRUE(gone.all.empty());
}

// With real libclang: the index's extents and the profile's lines fit together.
TEST(ProfileCodeTest, TheIndexTellsTheDeclaration) {
    const TempFolder folder("profile_index");
    folder.write("a.cpp",
                 "namespace n {\n"
                 "template <typename T> T twice(T v) {\n"
                 "    return v + v;\n"
                 "}\n"
                 "struct Box { int get() const { return 1; } };\n"
                 "}\n"
                 "int main() {\n"
                 "    auto f = [] { return n::twice(1); };\n"
                 "    return f() + (int)n::twice(2.0) + n::Box().get();\n"
                 "}\n");
    const std::string path = (folder.path() / "a.cpp").u8string();
    cpptools::ProjectIndex index;
    index.setRoots({folder.path().u8string()});
    ASSERT_TRUE(index.updateFile(path));
    Made made;
    made.profile.modules = {"a.exe"};
    made.profile.files = {{path, {}}};
    made.profile.functions = {{0, "n::twice<int>", {}}, {0, "n::twice<double>", {}}, {0, "n::Box::get", {}}, {0, "main::<lambda_1>::operator()", {}}, {0, "main", {}}};
    made.frame(0, 3);
    made.frame(1, 3);
    made.frame(2, 5);
    made.frame(3, 8);
    made.frame(4, 9);
    const ProfileDeclarations found = declarationsOf(made.profile, [&](const std::string& file) { return index.symbolsIn(file); },
                                                     [](std::uint32_t, std::size_t line) { return std::optional<std::size_t>(line); });
    EXPECT_EQ(found.ofFunction, (std::vector<std::uint32_t>{0, 0, 1, 2, 2}));
    ASSERT_EQ(found.all.size(), 3u);
    EXPECT_EQ(found.all[0].name, "n::twice");
    EXPECT_EQ(found.all[1].name, "n::Box::get");
    EXPECT_EQ(found.all[2].name, "main");
}

TEST(ProfileHeatTest, MarksOfWhatCountsAndWhatTheySay) {
    SourceCost cost;
    cost.lines = {{3, {0, 1}}, {5, {5, 600}}, {6, {120, 123}}, {8, {4, 5}}};
    cost.loops = {{{kFor, 5, 9, 1}, {130, 650}}, {{kFor, 6, 6, 2}, {120, 123}}, {{kFor, 20, 30, 1}, {1, 2}}};
    const std::vector<newui::HeatMark> marks = heatMarks(cost, 1000);
    std::string text;
    for (const newui::HeatMark& mark : marks) {
        text += std::to_string(mark.line) + "+" + std::to_string(mark.count) + " " + mark.label + "; ";
    }
    EXPECT_EQ(text, "4+5 65%; 4+1 60%; 5+1 12%; 7+1 0.5%; ") << "0-based; a loop on one line is that line";
    EXPECT_GT(marks[0].heat, marks[1].heat);
    EXPECT_GT(marks[3].heat, 0.0f);
    EXPECT_LE(marks[0].heat, 1.0f);
    EXPECT_EQ(heatMarks({{{1, {0, 99}}}, {}}, 1000)[0].label, "9.9%");
    EXPECT_EQ(heatMarks({{{1, {0, 100}}}, {}}, 1000)[0].label, "10%");
    EXPECT_TRUE(heatMarks(cost, 0).empty());

    EXPECT_EQ(heatText(cost, 1000, 5, "a.ctprofile", 0),
              "Loop, lines 5 to 9: 65.0% of the CPU time (650 samples), 13.0% without what it calls\n"
              "Line 5: 60.0% of the CPU time (600 samples), 0.5% without what it calls\na.ctprofile");
    const std::string few = heatText(cost, 1000, 8, "a.ctprofile", 1767200000);
    EXPECT_EQ(few.find("0.5% of the CPU time (5 samples), 0.4% without what it calls\nToo few samples to say much\na.ctprofile, recorded 20"), 0u) << few;
    EXPECT_EQ(heatText(cost, 1000, 3, "a.ctprofile", 0), "") << "nothing is shown there";
}

TEST(ProfileHeatTest, AFileIsFoundHoweverItsPathIsWritten) {
    Profile profile;
    profile.files = {{"c:\\code\\x\\..\\a.cpp", {}}, {"C:\\Code\\b.cpp", {}}, {"C:/code/A.cpp", {}}};
    const ProfileFiles files(profile);
    EXPECT_EQ(files.find("C:\\code\\a.cpp"), (std::vector<std::uint32_t>{0, 2}));
    EXPECT_EQ(files.find("c:/code/B.CPP"), std::vector<std::uint32_t>{1});
    EXPECT_TRUE(files.find("C:\\code\\c.cpp").empty());
    EXPECT_TRUE(ProfileFiles().find("a").empty());
}

TEST(ProfileCodeTest, InstancesOfOneTemplateAreFoundByNameAndDeclaration) {
    EXPECT_EQ(withoutArguments("sum<int>"), "sum<...>");
    EXPECT_EQ(withoutArguments("n::Box<std::vector<int>,3>::get<0>"), "n::Box<...>::get<...>");
    EXPECT_EQ(withoutArguments("run<int>::<lambda_1>::operator()"), "run<...>::<lambda_1>::operator()");
    EXPECT_EQ(withoutArguments("run::<lambda_1>::operator()<int>"), "run::<lambda_1>::operator()<...>");
    EXPECT_EQ(withoutArguments("plain::name"), "plain::name");
    EXPECT_EQ(withoutArguments("operator<<char>"), "operator<<char>") << "where its arguments start isn't clear";
    EXPECT_EQ(withoutArguments("broken<int"), "broken<int");

    Profile profile;
    profile.functions = {{0, "sum<int>", {}}, {0, "sum<float>", {}}, {0, "sum<int>::<lambda_1>::operator()", {}}, {0, "sum<int>", {}}, {0, "one<int>", {}}, {0, "f", {}}, {0, "f", {}}};
    ProfileDeclarations declarations;
    declarations.all = {{"usr:sum", "sum", {}}, {"usr:other sum", "sum", {}}, {"usr:one", "one", {}}, {"usr:f", "f", {}}};
    declarations.ofFunction = {0, 0, 0, 1, 2, 3, 3};
    const ProfileInstances found = instancesOf(profile, declarations);
    ASSERT_EQ(found.all.size(), 1u) << "not the lambda, another overload, a single instance, or a function that is there twice";
    EXPECT_EQ(found.all[0].name, "sum<...>");
    EXPECT_EQ(found.ofFunction, (std::vector<std::uint32_t>{0, 0, kNone, kNone, kNone, kNone, kNone}));
}

TEST(ProfileCodeTest, WhatADeclarationCostAndWhoCalledIt) {
    Made made;
    made.profile.modules = {"a.exe"};
    made.profile.files = {{"C:\\code\\a.cpp", {}}};
    made.profile.functions = {{0, "sum<int>", {}}, {0, "sum<float>", {}}, {0, "n::paint", {}}, {0, "load", {}}, {0, "main", {}}};
    const std::uint32_t ofInt = made.frame(0, 3);
    const std::uint32_t ofFloat = made.frame(1, 3);
    const std::uint32_t paint = made.frame(2, 10);
    const std::uint32_t load = made.frame(3, 20);
    const std::uint32_t main = made.frame(4, 30);
    made.stack({main, paint, ofInt, ofFloat}, 4);   // an instance that calls another: once, for paint
    made.stack({main, paint, ofFloat}, 2);
    made.stack({main, load, ofInt}, 3);
    made.stack({main}, 91);
    ProfileDeclarations declarations;
    declarations.all = {{"usr:sum", "sum", {0, 1}}, {"usr:main", "main", {4}}, {"usr:never", "never", {}}};
    declarations.ofFunction = {0, 0, kNone, kNone, 1};
    const profile::CallTree tree = treeOf(made.profile);
    const std::vector<DeclarationCost> costs = declarationCosts(tree, *profile::aggregate(made.profile, tree, {}), declarations);
    ASSERT_EQ(costs.size(), 3u);
    EXPECT_EQ(costs[0].samples.own, 9u);
    EXPECT_EQ(costs[0].samples.total, 9u);
    EXPECT_EQ(costs[0].caller, 2u);
    EXPECT_EQ(costs[0].callerSamples, 6u);
    EXPECT_EQ(costs[0].callers, 2u);
    EXPECT_EQ(costText(made.profile, declarations, costs[0], 100, false), "9.0% of the last profile, called mostly from paint");
    EXPECT_EQ(costText(made.profile, declarations, costs[1], 100, true), "100.0% of the selected time in the last profile");
    EXPECT_EQ(costText(made.profile, declarations, costs[2], 100, false), "");
    EXPECT_EQ(costText(made.profile, declarations, {{0, 10}, 4, 4, 5}, 100, false), "10.0% of the last profile, called most often from main");
    EXPECT_EQ(costText(made.profile, declarations, {{0, 1}, 4, 1, 1}, 100000, false), "Less than 0.1% of the last profile, called from main");
}

TEST(ProfileCodeTest, TheHotLoopsOfAFunction) {
    SourceCost cost;
    cost.loops = {{{kFor, 2, 5, 1}, {1, 40}}, {{kFor, 3, 4, 2}, {30, 38}}, {{kFor, 6, 6, 1}, {50, 50}}, {{kFor, 8, 9, 1}, {1, 1}}, {{kFor, 20, 30, 1}, {1, 90}}};
    const std::wstring text = L"f\r\n  for (a) {\r\n\tfor (b) {\r\n4\r\n5\r\nfor (c) d();\r\n7\r\n";
    const std::vector<HotLoop> loops = hotLoops(cost, {4, 6, 8}, text, 1000);
    ASSERT_EQ(loops.size(), 3u) << "one has too little, one is another function's";
    EXPECT_EQ(loops[0].text, "for (c) d();");
    EXPECT_EQ(loops[1].text, "for (a) {");
    EXPECT_EQ(loops[1].endLine, 5u);
    EXPECT_EQ(loops[2].text, "for (b) {");
    EXPECT_EQ(loops[2].samples, 38u);
    EXPECT_EQ(hotLoops(cost, {20}, text, 1000).at(0).text, "") << "the text ends before it";
}

TEST(ProfileSourceTest, LinesAreCountedAgainOnlyWhenAFileWasWritten) {
    const TempFolder folder("linecounts");
    folder.write("a.cpp", "one\ntwo\n");
    folder.write("b.cpp", "one\ntwo");
    folder.write("empty.cpp", "");
    const auto path = [&](const char* name) { return (folder.path() / name).u8string(); };
    LineCounts lines;
    EXPECT_EQ(lines.of(path("a.cpp")), 2u);
    EXPECT_EQ(lines.of(path("b.cpp")), 2u);
    EXPECT_EQ(lines.of(path("empty.cpp")), 0u);
    EXPECT_EQ(lines.of(path("missing.cpp")), std::nullopt);
    EXPECT_EQ(lines.filesRead(), 3u);
    EXPECT_EQ(lines.of(path("a.cpp")), 2u);
    EXPECT_EQ(lines.filesRead(), 3u);
    folder.write("a.cpp", "one\ntwo\nthree\n");
    EXPECT_EQ(lines.of(path("a.cpp")), 3u);
    EXPECT_EQ(lines.filesRead(), 4u);
    std::filesystem::remove(folder.path() / "a.cpp");
    EXPECT_EQ(lines.of(path("a.cpp")), std::nullopt);
}

TEST(ProfileCodeTest, WhatEachFileCost) {
    // main (main.cpp) calls work (work.cpp, in one module compiled from another version of it) and gone, which has no source.
    Made made;
    made.profile.modules = {"a.exe"};
    made.profile.files = {{"C:\\code\\main.cpp", {}}, {"C:\\code\\work.cpp", {}}, {"c:/code/WORK.cpp", {}}, {"C:\\Program Files\\Microsoft Visual Studio\\x\\vector", {}}};
    made.profile.functions = {{0, "main", {}}, {0, "work", {}}, {0, "work2", {}}, {0, "gone", {}}};
    const std::uint32_t main = made.frame(0, 10);
    const std::uint32_t work = made.frame(1, 5, false, 1);
    const std::uint32_t work2 = made.frame(2, 70, false, 2);
    const std::uint32_t gone = made.frame(3, 0, false, kNone);
    made.stack({main}, 2);
    made.stack({main, work}, 3);
    made.stack({main, work, work2}, 4);   // one file twice in a stack: once in its total
    made.stack({main, gone}, 1);
    EXPECT_EQ(firstVersions(made.profile), (std::vector<std::uint32_t>{0, 1, 1, 3}));

    profile::CallTree::Options options;
    options.hideSystem = false;
    const profile::CallTree tree(made.profile, options);
    const std::optional<FileCosts> costs = fileCosts(made.profile, tree, {}, 10);
    ASSERT_TRUE(costs);
    const auto numbers = [&](std::size_t file) { return std::make_pair(costs->files[file].own, costs->files[file].total); };
    EXPECT_EQ(numbers(0), std::make_pair(std::size_t(2), std::size_t(10)));
    EXPECT_EQ(numbers(1), std::make_pair(std::size_t(7), std::size_t(7)));
    EXPECT_EQ(numbers(2), std::make_pair(std::size_t(0), std::size_t(0))) << "it is with the first version";
    EXPECT_EQ(costs->elsewhere, 1u);

    // The project's files, one of them unknown to the profile, then what else the profile names.
    LineCounts lines;
    const std::vector<MapFile> files = mapFiles(made.profile, {"c:/code/work.cpp", "c:/code/cold.cpp"}, lines);
    std::string text;
    for (const MapFile& file : files) {
        text += file.path + " " + std::to_string(file.lines) + " " + (file.file == kNone ? "-" : std::to_string(file.file)) + (file.system ? " system" : "") + "\n";
    }
    EXPECT_EQ(text, "c:/code/work.cpp 70 1\nc:/code/cold.cpp 0 -\nC:\\code\\main.cpp 10 0\nC:\\Program Files\\Microsoft Visual Studio\\x\\vector 0 3 system\n");
    const std::atomic<bool> stopped{true};
    EXPECT_FALSE(fileCosts(made.profile, tree, {}, 10, &stopped));
    EXPECT_TRUE(mapFiles(made.profile, {"c:/code/work.cpp"}, lines, &stopped).empty());
}
