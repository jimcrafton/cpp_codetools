// ProjectIndex: what a project's files declare, include and refer to, found by parsing each one with
// libclang. The tests write a few small, self-contained files to a temp folder.

#include "cpptools/projectindex.h"
#include "cpptools/classapi.h"
#include "cpptools/quarantine.h"

#include "clangunit.h"
#include "clangutil.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace cpptools;
namespace fs = std::filesystem;

namespace {

std::vector<std::string> plainFlags(const std::string&) { return { "-std=c++17", "-xc++" }; }

bool has(const std::vector<IndexedSymbol>& symbols, const std::string& qualified) {
    return std::any_of(symbols.begin(), symbols.end(), [&](const IndexedSymbol& s) { return s.qualifiedName == qualified; });
}

const IndexedSymbol* find(const std::vector<IndexedSymbol>& symbols, const std::string& qualified, SymbolKind kind) {
    for (const IndexedSymbol& s : symbols) {
        if (s.qualifiedName == qualified && s.kind == kind) return &s;
    }
    return nullptr;
}

class ProjectIndexTest : public ::testing::Test {
protected:
    void SetUp() override {
        static int counter = 0;
        dir_ = fs::temp_directory_path() / ("cpptools_projectindex_" + std::to_string(++counter) + "_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir_);

        write("a.h",
            "#pragma once\n"
            "namespace shapes {\n"
            "class Shape {\n"
            "public:\n"
            "    virtual ~Shape();\n"
            "    virtual double area() const = 0;\n"
            "protected:\n"
            "    int id_ = 0;\n"
            "};\n"
            "class Circle : public Shape {\n"
            "public:\n"
            "    explicit Circle(double r);\n"
            "    double area() const override;\n"
            "private:\n"
            "    double radius_;\n"
            "};\n"
            "struct Point;\n"
            "}\n");
        write("b.cpp",
            "#include \"a.h\"\n"
            "namespace shapes {\n"
            "Shape::~Shape() {}\n"
            "Circle::Circle(double r) : radius_(r) {}\n"
            "double Circle::area() const { return 3.14 * radius_ * radius_; }\n"
            "}\n"
            "double total(const shapes::Shape& s) { return s.area(); }\n");
        write("c.h", "class Orphan { public: int value; };\n");
        write("b2.h", "#include \"a.h\"\ninline int twice(int x) { return x * 2; }\n");
        write("d.cpp", "#include \"b2.h\"\nint main() { return twice(2); }\n");

        index_.setFlagsProvider(plainFlags);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    void write(const std::string& name, const std::string& text) {
        std::ofstream(dir_ / name, std::ios::binary | std::ios::trunc) << text;
    }

    std::string path(const std::string& name) const { return (dir_ / name).string(); }

    std::vector<std::string> all() const { return { path("a.h"), path("b.cpp"), path("c.h"), path("b2.h"), path("d.cpp") }; }

    IndexProgress indexAll(unsigned threads = 2) { return index_.indexFiles(all(), {}, threads); }

    fs::path dir_;
    ProjectIndex index_;
};

}  // namespace

TEST_F(ProjectIndexTest, IndexesEveryFileAndReportsWhatItDid) {
    const IndexProgress summary = indexAll();

    EXPECT_EQ(summary.total, 5u);
    EXPECT_EQ(summary.done, 5u);
    EXPECT_EQ(summary.parsed, 5u);
    EXPECT_EQ(summary.failed, 0u);
    EXPECT_EQ(index_.fileCount(), 5u);
    EXPECT_TRUE(index_.hasFile(path("a.h")));
}

TEST_F(ProjectIndexTest, FindsEachClassOnceByItsQualifiedName) {
    indexAll();
    const std::vector<IndexedSymbol> classes = index_.findClasses();

    ASSERT_EQ(classes.size(), 3u);
    EXPECT_TRUE(has(classes, "shapes::Shape"));
    EXPECT_TRUE(has(classes, "shapes::Circle"));
    EXPECT_TRUE(has(classes, "Orphan"));
    EXPECT_FALSE(has(classes, "shapes::Point")) << "only forward-declared";
    for (const IndexedSymbol& c : classes) {
        EXPECT_TRUE(c.isDefinition);
        EXPECT_FALSE(c.usr.empty());
    }
}

TEST_F(ProjectIndexTest, AFilterMatchesAnyCaseAndPutsPrefixMatchesFirst) {
    indexAll();

    const auto circle = index_.findClasses("CIRC");
    ASSERT_EQ(circle.size(), 1u);
    EXPECT_EQ(circle[0].name, "Circle");

    const auto sh = index_.findClasses("sh");   // shapes::Shape, shapes::Circle (inside the namespace)
    ASSERT_GE(sh.size(), 2u);
    EXPECT_EQ(sh[0].name, "Shape") << "its name starts with it; Circle only has it in its namespace";
    EXPECT_TRUE(index_.findClasses("nothing like it").empty());
}

TEST_F(ProjectIndexTest, AClassKnowsItsBasesAndWhereItIsWritten) {
    indexAll();
    const auto classes = index_.findClasses("Circle");

    ASSERT_EQ(classes.size(), 1u);
    ASSERT_EQ(classes[0].bases.size(), 1u);
    EXPECT_EQ(classes[0].bases[0], "shapes::Shape");
    EXPECT_EQ(classes[0].location.file, ProjectIndex::normalizePath(path("a.h")));
    EXPECT_EQ(classes[0].location.line, 10u);
    EXPECT_EQ(classes[0].kind, SymbolKind::Class);
}

TEST_F(ProjectIndexTest, MembersListTheirKindsAndTheirEnclosingClass) {
    indexAll();
    const auto symbols = index_.symbolsIn(path("a.h"));
    const auto circle = index_.findClasses("Circle");
    ASSERT_EQ(circle.size(), 1u);

    EXPECT_NE(find(symbols, "shapes", SymbolKind::Namespace), nullptr);
    EXPECT_NE(find(symbols, "shapes::Shape::id_", SymbolKind::Field), nullptr);
    EXPECT_NE(find(symbols, "shapes::Shape::~Shape", SymbolKind::Destructor), nullptr);
    EXPECT_NE(find(symbols, "shapes::Circle::Circle", SymbolKind::Constructor), nullptr);
    const IndexedSymbol* area = find(symbols, "shapes::Circle::area", SymbolKind::Method);
    ASSERT_NE(area, nullptr);
    EXPECT_EQ(area->parentUsr, circle[0].usr);
    EXPECT_FALSE(area->isDefinition) << "declared here, defined in b.cpp";
}

TEST_F(ProjectIndexTest, ADeclarationInAHeaderAndItsDefinitionInASourceAreOneSymbol) {
    indexAll();
    const auto symbols = index_.symbolsIn(path("a.h"));
    const IndexedSymbol* area = find(symbols, "shapes::Circle::area", SymbolKind::Method);
    ASSERT_NE(area, nullptr);

    const auto both = index_.declarationsOf(area->usr);
    ASSERT_EQ(both.size(), 2u);
    EXPECT_EQ(std::count_if(both.begin(), both.end(), [](const IndexedSymbol& s) { return s.isDefinition; }), 1);
    EXPECT_TRUE(find(index_.symbolsIn(path("b.cpp")), "shapes::Circle::area", SymbolKind::Method)->isDefinition);
}

TEST_F(ProjectIndexTest, RecordsWhatEachFileIncludesAndWhoIncludesIt) {
    indexAll();
    const auto edges = index_.includesOf(path("b.cpp"));

    ASSERT_EQ(edges.size(), 1u);
    EXPECT_EQ(edges[0].included, ProjectIndex::normalizePath(path("a.h")));
    EXPECT_EQ(edges[0].line, 1u);
    EXPECT_FALSE(edges[0].external);

    const auto direct = index_.includers(path("a.h"));
    ASSERT_EQ(direct.size(), 2u);   // b.cpp and b2.h, not d.cpp
    const auto everyone = index_.includers(path("a.h"), true);
    EXPECT_EQ(everyone.size(), 3u) << "d.cpp through b2.h";
    EXPECT_TRUE(index_.includers(path("d.cpp")).empty());
}

TEST_F(ProjectIndexTest, CountsHowOftenAndFromHowManyFilesASymbolIsUsed) {
    indexAll();
    const auto shape = index_.findClasses("Shape");
    const auto orphan = index_.findClasses("Orphan");
    ASSERT_FALSE(shape.empty());
    ASSERT_EQ(orphan.size(), 1u);

    EXPECT_GE(index_.referenceCount(shape[0].usr), 2u);
    EXPECT_EQ(index_.referencingFileCount(shape[0].usr), 2u) << "a.h (as a base) and b.cpp";
    EXPECT_EQ(index_.referenceCount(orphan[0].usr), 0u);
    EXPECT_EQ(index_.referencingFileCount(orphan[0].usr), 0u);
}

TEST_F(ProjectIndexTest, WithRootsOnlyTheProjectsOwnDeclarationsAreCounted) {
    fs::path elsewhere = dir_ / "elsewhere";
    fs::create_directories(elsewhere);
    index_.setRoots({ elsewhere.string() });
    indexAll();

    const auto shape = index_.findClasses("Shape");
    ASSERT_FALSE(shape.empty());
    EXPECT_EQ(index_.referenceCount(shape[0].usr), 0u) << "a.h is not under the roots";
    ASSERT_EQ(index_.includesOf(path("b.cpp")).size(), 1u);
    EXPECT_TRUE(index_.includesOf(path("b.cpp"))[0].external);

    ProjectIndex inside;
    inside.setFlagsProvider(plainFlags);
    inside.setRoots({ dir_.string() });
    inside.indexFiles(all(), {}, 2);
    EXPECT_GE(inside.referenceCount(inside.findClasses("Shape")[0].usr), 2u);
    EXPECT_FALSE(inside.includesOf(path("b.cpp"))[0].external);
}

TEST_F(ProjectIndexTest, AFileThatHasNotChangedIsNotParsedAgain) {
    indexAll();
    const IndexProgress again = indexAll();

    EXPECT_EQ(again.parsed, 0u);
    EXPECT_EQ(again.skipped, 5u);
}

TEST_F(ProjectIndexTest, AChangedFileIsParsedAgainAndTheRestAreNot) {
    indexAll();
    write("c.h", "class Orphan { public: int value; };\nclass Newcomer {};\n");

    const IndexProgress again = indexAll();
    EXPECT_EQ(again.parsed, 1u);
    EXPECT_EQ(again.skipped, 4u);
    EXPECT_TRUE(has(index_.findClasses(), "Newcomer"));
}

TEST_F(ProjectIndexTest, ATouchedFileWithTheSameTextIsNotParsedAgain) {
    indexAll();
    const fs::path file = dir_ / "c.h";
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::hours(1));   // newer, same bytes

    const IndexProgress again = indexAll();
    EXPECT_EQ(again.parsed, 0u);
    EXPECT_EQ(again.skipped, 5u);
    EXPECT_EQ(indexAll().skipped, 5u);   // and the new time was remembered
}

TEST_F(ProjectIndexTest, ATouchedFileWithOtherTextOfTheSameSizeIsParsedAgain) {
    indexAll();
    write("c.h", "class Orphan { public: int valux; };\n");   // one letter different, same length
    fs::last_write_time(dir_ / "c.h", fs::last_write_time(dir_ / "c.h") + std::chrono::hours(1));

    EXPECT_EQ(indexAll().parsed, 1u);
}

TEST_F(ProjectIndexTest, TheContentHashSurvivesTheCache) {
    indexAll();
    const std::string cache = path("index.bin");
    ASSERT_TRUE(index_.save(cache));
    ASSERT_FALSE(fs::exists(cache + ".tmp"));   // written aside and moved over

    ProjectIndex loaded;
    loaded.setFlagsProvider(plainFlags);
    ASSERT_TRUE(loaded.load(cache));
    fs::last_write_time(dir_ / "c.h", fs::last_write_time(dir_ / "c.h") + std::chrono::hours(1));
    EXPECT_EQ(loaded.indexFiles(all(), {}, 2).parsed, 0u);
}

TEST_F(ProjectIndexTest, ChangedCompileFlagsMakeEveryFileStale) {
    indexAll();
    index_.setFlagsProvider([](const std::string&) { return std::vector<std::string>{ "-std=c++17", "-xc++", "-DEXTRA=1" }; });

    EXPECT_EQ(indexAll().parsed, 5u);
}

TEST_F(ProjectIndexTest, AMissingFileIsCountedAsFailedAndDropsOut) {
    indexAll();
    fs::remove(dir_ / "c.h");

    const IndexProgress again = indexAll();
    EXPECT_EQ(again.failed, 1u);
    EXPECT_FALSE(index_.hasFile(path("c.h")));
    EXPECT_FALSE(has(index_.findClasses(), "Orphan"));
}

TEST_F(ProjectIndexTest, AnUnsavedBufferIsIndexedUntilTheFileIsIndexedAgain) {
    indexAll();
    const std::string buffer = "class Buffered { public: int x; };\n";

    ASSERT_TRUE(index_.updateFile(path("c.h"), &buffer));
    EXPECT_TRUE(has(index_.findClasses(), "Buffered"));
    EXPECT_FALSE(has(index_.findClasses(), "Orphan"));

    EXPECT_EQ(indexAll().parsed, 1u) << "the buffer was not what is on disk";
    EXPECT_TRUE(has(index_.findClasses(), "Orphan"));
    EXPECT_FALSE(has(index_.findClasses(), "Buffered"));
}

TEST_F(ProjectIndexTest, AFileOverTheSizeLimitIsNotParsed) {
    indexAll();
    index_.setMaxFileSize(100);
    EXPECT_EQ(indexAll().skipped, 5u);
    EXPECT_TRUE(index_.hasFile(path("a.h"))) << "up to date: what is known stays";
    EXPECT_TRUE(index_.updateFile(path("a.h")));
    EXPECT_TRUE(has(index_.symbolsIn(path("a.h")), "shapes::Shape"));

    write("a.h", std::string(200, '\n') + "class Other {};\n");
    const IndexProgress changed = indexAll();
    EXPECT_EQ(changed.parsed, 0u);
    ASSERT_EQ(changed.reread.size(), 1u) << "what listed its symbols must hear that they are gone";
    EXPECT_FALSE(index_.hasFile(path("a.h")));
    EXPECT_FALSE(index_.updateFile(path("a.h")));
    EXPECT_TRUE(indexAll().reread.empty());

    const std::string buffer(200, ' ');
    EXPECT_FALSE(index_.updateFile(path("c.h"), &buffer));
    EXPECT_FALSE(index_.hasFile(path("c.h")));
    index_.setMaxFileSize(0);
    EXPECT_EQ(indexAll().parsed, 2u);
    EXPECT_TRUE(has(index_.symbolsIn(path("a.h")), "Other"));
}

TEST_F(ProjectIndexTest, RemovingAFileForgetsIt) {
    indexAll();
    index_.removeFile(path("c.h"));

    EXPECT_FALSE(index_.hasFile(path("c.h")));
    EXPECT_FALSE(has(index_.findClasses(), "Orphan"));
}

TEST_F(ProjectIndexTest, ProgressIsReportedAndCanStopTheRun) {
    std::size_t calls = 0;
    const IndexProgress summary = index_.indexFiles(all(), [&](const IndexProgress& p) {
        ++calls;
        return p.done < 2;   // stop after the second file
    }, 1);

    EXPECT_EQ(calls, 2u);
    EXPECT_EQ(summary.done, 2u);
    EXPECT_LT(index_.fileCount(), 5u);
}

TEST_F(ProjectIndexTest, ManyThreadsGiveTheSameResultAsOne) {
    ProjectIndex single;
    single.setFlagsProvider(plainFlags);
    single.indexFiles(all(), {}, 1);
    indexAll(4);

    const auto a = single.findClasses();
    const auto b = index_.findClasses();
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i].usr, b[i].usr);
        EXPECT_EQ(single.referenceCount(a[i].usr), index_.referenceCount(b[i].usr));
    }
}

TEST_F(ProjectIndexTest, SavedIndexLoadsBackAsItWas) {
    indexAll();
    const std::string cache = path("index.bin");
    ASSERT_TRUE(index_.save(cache));

    ProjectIndex loaded;
    loaded.setFlagsProvider(plainFlags);
    ASSERT_TRUE(loaded.load(cache));
    EXPECT_EQ(loaded.fileCount(), 5u);
    const auto before = index_.findClasses();
    const auto after = loaded.findClasses();
    ASSERT_EQ(before.size(), after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(before[i].usr, after[i].usr);
        EXPECT_EQ(before[i].bases, after[i].bases);
        EXPECT_EQ(index_.referenceCount(before[i].usr), loaded.referenceCount(after[i].usr));
    }
    EXPECT_EQ(loaded.includers(path("a.h"), true).size(), 3u);

    // What it loaded is up to date: nothing is parsed again.
    EXPECT_EQ(loaded.indexFiles(all(), {}, 2).parsed, 0u);
}

TEST_F(ProjectIndexTest, ACacheThatIsNotOursIsRefusedAndChangesNothing) {
    indexAll();
    write("junk.bin", "this is not an index");
    write("short.bin", "CPTOOLIX");

    EXPECT_FALSE(index_.load(path("junk.bin")));
    EXPECT_FALSE(index_.load(path("short.bin")));
    EXPECT_FALSE(index_.load(path("missing.bin")));
    EXPECT_EQ(index_.fileCount(), 5u);
}

TEST(ProjectIndexPaths, ANormalizedPathIsAbsoluteWithForwardSlashesAndNoDots) {
    const std::string normalized = ProjectIndex::normalizePath("a/b/../c.h");

    EXPECT_NE(normalized.find("a/c.h"), std::string::npos);
    EXPECT_EQ(normalized.find('\\'), std::string::npos);
    EXPECT_TRUE(fs::path(normalized).is_absolute());
}

TEST(ProjectIndexRepository, FindsThisRepositorysOwnParserClasses) {
    ProjectIndex index;
    const std::string header = std::string(CPPTOOLS_TEST_REPO_ROOT) + "/include/cpptools/parser.h";
    ASSERT_TRUE(fs::exists(header));

    index.indexFiles({ header }, {}, 1);

    EXPECT_TRUE(has(index.findClasses(), "cpptools::Session"));
    EXPECT_TRUE(has(index.findClasses(), "cpptools::Parser"));
    EXPECT_TRUE(has(index.findClasses("sess"), "cpptools::Session"));
}

// Not run by default (several minutes of parsing in a Debug build): prints how long indexing this whole
// repository takes, cold and then warm. Run with --gtest_also_run_disabled_tests.
TEST(ProjectIndexRepository, DISABLED_TimesIndexingTheWholeProject) {
    const fs::path root = CPPTOOLS_TEST_REPO_ROOT;
    std::vector<std::string> files;
    for (const char* folder : { "include", "src", "extension/NativeEditControls", "unittests", "ide" }) {
        for (const auto& entry : fs::recursive_directory_iterator(root / folder)) {
            const std::string ext = entry.path().extension().string();
            if (entry.is_regular_file() && (ext == ".cpp" || ext == ".h")) files.push_back(entry.path().string());
        }
    }

    ProjectIndex index;
    index.setRoots({ root.string() });
    using Clock = std::chrono::steady_clock;
    auto start = Clock::now();
    IndexProgress cold = index.indexFiles(files, {}, 0);
    const auto coldMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    start = Clock::now();
    IndexProgress warm = index.indexFiles(files, {}, 0);
    const auto warmMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();

    std::size_t symbols = 0;
    for (const std::string& f : index.files()) symbols += index.symbolsIn(f).size();
    const fs::path cache = fs::temp_directory_path() / "cpptools_timing_index.bin";
    ASSERT_TRUE(index.save(cache.string()));
    const auto cacheBytes = static_cast<unsigned long long>(fs::file_size(cache));
    start = Clock::now();
    ProjectIndex loaded;
    ASSERT_TRUE(loaded.load(cache.string()));
    const auto loadMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    fs::remove(cache);
    std::printf("INDEX files=%zu parsed=%zu failed=%zu cold=%lldms warm=%lldms (skipped %zu) symbols=%zu classes=%zu "
                "cache=%llu bytes load=%lldms\n",
        files.size(), cold.parsed, cold.failed, static_cast<long long>(coldMs), static_cast<long long>(warmMs), warm.skipped,
        symbols, index.findClasses().size(), cacheBytes, static_cast<long long>(loadMs));
    EXPECT_EQ(warm.parsed, 0u);
}

// Run by name (--gtest_also_run_disabled_tests): what libclang says about this repo's own test files, with the same flags
// the explorer uses. Prints to stdout.
TEST(ProjectIndexRepo, DISABLED_PrintsWhyTheRepoTestsReportErrors) {
    const std::string root = CPPTOOLS_TEST_REPO_ROOT;
    ProjectIndex index;
    index.setRoots({ root });
    std::vector<std::string> files;
    for (const char* name : { "test_explorer_model.cpp", "test_cmakemodel.cpp", "test_projectindex.cpp", "lex/cmake_lexer_tests.cpp",
                              "lex/cmake_parser_tests.cpp", "test_controllerwiring_newui.cpp", "test_delegatebindings.cpp",
                              "test_editor_file_kinds.cpp", "test_project_explorer.cpp" }) {
        files.push_back(root + "/unittests/" + name);
    }
    index.indexFiles(files, {}, 1);
    for (const std::string& file : files) {
        const ProjectIndex::Problems problems = index.problemsIn(file);
        std::printf("%s: %u errors, %u warnings, %u unresolved\n", file.c_str(), problems.errors, problems.warnings, problems.unresolvedIncludes);
        for (const IndexedDiagnostic& sample : problems.samples) {
            std::printf("    %s:%u  %s\n", sample.file.c_str(), sample.line, sample.message.c_str());
        }
    }
}

TEST_F(ProjectIndexTest, CountsTheErrorsAndWarningsEachFileReportsInItself) {
    write("bad.cpp", "int broken() { return missing_name; }\n");                       // an error in this file
    write("warn.cpp", "int fine() { int unused; return 0; }\n");                       // -Wall: an unused variable
    write("hdr_user.cpp", "#include \"bad_header.h\"\nint ok() { return 1; }\n");      // the problem is in the header
    write("bad_header.h", "int header_broken() { return also_missing; }\n");
    write("noinc.cpp", "#include \"does_not_exist.h\"\nint fine2() { return 2; }\n");   // only a missing include
    write("mid.h", "#include \"gone_for_good.h\"\n");                                    // the missing header is in a header...
    write("outer.cpp", "#include \"mid.h\"\nGoneType value;\n");                         // ...and this file's errors follow from it
    ProjectIndex local;
    local.setFlagsProvider([](const std::string&) { return std::vector<std::string>{ "-x", "c++", "-std=c++17", "-Wall" }; });
    local.indexFiles({ path("bad.cpp"), path("warn.cpp"), path("hdr_user.cpp"), path("bad_header.h"), path("a.h"), path("noinc.cpp"),
                       path("mid.h"), path("outer.cpp") }, {}, 1);

    // a missing header inside a header counts for every file that includes it, not just the header
    EXPECT_GE(local.problemsIn(path("outer.cpp")).unresolvedIncludes, 1u);
    EXPECT_GE(local.problemsIn(path("mid.h")).unresolvedIncludes, 1u);
    EXPECT_EQ(local.problemsIn(path("hdr_user.cpp")).unresolvedIncludes, 0u) << "an ordinary error in a header is not a missing one";

    // a header that cannot be found is the flags' problem, not an error in the code
    EXPECT_EQ(local.problemsIn(path("noinc.cpp")).errors, 0u);
    EXPECT_GE(local.problemsIn(path("noinc.cpp")).unresolvedIncludes, 1u);
    EXPECT_EQ(local.problemsIn(path("bad.cpp")).unresolvedIncludes, 0u);

    EXPECT_GE(local.problemsIn(path("bad.cpp")).errors, 1u);
    EXPECT_EQ(local.problemsIn(path("bad.cpp")).warnings, 0u);
    EXPECT_EQ(local.problemsIn(path("warn.cpp")).errors, 0u);
    EXPECT_GE(local.problemsIn(path("warn.cpp")).warnings, 1u);
    EXPECT_EQ(local.problemsIn(path("hdr_user.cpp")).errors, 0u) << "a header's problem is the header's own";
    EXPECT_GE(local.problemsIn(path("bad_header.h")).errors, 1u) << "indexed as a file of its own";
    EXPECT_EQ(local.problemsIn(path("a.h")).errors, 0u);
    EXPECT_EQ(local.problemsIn(path("not_indexed.cpp")).errors, 0u);

    // an example of what the compiler said is kept, with its line
    const ProjectIndex::Problems bad = local.problemsIn(path("bad.cpp"));
    ASSERT_FALSE(bad.samples.empty());
    EXPECT_EQ(bad.samples[0].line, 1u);
    EXPECT_NE(bad.samples[0].message.find("missing_name"), std::string::npos) << bad.samples[0].message;
    EXPECT_LE(bad.samples.size(), 3u) << "only the first few";
    const ProjectIndex::Problems outer = local.problemsIn(path("outer.cpp"));
    ASSERT_FALSE(outer.samples.empty());
    EXPECT_NE(outer.samples[0].message.find("file not found"), std::string::npos) << "the include that is missing, reported in mid.h";
    EXPECT_NE(outer.samples[0].file.find("mid.h"), std::string::npos);

    // and they survive the cache
    const std::string cache = path("problems.bin");
    ASSERT_TRUE(local.save(cache));
    ProjectIndex loaded;
    ASSERT_TRUE(loaded.load(cache));
    EXPECT_EQ(loaded.problemsIn(path("bad.cpp")).errors, local.problemsIn(path("bad.cpp")).errors);
    EXPECT_EQ(loaded.problemsIn(path("warn.cpp")).warnings, local.problemsIn(path("warn.cpp")).warnings);
    EXPECT_EQ(loaded.problemsIn(path("noinc.cpp")).unresolvedIncludes, local.problemsIn(path("noinc.cpp")).unresolvedIncludes);
    ASSERT_EQ(loaded.problemsIn(path("bad.cpp")).samples.size(), bad.samples.size());
    EXPECT_EQ(loaded.problemsIn(path("bad.cpp")).samples[0].message, bad.samples[0].message);
    EXPECT_EQ(loaded.problemsIn(path("bad.cpp")).samples[0].line, bad.samples[0].line);
}

TEST(ProjectIndexSpecialization, AnExplicitInstantiationIsNoSymbolButASpecializationIs) {
    static int counter = 0;
    const fs::path dir = fs::temp_directory_path() / ("cpptools_spec_" + std::to_string(++counter) + "_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    {
        std::ofstream(dir / "box.h", std::ios::binary) <<
            "#pragma once\n"
            "template <typename T> struct Box { T value; };\n"
            "template <> struct Box<bool> { bool flag; };\n";
        std::ofstream(dir / "b.cpp", std::ios::binary) <<
            "#include \"box.h\"\n"
            "template struct Box<long>;\n"
            "Box<int> used;\n";
    }
    ProjectIndex index;
    index.setFlagsProvider(plainFlags);
    index.indexFiles({ (dir / "box.h").string(), (dir / "b.cpp").string() }, {}, 1);

    std::size_t boxes = 0;
    for (const std::string& file : index.files()) {
        for (const IndexedSymbol& symbol : index.symbolsIn(file)) {
            if (symbol.name == "Box" && (symbol.kind == SymbolKind::Struct || symbol.kind == SymbolKind::Class)) {
                ++boxes;
                EXPECT_NE(file.find("box.h"), std::string::npos) << "the instantiation in b.cpp must not be a symbol";
            }
        }
    }
    EXPECT_EQ(boxes, 1u) << "the specialization Box<bool>; the primary template is a ClassTemplate";
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

TEST_F(ProjectIndexTest, FindSymbolsMatchesAnyKindOncePerSymbolAndPrefersTheDefinition) {
    indexAll();
    const auto areas = index_.findSymbols("AREA", 10);
    ASSERT_FALSE(areas.empty());
    const auto circleArea = std::find_if(areas.begin(), areas.end(), [](const IndexedSymbol& s) { return s.qualifiedName == "shapes::Circle::area"; });
    ASSERT_NE(circleArea, areas.end());
    EXPECT_TRUE(circleArea->isDefinition) << "the body in b.cpp, not the prototype";
    EXPECT_EQ(std::count_if(areas.begin(), areas.end(), [](const IndexedSymbol& s) { return s.qualifiedName == "shapes::Circle::area"; }), 1);

    const auto twice = index_.findSymbols("twi", 10);
    ASSERT_EQ(twice.size(), 1u);
    EXPECT_EQ(twice[0].name, "twice");
    EXPECT_TRUE(index_.findSymbols("shapes", 10).empty() || index_.findSymbols("shapes", 10)[0].kind != SymbolKind::Namespace);
    EXPECT_TRUE(index_.findSymbols("", 10).empty());
    EXPECT_EQ(index_.findSymbols("a", 2).size(), 2u);
}

TEST_F(ProjectIndexTest, MembersKnowTheirAccessAndFunctionsTheirSignature) {
    indexAll();
    const std::vector<IndexedSymbol> symbols = index_.symbolsIn(path("a.h"));
    const IndexedSymbol* area = find(symbols, "shapes::Shape::area", SymbolKind::Method);
    ASSERT_NE(area, nullptr);
    EXPECT_EQ(area->access, Access::Public);
    EXPECT_EQ(area->signature, "double area() const");
    const IndexedSymbol* id = find(symbols, "shapes::Shape::id_", SymbolKind::Field);
    ASSERT_NE(id, nullptr);
    EXPECT_EQ(id->access, Access::Protected);
    EXPECT_TRUE(id->signature.empty());
    const IndexedSymbol* radius = find(symbols, "shapes::Circle::radius_", SymbolKind::Field);
    ASSERT_NE(radius, nullptr);
    EXPECT_EQ(radius->access, Access::Private);
    const IndexedSymbol* shape = find(symbols, "shapes::Shape", SymbolKind::Class);
    ASSERT_NE(shape, nullptr);
    EXPECT_EQ(shape->access, Access::None);

    const std::string cache = path("index.bin");
    ASSERT_TRUE(index_.save(cache));
    ProjectIndex loaded;
    ASSERT_TRUE(loaded.load(cache));
    const std::vector<IndexedSymbol> reloaded = loaded.symbolsIn(path("a.h"));
    const IndexedSymbol* kept = find(reloaded, "shapes::Shape::area", SymbolKind::Method);
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(kept->access, Access::Public);
    EXPECT_EQ(kept->signature, "double area() const");
}

namespace {

const char* const kBaseHeader =
    "#pragma once\n"
    "namespace ui {\n"
    "class Component { public: const char* name() const; };\n"
    "class Window : public Component {\n"
    "public:\n"
    "    void close(int code);\n"
    "    static Window* active();\n"
    "protected:\n"
    "    bool busy() const;\n"
    "private:\n"
    "    void hidden();\n"
    "};\n"
    "}\n";

const char* const kFormHeader =
    "#pragma once\n#include \"window.h\"\nclass Form : public ui::Window { public: void onOk(); };\n";

std::vector<std::string> signaturesOf(const ClassApi& c) {
    std::vector<std::string> out;
    for (const ApiMethod& m : c.methods) {
        out.push_back((m.access == Access::Protected ? "protected: " : "") + m.signature);
    }
    return out;
}

}  // namespace

// What a controller's handler can call: each base's public and protected methods, nearest base first.
TEST_F(ProjectIndexTest, TheIndexListsWhatAClassInheritsWhenItHoldsEveryBase) {
    write("window.h", kBaseHeader);
    write("form.h", kFormHeader);
    index_.indexFiles({ path("window.h"), path("form.h") }, {}, 2);

    std::vector<ClassApi> api;
    ASSERT_TRUE(baseClassApi(index_, "Form", api));
    ASSERT_EQ(api.size(), 2u);
    EXPECT_EQ(api[0].name, "ui::Window");
    EXPECT_EQ(signaturesOf(api[0]),
              (std::vector<std::string>{ "void close(int)", "static Window * active()", "protected: bool busy() const" }));
    EXPECT_EQ(api[1].name, "ui::Component");
    EXPECT_EQ(signaturesOf(api[1]), (std::vector<std::string>{ "const char * name() const" }));

    ClassApiLimits one;
    one.maxMethods = 1;
    ASSERT_TRUE(baseClassApi(index_, "Form", api, one));
    EXPECT_EQ(api[0].methods.size(), 1u);
    EXPECT_TRUE(api[0].cut);

    EXPECT_FALSE(baseClassApi(index_, "Nowhere", api));
}

// Which file defines a .newui's class: an exact qualified name, else a unique short name, else the copy closest under
// the document's folder; nothing when that can't decide.
TEST_F(ProjectIndexTest, AClassIsFoundByQualifiedNameThenUniqueNameThenTheClosestToTheDocument) {
    fs::create_directories(dir_ / "app" / "dialogs");
    fs::create_directories(dir_ / "lib");
    write("app/dialogs/FormController.h", "#pragma once\nnamespace app { class FormController {}; }\n");
    write("lib/FormController.h", "#pragma once\nnamespace lib { class FormController {}; }\n");
    write("lib/Only.h", "#pragma once\nnamespace lib { class OnlyController {}; }\n");
    fs::create_directories(dir_ / "app" / "x");
    fs::create_directories(dir_ / "app" / "y");
    write("app/x/Twin.h", "#pragma once\nnamespace a { class Twin {}; }\n");
    write("app/y/Twin.h", "#pragma once\nnamespace b { class Twin {}; }\n");
    index_.indexFiles({ path("app/dialogs/FormController.h"), path("lib/FormController.h"), path("lib/Only.h"),
                        path("app/x/Twin.h"), path("app/y/Twin.h") }, {}, 2);
    auto same = [](const std::string& found, const std::string& expected) {
        return ProjectIndex::normalizePath(found) == ProjectIndex::normalizePath(expected);
    };

    EXPECT_TRUE(same(classDefinitionFile(index_, "lib::FormController", path("app/dialogs/form.newui")),
                     path("lib/FormController.h"))) << "the qualified name wins, wherever the document is";
    EXPECT_TRUE(same(classDefinitionFile(index_, "OnlyController", path("app/form.newui")), path("lib/Only.h")))
        << "a unique short name, even outside the document's folder";
    EXPECT_TRUE(same(classDefinitionFile(index_, "FormController", path("app/dialogs/form.newui")),
                     path("app/dialogs/FormController.h"))) << "two of that name: the one under the document's folder";
    EXPECT_TRUE(same(classDefinitionFile(index_, "FormController", path("app/form.newui")),
                     path("app/dialogs/FormController.h"))) << "under it, one folder down";
    EXPECT_EQ(classDefinitionFile(index_, "FormController", path("elsewhere/form.newui")), "")
        << "neither under the document's folder: the caller guesses <Class>.h";
    EXPECT_EQ(classDefinitionFile(index_, "Twin", path("app/form.newui")), "") << "two equally close: no guess";
    EXPECT_EQ(classDefinitionFile(index_, "Nowhere", path("app/form.newui")), "");
}

// An explicit specialization beside its template is the same class, not a second one that ties with it.
TEST_F(ProjectIndexTest, ASpecializationIsNotASecondClassOfThatName) {
    fs::create_directories(dir_ / "app");
    write("app/Box.h",
          "#pragma once\n"
          "template <typename T> struct Box { T value; };\n"
          "template <> struct Box<bool> { bool value; };\n");
    index_.indexFiles({ path("app/Box.h") }, {}, 2);
    EXPECT_EQ(ProjectIndex::normalizePath(classDefinitionFile(index_, "Box", path("app/form.newui"))),
              ProjectIndex::normalizePath(path("app/Box.h")));
    EXPECT_EQ(ProjectIndex::normalizePath(classDefinitionFile(index_, "Box", path("elsewhere/form.newui"))),
              ProjectIndex::normalizePath(path("app/Box.h"))) << "the only class of that name, wherever the document is";
}

// A base the index doesn't hold (outside the folder) sends the caller to the parse, which follows the #include.
TEST_F(ProjectIndexTest, ABaseOutsideTheIndexIsFoundByParsingTheHeader) {
    write("window.h", kBaseHeader);
    write("form.h", kFormHeader);
    index_.indexFiles({ path("form.h") }, {}, 2);
    std::vector<ClassApi> api;
    EXPECT_FALSE(baseClassApi(index_, "Form", api));

    const std::vector<std::string> flags{ "-std=c++17", "-xc++", "-I" + dir_.string() };
    const std::vector<ClassApi> parsed = baseClassApi(path("form.h"), kFormHeader, "Form", flags);
    ASSERT_EQ(parsed.size(), 2u);
    EXPECT_EQ(parsed[0].name, "ui::Window");
    EXPECT_EQ(signaturesOf(parsed[0]),
              (std::vector<std::string>{ "void close(int)", "static Window * active()", "protected: bool busy() const" }));
    EXPECT_EQ(parsed[1].name, "ui::Component");

    // Where the #include doesn't resolve, the base can't be found: nothing, rather than a guess.
    const std::string elsewhere = (dir_ / "elsewhere" / "form.h").string();
    EXPECT_TRUE(baseClassApi(elsewhere, kFormHeader, "Form", { "-std=c++17", "-xc++" }).empty());
}


// CL-3a: where each reference is and what it does; where each declaration ends.
namespace {

class ProjectIndexReferencesTest : public ::testing::Test {
protected:
    void SetUp() override {
        static int counter = 0;
        dir_ = fs::temp_directory_path() / ("cpptools_references_" + std::to_string(++counter) + "_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir_);
        write("geo.h",
            "#pragma once\n"
            "struct Vec { int x = 0; Vec& operator=(int v); };\n"
            "class Shape {\n"
            "public:\n"
            "    int area() const;\n"
            "    void grow(int by) { size_ += by; }\n"
            "    int size_ = 0;\n"
            "    Vec where_;\n"
            "};\n");
        write("geo.cpp",
            "#include \"geo.h\"\n"
            "int Shape::area() const\n"
            "{\n"
            "    return size_ * size_;\n"
            "}\n");
        write("use1.cpp", "#include \"geo.h\"\nint one(const Shape& s) { return s.area(); }\n");
        write("use2.cpp",
            "#include \"geo.h\"\n"
            "int two(Shape& s) {\n"
            "    s.size_ = 3;\n"
            "    ++s.size_;\n"
            "    s.where_ = 4;\n"
            "    int (Shape::*p)() const = &Shape::area;\n"
            "    return s.area() + s.size_;\n"
            "}\n");
        write("use3.cpp", "#include \"geo.h\"\n");
        index_.setFlagsProvider(plainFlags);
        index_.setRoots({ dir_.string() });
        index_.indexFiles({ path("geo.h"), path("geo.cpp"), path("use1.cpp"), path("use2.cpp"), path("use3.cpp") }, {}, 2);
        // An unsaved buffer: use3.cpp as an editor has it, not as the disk does.
        buffer_ = "#include \"geo.h\"\nint three(Shape* s)\n{\n    return s->area();\n}\n";
        index_.updateFile(path("use3.cpp"), &buffer_);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    void write(const std::string& name, const std::string& text) { std::ofstream(dir_ / name, std::ios::binary) << text; }
    std::string path(const std::string& name) const { return ProjectIndex::normalizePath((dir_ / name).string()); }
    std::string textOf(const std::string& name) const {
        if (name == "use3.cpp") {
            return buffer_;
        }
        std::ifstream in(dir_ / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::string usrOf(const std::string& file, const std::string& qualified, SymbolKind kind) const {
        const std::vector<IndexedSymbol> symbols = index_.symbolsIn(path(file));
        const IndexedSymbol* s = find(symbols, qualified, kind);
        return s != nullptr ? s->usr : std::string();
    }
    // "file:line:column kind name" for each reference, the name read back from the text at its range.
    std::vector<std::string> describe(const std::vector<Reference>& refs) const {
        std::vector<std::string> out;
        for (const Reference& r : refs) {
            const std::string name = fs::path(r.file).filename().string();
            const std::string text = textOf(name);
            const std::string spelled = r.site.endOffset <= text.size() ? text.substr(r.site.offset, r.site.endOffset - r.site.offset) : "?";
            out.push_back(name + ":" + std::to_string(r.site.line) + ":" + std::to_string(r.site.column) + " " +
                          referenceKindName(r.site.kind) + " " + spelled + (r.site.inMacro ? " (macro)" : ""));
        }
        return out;
    }
    fs::path dir_;
    std::string buffer_;
    ProjectIndex index_;
};

}  // namespace

TEST_F(ProjectIndexReferencesTest, AMethodsReferencesFromThreeFilesOneUnsavedHaveTheirRangesAndKinds) {
    const std::string area = usrOf("geo.h", "Shape::area", SymbolKind::Method);
    ASSERT_FALSE(area.empty());
    const std::vector<std::string> expected = {
        "use1.cpp:2:36 call area",
        "use2.cpp:6:39 other area",   // its address, not a call
        "use2.cpp:7:14 call area",
        "use3.cpp:4:15 call area",    // the unsaved buffer, not the file on disk
    };
    EXPECT_EQ(describe(index_.referencesTo(area)), expected);
    EXPECT_EQ(index_.referenceCount(area), 4u);
}

TEST_F(ProjectIndexReferencesTest, AFieldIsReadAndWrittenAndATypeIsNamed) {
    const std::string size = usrOf("geo.h", "Shape::size_", SymbolKind::Field);
    const std::vector<std::string> expected = {
        "geo.cpp:4:12 read size_",
        "geo.cpp:4:20 read size_",
        "geo.h:6:25 write size_",    // +=
        "use2.cpp:3:7 write size_",  // =
        "use2.cpp:4:9 write size_",  // ++
        "use2.cpp:7:25 read size_",
    };
    EXPECT_EQ(describe(index_.referencesTo(size)), expected);

    // `s.where_ = 4` calls Vec::operator=: where_ is written all the same.
    const std::vector<std::string> where = describe(index_.referencesTo(usrOf("geo.h", "Shape::where_", SymbolKind::Field)));
    EXPECT_EQ(where, std::vector<std::string>{ "use2.cpp:5:7 write where_" });

    std::vector<std::string> shape = describe(index_.referencesTo(usrOf("geo.h", "Shape", SymbolKind::Class)));
    EXPECT_FALSE(shape.empty());
    for (const std::string& s : shape) {
        EXPECT_NE(s.find(" type Shape"), std::string::npos) << s;
    }
}

TEST_F(ProjectIndexReferencesTest, AMemberInitializerWritesAndAMacroArgumentIsWhereItIsWritten) {
    write("init.cpp",
        "#include \"geo.h\"\n"
        "#define TWICE(e) ((e) + (e))\n"
        "#define SIZE_OF(s) s.size_\n"
        "struct Holder { int n_; Holder() : n_(1) {} };\n"
        "int f(Shape& s) { return TWICE(s.size_) + SIZE_OF(s); }\n");
    index_.updateFile(path("init.cpp"));
    const std::string n = usrOf("init.cpp", "Holder::n_", SymbolKind::Field);
    EXPECT_EQ(describe(index_.referencesTo(n)), std::vector<std::string>{ "init.cpp:4:36 write n_" });

    std::vector<std::string> inInit;
    for (const std::string& s : describe(index_.referencesTo(usrOf("geo.h", "Shape::size_", SymbolKind::Field)))) {
        if (s.rfind("init.cpp", 0) == 0) {
            inInit.push_back(s);
        }
    }
    // The argument is written in f (twice expanded, one place); SIZE_OF's is in its #define.
    const std::vector<std::string> expected = { "init.cpp:3:22 read size_ (macro)", "init.cpp:5:34 read size_" };
    EXPECT_EQ(inInit, expected);
}

TEST_F(ProjectIndexReferencesTest, ExtentsCoverDeclarationsAndOutOfLineDefinitions) {
    const auto extentText = [this](const std::string& file, const IndexedSymbol& s) {
        const std::string text = textOf(file);
        return text.substr(s.extentStart.offset, s.extentEnd.offset - s.extentStart.offset);
    };
    const std::vector<IndexedSymbol> header = index_.symbolsIn(path("geo.h"));
    const IndexedSymbol* area = find(header, "Shape::area", SymbolKind::Method);
    ASSERT_NE(area, nullptr);
    EXPECT_EQ(extentText("geo.h", *area), "int area() const");
    EXPECT_EQ(area->extentStart.line, 5u);
    EXPECT_EQ(area->extentEnd.line, 5u);

    const IndexedSymbol* grow = find(header, "Shape::grow", SymbolKind::Method);
    ASSERT_NE(grow, nullptr);
    EXPECT_EQ(extentText("geo.h", *grow), "void grow(int by) { size_ += by; }");

    const IndexedSymbol* shape = find(header, "Shape", SymbolKind::Class);
    ASSERT_NE(shape, nullptr);
    EXPECT_EQ(shape->extentStart.line, 3u);
    EXPECT_EQ(shape->extentEnd.line, 9u);
    EXPECT_EQ(extentText("geo.h", *shape).back(), '}');

    const std::vector<IndexedSymbol> source = index_.symbolsIn(path("geo.cpp"));
    const IndexedSymbol* defined = find(source, "Shape::area", SymbolKind::Method);
    ASSERT_NE(defined, nullptr);
    EXPECT_TRUE(defined->isDefinition);
    EXPECT_EQ(defined->extentStart.line, 2u);
    EXPECT_EQ(defined->extentStart.column, 1u);
    EXPECT_EQ(defined->extentEnd.line, 5u);
    EXPECT_EQ(extentText("geo.cpp", *defined), "int Shape::area() const\n{\n    return size_ * size_;\n}");
}

// What edit checks read on a worker: a view that answers as the index did when it was taken, while the index changes.
TEST_F(ProjectIndexReferencesTest, ASnapshotKeepsAnsweringAsTheIndexWasWhenItWasTaken) {
    const std::string area = usrOf("geo.h", "Shape::area", SymbolKind::Method);
    const std::shared_ptr<const IndexSnapshot> before = index_.snapshot();
    EXPECT_EQ(describe(before->referenceSitesTo(area)), describe(index_.referencesTo(area)));
    EXPECT_EQ(before->symbolsIn(path("geo.cpp")).size(), index_.symbolsIn(path("geo.cpp")).size());
    EXPECT_FALSE(before->symbolsOf(area).empty());
    EXPECT_EQ(before->declarationsOf(area).size(), before->symbolsOf(area).size()) << "the CodeIndex view";
    EXPECT_EQ(before->referencesTo(area).size(), index_.referencesTo(area).size());
    EXPECT_TRUE(before->sameAs(*index_.snapshot())) << "nothing changed in between";

    // use3.cpp's buffer drops its call: the index changes, the snapshot doesn't.
    const std::string edited = "#include \"geo.h\"\nint three(Shape* s) { return 0; }\n";
    index_.updateFile(path("use3.cpp"), &edited);
    const auto inUse3 = [](const std::vector<Reference>& refs) {
        std::size_t n = 0;
        for (const Reference& r : refs) {
            n += r.file.find("use3.cpp") != std::string::npos ? 1 : 0;
        }
        return n;
    };
    EXPECT_EQ(inUse3(index_.referencesTo(area)), 0u);
    EXPECT_EQ(inUse3(before->referenceSitesTo(area)), 1u);
    EXPECT_FALSE(before->sameAs(*index_.snapshot()));
    ASSERT_NE(before->file(path("use3.cpp")), nullptr);
    EXPECT_NE(index_.snapshot()->file(path("use3.cpp")), before->file(path("use3.cpp"))) << "a new version, not changed in place";
}

TEST_F(ProjectIndexReferencesTest, ReferencesAndExtentsSurviveTheCache) {
    const fs::path cache = dir_ / "index.bin";
    ASSERT_TRUE(index_.save(cache.string()));
    ProjectIndex loaded;
    ASSERT_TRUE(loaded.load(cache.string()));
    const std::string area = usrOf("geo.h", "Shape::area", SymbolKind::Method);
    EXPECT_EQ(describe(loaded.referencesTo(area)), describe(index_.referencesTo(area)));
    const std::vector<IndexedSymbol> was = index_.symbolsIn(path("geo.cpp"));
    const std::vector<IndexedSymbol> now = loaded.symbolsIn(path("geo.cpp"));
    const IndexedSymbol* before = find(was, "Shape::area", SymbolKind::Method);
    const IndexedSymbol* after = find(now, "Shape::area", SymbolKind::Method);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->extentStart.offset, before->extentStart.offset);
    EXPECT_EQ(after->extentEnd.offset, before->extentEnd.offset);
    EXPECT_EQ(after->extentEnd.line, before->extentEnd.line);
    EXPECT_EQ(after->extentEnd.column, before->extentEnd.column);
}

// --- what the index's parse leaves out (detail::IndexSession) ---

namespace {

// Whether the function `name`, written in a header, was parsed with its body. Throws when it isn't there.
bool headerBodyParsed(CXTranslationUnit unit, const std::string& name) {
    struct Search {
        const std::string& name;
        bool found = false;
        bool body = false;
    } search{ name };
    clang_visitChildren(clang_getTranslationUnitCursor(unit), [](CXCursor cursor, CXCursor, CXClientData data) {
        Search& s = *static_cast<Search*>(data);
        const CXCursorKind kind = clang_getCursorKind(cursor);
        if ((kind == CXCursor_CXXMethod || kind == CXCursor_FunctionDecl || kind == CXCursor_FunctionTemplate) &&
            clang_Location_isFromMainFile(clang_getCursorLocation(cursor)) == 0 && detail::toStdString(clang_getCursorSpelling(cursor)) == s.name) {
            s.found = true;
            clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData body) {
                if (clang_getCursorKind(child) == CXCursor_CompoundStmt) {
                    *static_cast<bool*>(body) = true;
                }
                return CXChildVisit_Continue;
            }, &s.body);
        }
        return CXChildVisit_Recurse;
    }, &search);
    if (!search.found) {
        throw std::runtime_error("headerBodyParsed: no function " + name);
    }
    return search.body;
}

detail::UniqueTranslationUnit sessionUnit(detail::IndexSession& session, const std::string& path) {
    CXTranslationUnit unit = nullptr;
    EXPECT_EQ(session.parse(path, plainFlags(path), {}, &unit), CXError_Success);
    return detail::UniqueTranslationUnit(unit);
}

}  // namespace

TEST_F(ProjectIndexTest, AnStlHeadersBodiesAreNotParsed) {
    write("stl.cpp", "#include <vector>\nint f() { std::vector<int> v; v.emplace_back(1); return v[0]; }\n");
    ClangIndex index;
    CXTranslationUnit whole = nullptr;
    ASSERT_EQ(detail::parseUnit(index.get(), "test", path("stl.cpp"), plainFlags(""), {}, CXTranslationUnit_KeepGoing, &whole), CXError_Success);
    const detail::UniqueTranslationUnit full(whole);
    EXPECT_TRUE(headerBodyParsed(full.get(), "emplace_back")) << "what the test looks for is there when nothing is skipped";

    detail::IndexSession session;
    const detail::UniqueTranslationUnit unit = sessionUnit(session, path("stl.cpp"));
    EXPECT_FALSE(headerBodyParsed(unit.get(), "emplace_back"));
}

TEST_F(ProjectIndexTest, AHeadersBodiesAreParsedOnceInASession) {
    write("once.h", "#pragma once\ninline int thrice(int x) { return x * 3; }\n");
    write("once1.cpp", "#include \"once.h\"\nint one() { return thrice(1); }\n");
    write("once2.cpp", "#include \"once.h\"\nint two() { return thrice(2); }\n");
    detail::IndexSession session;
    EXPECT_TRUE(headerBodyParsed(sessionUnit(session, path("once1.cpp")).get(), "thrice"));
    EXPECT_FALSE(headerBodyParsed(sessionUnit(session, path("once2.cpp")).get(), "thrice"));
}

TEST_F(ProjectIndexReferencesTest, ReferencesInsideAProjectHeadersInlineFunctionsAndTemplatesAreFound) {
    write("calls.h",
        "#pragma once\n"
        "#include \"geo.h\"\n"
        "inline int viaInline(const Shape& s) { return s.area(); }\n"
        "template <class T> int viaTemplate(const T& t, const Shape& s) { return s.area() + t; }\n"
        "template <class T> struct Box { int go(const Shape& s) { return s.area(); } };\n");
    write("calls1.cpp", "#include \"calls.h\"\nint c1(Shape& s) { return viaInline(s) + viaTemplate(1, s) + Box<int>().go(s); }\n");
    write("calls2.cpp", "#include \"calls.h\"\ntemplate <class T> int c2(T& s) { Shape& q = s; return q.area(); }\nint c3(Shape& s) { return c2(s); }\n");
    // One worker, the header last: by then the session has parsed its bodies and skips them everywhere but in the file itself.
    index_.indexFiles({ path("calls1.cpp"), path("calls2.cpp"), path("calls.h") }, {}, 1);
    std::vector<std::string> found;
    for (const std::string& s : describe(index_.referencesTo(usrOf("geo.h", "Shape::area", SymbolKind::Method)))) {
        if (s.rfind("calls", 0) == 0) {
            found.push_back(s);
        }
    }
    const std::vector<std::string> expected = {
        "calls.h:3:49 call area",
        "calls.h:4:75 call area",
        "calls.h:5:67 call area",
        "calls2.cpp:2:58 call area",
    };
    EXPECT_EQ(found, expected);
    EXPECT_EQ(describe(index_.referencesTo(usrOf("calls.h", "viaInline", SymbolKind::Function))),
              std::vector<std::string>{ "calls1.cpp:2:27 call viaInline" });
}

TEST_F(ProjectIndexTest, AFileWithAMissingIncludeStillReportsWhatComesAfterIt) {
    write("gone.cpp", "#include \"gone.h\"\n#include \"a.h\"\nint a() { return nothing1; }\nint b() { return nothing2; }\n"
                      "double c(const shapes::Shape& s) { return s.area(); }\n");
    index_.indexFiles({ path("a.h"), path("gone.cpp") }, {}, 1);
    EXPECT_EQ(index_.problemsIn(path("gone.cpp")).errors, 2u);
    EXPECT_EQ(index_.problemsIn(path("gone.cpp")).unresolvedIncludes, 1u);
    EXPECT_EQ(index_.referencingFileCount(index_.findClasses("Shape")[0].usr), 2u);
}

TEST_F(ProjectIndexTest, AnErrorInsideATemplatesInstanceIsCounted) {
    write("instance.cpp", "template <class T> int f(T t) { return t.nothing(); }\nint g() { return f(1); }\n");
    index_.indexFiles({ path("instance.cpp") }, {}, 1);
    EXPECT_EQ(index_.problemsIn(path("instance.cpp")).errors, 1u);
}

TEST_F(ProjectIndexTest, AFileLibclangCrashesOnLeavesTheRestOfTheSessionWorking) {
    Quarantine::instance().setTestFault([&](const std::string& call, const std::string& file, const std::string&) {
        return call == "index" && ProjectIndex::normalizePath(file) == ProjectIndex::normalizePath(path("c.h"));
    });
    const IndexProgress progress = indexAll(1);
    Quarantine::instance().setTestFault({});
    Quarantine::instance().release(path("c.h"));
    EXPECT_EQ(progress.failed, 1u);
    EXPECT_EQ(progress.parsed, 4u);
}
