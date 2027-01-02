// The bob build (docs/ide-bob-plan.md, B-2): bob.json5 and its errors, the import order (and a cycle), the bobc
// command lines per profile, bobc's output read as problems (captured from real bobc runs, unittests/fixtures/bob),
// "Create bob.json5", and BobBackend's steps; with a built bobc, a real build of a module and a program importing it.

#include <build/backend.h>
#include <build/bobbackend.h>
#include <build/bobproject.h>
#include <build/bobanalysis.h>
#include <build/process.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using namespace build;

namespace {

class TempFolder {
public:
    TempFolder() {
        std::random_device rd;
        path_ = fs::temp_directory_path() / ("cppbuild_bob_test_" + std::to_string(rd()));
        fs::create_directories(path_);
    }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    const fs::path& path() const { return path_; }
    void write(const std::string& name, const std::string& text) const {
        fs::create_directories((path_ / fs::u8path(name)).parent_path());
        std::ofstream(path_ / fs::u8path(name), std::ios::binary) << text;
    }

private:
    fs::path path_;
};

std::string readFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string module(const std::string& name, const std::vector<std::string>& imports = {}) {
    std::string text = "module " + name + ", 1.0.0\n";
    for (const std::string& i : imports) {
        text += "import " + i + ";\n";
    }
    return text + "{\n    interface {\n        msg one -> int64 { return 1; }\n    }\n}\n";
}

std::string program(const std::string& name, const std::vector<std::string>& imports = {}) {
    std::string text = "program " + name + ", 0.1.0\n";
    for (const std::string& i : imports) {
        text += "import " + i + ";\n";
    }
    return text + "{\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
}

std::vector<std::string> names(const std::vector<bob::BuildUnit>& order) {
    std::vector<std::string> out;
    for (const bob::BuildUnit& u : order) {
        out.push_back(u.unit.name + (u.isMain ? "*" : ""));
    }
    return out;
}

std::vector<Diagnostic> parseFixture(const std::string& name, const fs::path& folder) {
    BobOutputParser parser(folder);
    std::vector<Diagnostic> out;
    std::istringstream lines(readFile(fs::path(BOB_FIXTURES) / name));
    for (std::string line; std::getline(lines, line);) {
        for (Diagnostic& d : parser.feed(line)) {
            out.push_back(std::move(d));
        }
    }
    for (Diagnostic& d : parser.finish()) {
        out.push_back(std::move(d));
    }
    return out;
}

fs::path builtBobc() {
    for (const char* build : {"x64-release", "x64-debug"}) {
        const fs::path p = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        std::error_code ec;
        if (fs::exists(p, ec)) {
            return p;
        }
    }
    return {};
}

} // namespace

// ---- bob.json5 ----

TEST(BobProject, ReadsTargetsProfilesModulesAndPaths) {
    TempFolder f;
    bob::Project p;
    std::vector<std::string> errors;
    ASSERT_TRUE(bob::parseProject(R"({
        bobc: "tools/bobc.exe",
        modules: ["src/lib", "C:/shared/bob"],
        output: "build/${profile}/bin",
        profiles: { debug: { flags: ["-O0"] }, fast: { flags: ["-O2", "--cpu=v3"] } },
        targets: [
            { name: "app", main: "src/app.bob" },
            { name: "boot", main: "src/boot.bob", kind: "uefi" },
            { name: "kernel", main: "src/kernel.bob", kind: "freestanding", entry: "kernelStart", flags: ["--contracts=off"] },
            { name: "api", main: "src/lib/api.bob", kind: "bobdll" },
        ],
        qemu: "C:/qemu/qemu-system-x86_64.exe", ovmf: "fw/OVMF.fd",   // a comment, as JSON5 allows
    })", f.path(), p, errors)) << errors.front();
    EXPECT_EQ(p.bobc, (f.path() / "tools" / "bobc.exe").lexically_normal());
    ASSERT_EQ(p.moduleFolders.size(), 2u);
    EXPECT_EQ(p.moduleFolders[0], (f.path() / "src" / "lib").lexically_normal());
    EXPECT_EQ(p.moduleFolders[1], fs::path("C:/shared/bob").lexically_normal());
    ASSERT_EQ(p.profiles.size(), 2u);
    EXPECT_EQ(p.profiles[0].name, "debug");
    EXPECT_EQ(p.profiles[1].name, "fast");
    EXPECT_EQ(p.profiles[1].flags, (std::vector<std::string>{"-O2", "--cpu=v3"}));
    ASSERT_EQ(p.targets.size(), 4u);
    EXPECT_EQ(p.targets[0].kind, bob::TargetKind::Exe);
    EXPECT_EQ(p.targets[1].kind, bob::TargetKind::Uefi);
    EXPECT_EQ(p.targets[2].entry, "kernelStart");
    EXPECT_EQ(p.targets[2].flags, (std::vector<std::string>{"--contracts=off"}));
    EXPECT_EQ(p.outputDir("fast"), (f.path() / "build" / "fast" / "bin").lexically_normal());
    EXPECT_EQ(p.outputOf("debug", p.targets[0]).filename(), "app.exe");
    EXPECT_EQ(p.outputOf("debug", p.targets[1]).filename(), "boot.efi");
    EXPECT_EQ(p.outputOf("debug", p.targets[3]).filename(), "api.dll");
    EXPECT_EQ(p.ovmf, (f.path() / "fw" / "OVMF.fd").lexically_normal());

    // The least there is: one target. Debug and release profiles, out/${profile}.
    ASSERT_TRUE(bob::parseProject(R"({ targets: [{ name: "a", main: "a.bob" }] })", f.path(), p, errors));
    ASSERT_EQ(p.profiles.size(), 2u);
    EXPECT_EQ(p.profiles[0].name, "debug");
    EXPECT_EQ(p.profiles[0].flags, (std::vector<std::string>{"-O0", "-g"}));
    EXPECT_EQ(p.profiles[1].flags, (std::vector<std::string>{"-O2"}));
    EXPECT_EQ(p.outputDir("release"), (f.path() / "out" / "release").lexically_normal());
}

TEST(BobProject, EachMistakeIsNamed) {
    const auto errorsOf = [](const std::string& text) {
        bob::Project p;
        std::vector<std::string> errors;
        EXPECT_FALSE(bob::parseProject(text, fs::temp_directory_path(), p, errors)) << text;
        std::string all;
        for (const std::string& e : errors) {
            all += e + "\n";
        }
        return all;
    };
    EXPECT_NE(errorsOf("{ targets: [").find("bob.json5: not valid JSON5 (line "), std::string::npos);
    EXPECT_NE(errorsOf("[]").find("must be an object"), std::string::npos);
    EXPECT_NE(errorsOf("{}").find("targets must list at least one target"), std::string::npos);
    EXPECT_NE(errorsOf("{ targts: [], targets: [{ name: \"a\", main: \"a.bob\" }] }").find("unknown key 'targts'"), std::string::npos);
    const std::string many = errorsOf(R"({ targets: [
        { main: "a.bob" },
        { name: "b" },
        { name: "c", main: "c.bob", kind: "service" },
        { name: "c", main: "c2.bob" },
        { name: "k", main: "k.bob", kind: "freestanding" },
        { name: "x", main: "x.bob", flag: ["-O2"] },
        { name: "y", main: 7 },
    ] })");
    EXPECT_NE(many.find("target 1 has no name"), std::string::npos) << many;
    EXPECT_NE(many.find("target 'b' has no main"), std::string::npos) << many;
    EXPECT_NE(many.find("target 'c' has kind 'service'; the kinds are exe, windows, uefi, freestanding, lib, dll and bobdll"), std::string::npos) << many;
    EXPECT_NE(many.find("two targets are named 'c'"), std::string::npos) << many;
    EXPECT_NE(many.find("target 'k' is freestanding and needs an entry"), std::string::npos) << many;
    EXPECT_NE(many.find("unknown key 'flag' in target 'x'"), std::string::npos) << many;
    EXPECT_NE(many.find("target 'y' main must be a string"), std::string::npos) << many;
    const std::string profiles = errorsOf(R"({ profiles: { debug: ["-O0"], fast: { flags: "-O2" } }, modules: "lib", targets: [{ name: "a", main: "a.bob" }] })");
    EXPECT_NE(profiles.find("profile 'debug' must be an object"), std::string::npos) << profiles;
    EXPECT_NE(profiles.find("profile 'fast' flags must be a list of strings"), std::string::npos) << profiles;
    EXPECT_NE(profiles.find("modules must be a list of strings"), std::string::npos) << profiles;
}

// ---- units and the import order ----

TEST(BobProject, UnitsComeFromTheLexerOutline) {
    const bob::Unit unit = bob::unitOf("# a comment\nlib core.io, 2.0.0\nimport core.text, 1.0;\nimport win32;\n{ }\n", "io.bob");
    EXPECT_EQ(unit.kind, "lib");
    EXPECT_EQ(unit.name, "core.io");
    EXPECT_EQ(unit.imports, (std::vector<std::string>{"core.text", "win32"}));
    EXPECT_EQ(bob::unitOf("{ x := 1; }\n", "f.bob").kind, "");   // a fragment
}

TEST(BobProject, ModulesBuildBeforeWhatImportsThemFoundAsBobcFindsInterfaces) {
    TempFolder f;
    f.write("src/app.bob", program("app", {"shapes", "geometry", "local"}));
    f.write("src/local.bob", module("local"));                  // beside the importer
    f.write("lib/shapes.bob", module("shapes", {"geometry"}));
    f.write("lib/geo.bob", module("geometry", {"core.text"}));  // found by its unit name, not its file name
    f.write("more/text.bob", module("core.text"));
    f.write("more/win32.bobi", "prebuilt");                     // an interface with no source: not compiled
    f.write("lib/winuser.bob", module("winuser", {"win32"}));
    bob::Project p;
    std::vector<std::string> errors;
    ASSERT_TRUE(bob::parseProject(R"({ modules: ["lib", "more"], targets: [{ name: "app", main: "src/app.bob" },
                                       { name: "wu", main: "lib/winuser.bob", kind: "lib" }] })", f.path(), p, errors));
    std::vector<bob::BuildUnit> order;
    std::string error;
    ASSERT_TRUE(bob::buildOrder(p, p.targets[0], order, error)) << error;
    EXPECT_EQ(names(order), (std::vector<std::string>{"core.text", "geometry", "shapes", "local", "app*"}));
    ASSERT_TRUE(bob::buildOrder(p, p.targets[1], order, error)) << error;
    EXPECT_EQ(names(order), (std::vector<std::string>{"winuser*"}));

    // Not found: says where it looked.
    f.write("src/app.bob", program("app", {"nowhere"}));
    EXPECT_FALSE(bob::buildOrder(p, p.targets[0], order, error));
    EXPECT_NE(error.find("can't find module 'nowhere' (imported by app.bob): no module source and no nowhere.bobi in"), std::string::npos) << error;
    EXPECT_NE(error.find((f.path() / "lib").lexically_normal().u8string()), std::string::npos) << error;

    // A main file of the wrong kind, or missing.
    f.write("src/app.bob", module("app"));
    EXPECT_FALSE(bob::buildOrder(p, p.targets[0], order, error));
    EXPECT_NE(error.find("is a 'module' unit; a exe target needs a program"), std::string::npos) << error;
    fs::remove(f.path() / "src" / "app.bob");
    EXPECT_FALSE(bob::buildOrder(p, p.targets[0], order, error));
    EXPECT_NE(error.find("can't be read"), std::string::npos) << error;
}

TEST(BobProject, AnImportCycleIsAnErrorNamingTheCycle) {
    TempFolder f;
    f.write("app.bob", program("app", {"a"}));
    f.write("a.bob", module("a", {"b"}));
    f.write("b.bob", module("b", {"c"}));
    f.write("c.bob", module("c", {"a"}));
    bob::Project p;
    std::vector<std::string> errors;
    ASSERT_TRUE(bob::parseProject(R"({ targets: [{ name: "app", main: "app.bob" }] })", f.path(), p, errors));
    std::vector<bob::BuildUnit> order;
    std::string error;
    EXPECT_FALSE(bob::buildOrder(p, p.targets[0], order, error));
    EXPECT_EQ(error, "import cycle: a -> b -> c -> a");
    EXPECT_TRUE(order.empty());
}

// ---- bobc command lines ----

TEST(BobProject, BobcCommandLinesFollowTheProfileAndTheTargetsKind) {
    TempFolder f;
    f.write("src/app.bob", program("app", {"geometry"}));
    f.write("lib/geometry.bob", module("geometry"));
    bob::Project p;
    std::vector<std::string> errors;
    ASSERT_TRUE(bob::parseProject(R"({ modules: ["lib"], profiles: { debug: { flags: ["-O0"] }, release: { flags: ["-O2", "--contracts=off"] } },
        targets: [
          { name: "app", main: "src/app.bob" },
          { name: "gui", main: "src/app.bob", kind: "windows" },
          { name: "boot", main: "src/app.bob", kind: "uefi" },
          { name: "kernel", main: "src/app.bob", kind: "freestanding", entry: "kernelStart", flags: ["--cpu=v2"] },
          { name: "geo", main: "lib/geometry.bob", kind: "dll" },
          { name: "geob", main: "lib/geometry.bob", kind: "bobdll" } ] })", f.path(), p, errors));
    const fs::path bobc = "C:/bob/bobc.exe";
    std::vector<bob::BuildUnit> order;
    std::string error;
    ASSERT_TRUE(bob::buildOrder(p, p.targets[0], order, error)) << error;
    ASSERT_EQ(order.size(), 2u);
    const fs::path debugOut = (f.path() / "out" / "debug").lexically_normal();
    const fs::path releaseOut = (f.path() / "out" / "release").lexically_normal();
    const fs::path lib = (f.path() / "lib").lexically_normal();
    EXPECT_EQ(bob::bobcCommand(p, bobc, p.profiles[0], p.targets[0], order[0]),
              (std::vector<std::string>{bobc.u8string(), (f.path() / "lib" / "geometry.bob").u8string(), "-o", (debugOut / "geometry.lib").u8string(),
                                        "--module-path=" + debugOut.u8string(), "--module-path=" + lib.u8string(), "-O0"}));
    EXPECT_EQ(bob::bobcCommand(p, bobc, p.profiles[1], p.targets[0], order[1]),
              (std::vector<std::string>{bobc.u8string(), (f.path() / "src" / "app.bob").u8string(), "-o", (releaseOut / "app.exe").u8string(),
                                        "--module-path=" + releaseOut.u8string(), "--module-path=" + lib.u8string(), "-O2", "--contracts=off"}));
    const auto mainArgs = [&](std::size_t target) {
        bob::BuildUnit main{bob::Unit{p.targets[target].main, "", "", {}}, true};
        std::vector<std::string> args = bob::bobcCommand(p, bobc, p.profiles[0], p.targets[target], main);
        return std::vector<std::string>(args.begin() + 2, args.end());   // past bobc and the input
    };
    EXPECT_EQ(mainArgs(1), (std::vector<std::string>{"-o", (debugOut / "gui.exe").u8string(), "--subsystem=windows",
                                                     "--module-path=" + debugOut.u8string(), "--module-path=" + lib.u8string(), "-O0"}));
    EXPECT_EQ(mainArgs(2)[1], (debugOut / "boot.efi").u8string());
    EXPECT_EQ(mainArgs(2)[2], "--profile=uefi");
    EXPECT_EQ(mainArgs(3), (std::vector<std::string>{"-o", (debugOut / "kernel.exe").u8string(), "--profile=freestanding", "--entry=kernelStart",
                                                     "--module-path=" + debugOut.u8string(), "--module-path=" + lib.u8string(), "-O0", "--cpu=v2"}));
    EXPECT_EQ(mainArgs(4)[2], "--dll");
    EXPECT_EQ(mainArgs(5)[2], "--dll=bob");
    // An imported module that is a bobdll target of its own is built as that DLL, for programs that run on Windows.
    bob::Project dll = p;
    dll.targets[5].name = "geometry";
    EXPECT_EQ(bob::unitOutput(dll, dll.profiles[0], dll.targets[0], order[0]), debugOut / "geometry.dll");
    EXPECT_EQ(bob::bobcCommand(dll, bobc, dll.profiles[0], dll.targets[0], order[0]),
              bob::bobcCommand(dll, bobc, dll.profiles[0], dll.targets[5], bob::BuildUnit{order[0].unit, true}));
    EXPECT_EQ(bob::unitOutput(dll, dll.profiles[0], dll.targets[3], order[0]), debugOut / "geometry.lib") << "a freestanding image";
    EXPECT_EQ(bob::unitOutput(p, p.profiles[0], p.targets[0], order[0]), debugOut / "geometry.lib") << "geob is not what it imports";
    // Modules are compiled the same for every kind (no --profile, --entry or --subsystem).
    ASSERT_TRUE(bob::buildOrder(p, p.targets[3], order, error)) << error;
    const std::vector<std::string> moduleArgs = bob::bobcCommand(p, bobc, p.profiles[0], p.targets[3], order[0]);
    EXPECT_EQ(std::count_if(moduleArgs.begin(), moduleArgs.end(), [](const std::string& a) { return a.rfind("--profile", 0) == 0 || a.rfind("--entry", 0) == 0; }), 0);
}

TEST(BobProject, BobcIsFoundInBobJson5ThenTheBobRootThenPath) {
    TempFolder f;
    f.write("root/out/build/x64-debug/bin/bobc.exe", "");
    bob::Project p;
    p.folder = f.path();
    std::string looked;
    EXPECT_EQ(bob::findBobc(p, f.path() / "root", looked), f.path() / "root" / "out" / "build" / "x64-debug" / "bin" / "bobc.exe");
    EXPECT_NE(looked.find("x64-release"), std::string::npos) << "the release build is looked for first";
    p.bobc = f.path() / "mine.exe";
    EXPECT_EQ(bob::findBobc(p, f.path() / "root", looked), f.path() / "mine.exe");
    EXPECT_NE(looked.find("bob.json5"), std::string::npos);
}

// ---- bobc's output ----

TEST(BobOutputParser, ReadsRealBobcOutput) {
    std::vector<Diagnostic> d = parseFixture("syntaxError.txt", "C:/work");
    ASSERT_EQ(d.size(), 2u);
    EXPECT_EQ(d[0].file, fs::path("D:\\code\\bob\\tests\\programs\\syntaxError.bob"));
    EXPECT_EQ(d[0].line, 4u);
    EXPECT_EQ(d[0].column, 34u);
    EXPECT_EQ(d[0].severity, Severity::Error);
    EXPECT_EQ(d[0].code, "parse.expected");
    EXPECT_EQ(d[0].message, "expected an expression, found ';'");
    EXPECT_EQ(d[0].tool, "bobc");
    EXPECT_EQ(d[1].code, "parse.expectedSemicolon");
    EXPECT_EQ(d[1].line, 7u);

    d = parseFixture("setterFix.txt", "C:/work");   // relative paths: bobc ran in the folder
    ASSERT_EQ(d.size(), 2u);
    EXPECT_EQ(d[0].file, fs::path("C:\\work\\setter.bob"));
    EXPECT_EQ(d[0].code, "sema.setterSyntax");
    EXPECT_EQ(d[0].message.rfind("write the setter as 'count := ", 0), 0u) << d[0].message;
    ASSERT_EQ(d[0].fixes.size(), 1u);
    EXPECT_EQ(d[0].fixes[0].replace, "count:");
    EXPECT_EQ(d[0].fixes[0].with, "count :=");
    EXPECT_TRUE(d[1].fixes.empty());
    EXPECT_EQ(d[1].message, "undeclared identifier 'undefinedThing'");

    d = parseFixture("lintWarning.txt", "C:/work");
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0].severity, Severity::Warning);
    EXPECT_EQ(d[0].code, "lint.conditionParentheses");

    d = parseFixture("importNotFound.txt", "C:/work");
    ASSERT_EQ(d.size(), 2u);
    EXPECT_EQ(d[0].code, "sema.importNotFound");
    EXPECT_EQ(d[0].file, fs::path("C:\\work\\src\\hello.bob"));

    d = parseFixture("notYet.txt", "C:/work");
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0].code, "sema.noMain");

    d = parseFixture("driverError.txt", "C:/work");
    ASSERT_EQ(d.size(), 1u);
    EXPECT_TRUE(d[0].file.empty());
    EXPECT_EQ(d[0].message, "input file 'missing.bob' not found");
}

// bobc --diagnostics=json (bobc ran in the fixtures folder, on setter.bob there): ranges, and fixes with what they replace
// read from the file.
TEST(BobOutputParser, ReadsBobcsJsonDiagnosticsWithRangedFixes) {
    std::vector<Diagnostic> d = parseFixture("setterFix.json.txt", BOB_FIXTURES);
    ASSERT_EQ(d.size(), 2u);
    EXPECT_EQ(d[0].file, (fs::path(BOB_FIXTURES) / "setter.bob").lexically_normal().make_preferred());
    EXPECT_EQ(d[0].line, 6u);
    EXPECT_EQ(d[0].column, 11u);
    EXPECT_EQ(d[0].code, "sema.setterSyntax");
    EXPECT_EQ(d[0].severity, Severity::Error);
    EXPECT_EQ(d[0].tool, "bobc");
    ASSERT_EQ(d[0].fixes.size(), 1u);
    EXPECT_TRUE(d[0].fixes[0].hasRange());
    EXPECT_EQ(d[0].fixes[0].replace, "count:");
    EXPECT_EQ(d[0].fixes[0].with, "count :=");
    EXPECT_EQ(d[0].fixes[0].line, 6u);
    EXPECT_EQ(d[0].fixes[0].column, 11u);
    EXPECT_EQ(d[0].fixes[0].endColumn, 17u);
    EXPECT_EQ(d[1].message, "undeclared identifier 'undefinedThing'");
    EXPECT_TRUE(d[1].fixes.empty());
}

TEST(BobOutputParser, TextInARangeCountsColumnsInCodePoints) {
    const std::string text = "ab\n\xC3\xA9t\xF0\x9F\x98\x80x\r\nend";
    EXPECT_EQ(textInRange(text, BobRange{2, 2, 2, 4}), "t\xF0\x9F\x98\x80");
    EXPECT_EQ(textInRange(text, BobRange{2, 5, 3, 2}), "\r\ne");
    EXPECT_EQ(textInRange(text, BobRange{4, 1, 4, 2}), "");   // no such line
}

// ---- Create bob.json5 ----

TEST(BobProject, ADraftForAFolderOfBobFilesHasATargetPerProgramAndItsModuleFolders) {
    TempFolder f;
    EXPECT_FALSE(bob::hasSourcesWithoutProject(f.path()));
    f.write("hello.bob", program("hello", {"greet"}));
    f.write("tools/dump.bob", program("dump"));
    f.write("tools/other.bob", program("hello"));   // a second program named hello
    f.write("lib/greet.bob", module("greet"));
    f.write("lib/deep/core.bob", module("core"));
    f.write("out/debug/stale.bob", program("stale"));   // build output: skipped
    f.write("notes.bob", "{ x := 1; }\n");               // a fragment: no target
    EXPECT_TRUE(bob::hasSourcesWithoutProject(f.path()));
    const std::string draft = bob::draftProject(f.path());
    bob::Project p;
    std::vector<std::string> errors;
    ASSERT_TRUE(bob::parseProject(draft, f.path(), p, errors)) << draft << (errors.empty() ? "" : errors.front());
    std::vector<std::string> targets;
    for (const bob::Target& t : p.targets) {
        targets.push_back(t.name + "=" + t.main.lexically_relative(f.path()).generic_u8string());
    }
    EXPECT_EQ(targets, (std::vector<std::string>{"hello=hello.bob", "dump=tools/dump.bob", "hello-2=tools/other.bob"})) << draft;
    ASSERT_EQ(p.moduleFolders.size(), 2u) << draft;
    EXPECT_EQ(p.moduleFolders[0], (f.path() / "lib").lexically_normal());
    EXPECT_EQ(p.moduleFolders[1], (f.path() / "lib" / "deep").lexically_normal());
    EXPECT_EQ(p.profiles.size(), 2u);
    f.write("bob.json5", draft);
    EXPECT_FALSE(bob::hasSourcesWithoutProject(f.path()));
}

// ---- the backend ----

TEST(BobBackendTest, DetectedAfterCMakeWithProfilesAsChoicesAndTargetsFromBobJson5) {
    TempFolder f;
    f.write("bob.json5", R"({ targets: [{ name: "app", main: "app.bob" }, { name: "geo", main: "geo.bob", kind: "lib" }] })");
    std::shared_ptr<Backend> backend = detectBackend(f.path());
    ASSERT_NE(backend, nullptr);
    EXPECT_EQ(backend->kind(), "bob");
    EXPECT_EQ(backend->choices(), (std::vector<Choice>{{"debug", "debug"}, {"release", "release"}}));
    EXPECT_FALSE(backend->needsConfigure("debug"));
    EXPECT_TRUE(backend->configureCommand("debug").empty());
    backend->watch("release");
    const std::vector<TargetInfo> targets = backend->targets();
    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets[0].name, "app");
    EXPECT_EQ(targets[0].kind, "application");
    EXPECT_EQ(fs::u8path(targets[0].artifact), (f.path() / "out" / "release" / "app.exe").lexically_normal());
    EXPECT_EQ(targets[1].kind, "library");
    EXPECT_EQ(backend->outputOf("debug", "app"), (f.path() / "out" / "debug" / "app.exe").lexically_normal());

    // CMake wins when both are there.
    f.write("CMakeLists.txt", "project(x)\n");
    EXPECT_EQ(detectBackend(f.path())->kind(), "cmake");

    // A broken bob.json5: no choices, and the problem says why.
    fs::remove(f.path() / "CMakeLists.txt");
    f.write("bob.json5", "{ targets: [] }");
    backend = detectBackend(f.path());
    EXPECT_TRUE(backend->choices().empty());
    EXPECT_NE(backend->problem().find("targets must list at least one target"), std::string::npos);
}

TEST(BobBackendTest, BuildStepsCompileModulesFirstSkipWhatIsUpToDateAndCleanRemovesTheOutputs) {
    TempFolder f;
    f.write("bob.json5", R"({ bobc: "bobc.exe", modules: ["lib"], targets: [{ name: "app", main: "app.bob" }, { name: "tool", main: "tool.bob" }] })");
    f.write("app.bob", program("app", {"shapes"}));
    f.write("tool.bob", program("tool", {"geometry"}));
    f.write("lib/shapes.bob", module("shapes", {"geometry"}));
    f.write("lib/geometry.bob", module("geometry"));
    f.write("bobc.exe", "");
    BobBackend backend(f.path());
    ASSERT_TRUE(backend.projectOk());
    Environment env;
    std::string error;
    ASSERT_TRUE(backend.prepare("debug", env, [](const std::string&) {}, error)) << error;
    const auto inputs = [&](Action action, const std::string& target) {
        std::vector<BuildStep> steps;
        std::string stepError;
        EXPECT_TRUE(backend.buildSteps("debug", action, target, steps, stepError)) << stepError;
        std::vector<std::string> files;
        for (const BuildStep& s : steps) {
            files.push_back(s.command.size() > 1 ? fs::u8path(s.command[1]).filename().u8string() : std::string("(work)"));
        }
        return files;
    };
    // Everything, each module once (both targets need geometry).
    EXPECT_EQ(inputs(Action::Build, ""), (std::vector<std::string>{"geometry.bob", "shapes.bob", "app.bob", "tool.bob"}));
    EXPECT_EQ(inputs(Action::Build, "tool"), (std::vector<std::string>{"geometry.bob", "tool.bob"}));

    // Outputs newer than their sources: nothing to do. A changed module: it, what imports it, and the programs.
    const fs::path out = f.path() / "out" / "debug";
    ASSERT_TRUE(fs::exists(out)) << "the output folder is made for the run";
    const auto later = fs::file_time_type::clock::now() + std::chrono::seconds(10);
    for (const char* name : {"geometry.lib", "geometry.bobi", "shapes.lib", "shapes.bobi", "app.exe", "tool.exe"}) {
        std::ofstream(out / name) << "x";
        fs::last_write_time(out / name, later);
    }
    EXPECT_TRUE(inputs(Action::Build, "").empty());
    EXPECT_EQ(inputs(Action::Rebuild, "app"), (std::vector<std::string>{"geometry.bob", "shapes.bob", "app.bob"}));
    fs::last_write_time(f.path() / "lib" / "shapes.bob", later + std::chrono::seconds(10));
    EXPECT_EQ(inputs(Action::Build, ""), (std::vector<std::string>{"shapes.bob", "app.bob"}));

    // Clean: the files the build writes, nothing else.
    std::ofstream(out / "notes.txt") << "mine";
    std::vector<BuildStep> steps;
    ASSERT_TRUE(backend.buildSteps("debug", Action::Clean, "", steps, error)) << error;
    ASSERT_EQ(steps.size(), 1u);
    std::string said;
    ASSERT_TRUE(steps[0].work([&](const std::string& s) { said = s; }, error)) << error;
    EXPECT_EQ(said, "Removed 6 files.");
    EXPECT_FALSE(fs::exists(out / "shapes.bobi"));
    EXPECT_TRUE(fs::exists(out / "notes.txt"));

    // A target whose module can't be found: the plan fails with bobc's kind of message.
    f.write("tool.bob", program("tool", {"missing"}));
    steps.clear();
    EXPECT_FALSE(backend.buildSteps("debug", Action::Build, "tool", steps, error));
    EXPECT_NE(error.find("can't find module 'missing'"), std::string::npos) << error;
}

// Start Debugging's build: -g is added and said when the profile has none, and what was built without it is built again.
TEST(BobBackendTest, ABuildForDebuggingHasDebugInformation) {
    TempFolder f;
    f.write("bob.json5", R"({ bobc: "bobc.exe", profiles: { plain: { flags: ["-O0"] }, info: { flags: ["-O0", "-g"] } },
                              targets: [{ name: "app", main: "app.bob" }] })");
    f.write("app.bob", program("app"));
    f.write("bobc.exe", "");
    BobBackend backend(f.path());
    Environment env;
    std::string error;
    ASSERT_TRUE(backend.prepare("plain", env, [](const std::string&) {}, error)) << error;
    const auto steps = [&](const char* profile, bool debug) {
        std::vector<BuildStep> out;
        backend.debugNextBuild(debug);
        EXPECT_TRUE(backend.buildSteps(profile, Action::Build, "app", out, error)) << error;
        return out;
    };
    const auto flagsG = [](const BuildStep& s) { return std::count(s.command.begin(), s.command.end(), "-g"); };
    std::vector<BuildStep> plan = steps("plain", false);
    ASSERT_EQ(plan.size(), 1u);
    EXPECT_EQ(flagsG(plan[0]), 0);
    EXPECT_EQ(plan[0].note, "");
    plan = steps("plain", true);
    ASSERT_EQ(plan.size(), 1u);
    EXPECT_EQ(flagsG(plan[0]), 1);
    EXPECT_NE(plan[0].note.find("profile 'plain' has no -g"), std::string::npos) << plan[0].note;
    plan = steps("info", true);
    ASSERT_EQ(plan.size(), 1u);
    EXPECT_EQ(flagsG(plan[0]), 1);
    EXPECT_EQ(plan[0].note, "");

    // Up to date, but without debug information; then with it (an image names its PDB).
    const fs::path exe = f.path() / "out" / "plain" / "app.exe";
    const auto built = [&](const std::string& text) {
        std::ofstream(exe, std::ios::binary) << text;
        fs::last_write_time(exe, fs::file_time_type::clock::now() + std::chrono::seconds(10));
    };
    built("MZ");
    EXPECT_TRUE(steps("plain", false).empty());
    EXPECT_EQ(steps("plain", true).size(), 1u);
    EXPECT_TRUE(steps("plain", false).empty()) << "for one build only";
    built(std::string((1u << 20) - 2, 'x') + "RSDS app.pdb");
    EXPECT_TRUE(steps("plain", true).empty());
}

// system: "linux": bobc's Linux options, a folder of its own for what is built, and no -g for a bobc that refuses it there.
TEST(BobBackendTest, ATargetForLinuxHasItsOwnModulesAndOptions) {
    TempFolder f;
    f.write("bob.json5", R"({ bobc: "bobc.exe", modules: ["lib"], targets: [
        { name: "app", main: "app.bob" },
        { name: "app-linux", main: "app.bob", system: "linux" },
        { name: "shapes", main: "lib/shapes.bob", kind: "lib", system: "linux" },
    ] })");
    f.write("app.bob", program("app", {"shapes"}));
    f.write("lib/shapes.bob", module("shapes"));
    f.write("bobc.exe", "");
    BobBackend backend(f.path());
    Environment env;
    std::string error;
    ASSERT_TRUE(backend.prepare("debug", env, [](const std::string&) {}, error)) << error;
    const auto steps = [&](const char* target, bool debug = false) {
        std::vector<BuildStep> out;
        backend.debugNextBuild(debug);
        EXPECT_TRUE(backend.buildSteps("debug", Action::Build, target, out, error)) << error;
        return out;
    };
    std::vector<BuildStep> none;
    EXPECT_FALSE(backend.buildSteps("debug", Action::Build, "app-linux", none, error));
    EXPECT_NE(error.find("libbobrt.a"), std::string::npos) << error;
    EXPECT_NE(error.find("linuxRuntime"), std::string::npos) << error;

    f.write("libbobrt.a", "");   // beside bobc
    std::vector<BuildStep> plan = steps("app-linux", true);
    ASSERT_EQ(plan.size(), 2u);
    const fs::path out = f.path() / "out" / "debug" / "linux";
    const auto has = [](const BuildStep& s, const std::string& arg) { return std::count(s.command.begin(), s.command.end(), arg) == 1; };
    for (const BuildStep& step : plan) {
        EXPECT_TRUE(has(step, "--target=linux"));
        EXPECT_TRUE(has(step, "--runtime-dir=" + f.path().u8string()));
        EXPECT_TRUE(has(step, "--module-path=" + out.u8string()));
        EXPECT_FALSE(has(step, "-g"));
        EXPECT_TRUE(has(step, "-O0"));
        EXPECT_EQ(step.note, "");
    }
    EXPECT_TRUE(has(plan[0], (out / "libshapes.a").u8string()));
    EXPECT_TRUE(has(plan[1], (out / "app-linux").u8string()));
    // A bobc that has it: its runtime has the debuggers' script beside it.
    f.write("bobDebug.py", "");
    for (const BuildStep& step : steps("app-linux", true)) {
        EXPECT_TRUE(has(step, "-g"));
    }
    EXPECT_EQ(backend.outputOf("debug", "app-linux"), out / "app-linux");
    EXPECT_EQ(backend.outputOf("debug", "shapes"), out / "libshapes.a");
    for (const BuildStep& step : steps("app")) {
        EXPECT_FALSE(has(step, "--target=linux"));
        EXPECT_TRUE(has(step, "-g"));
    }
    EXPECT_EQ(steps("").size(), 4u) << "shapes for each system, and the two programs";

    const auto later = fs::file_time_type::clock::now() + std::chrono::seconds(10);
    for (const char* name : {"libshapes.a", "shapes.bobi", "app-linux"}) {
        std::ofstream(out / name) << "x .debug_info gdb.inlined-script.bobDebug";
        fs::last_write_time(out / name, later);
    }
    EXPECT_TRUE(steps("app-linux", true).empty());
    std::ofstream(out / "app-linux") << "x .debug_info";   // built by a bobc that had no -g for Linux
    fs::last_write_time(out / "app-linux", later);
    EXPECT_EQ(steps("app-linux", true).size(), 1u);
    EXPECT_TRUE(steps("app-linux").empty());
    EXPECT_EQ(steps("app").size(), 2u);

    bob::Project p;
    std::vector<std::string> errors;
    EXPECT_FALSE(bob::parseProject(R"({ targets: [{ name: "a", main: "a.bob", system: "amiga" }, { name: "b", main: "b.bob", system: "linux", kind: "dll" }] })", f.path(), p, errors));
    ASSERT_EQ(errors.size(), 2u);
    EXPECT_NE(errors[0].find("target 'a' has system 'amiga'"), std::string::npos) << errors[0];
    EXPECT_NE(errors[1].find("for Linux there are only exe and lib"), std::string::npos) << errors[1];
}

TEST(BobBackendTest, AFolderOfBobFilesWithoutBobJson5SaysSo) {
    TempFolder f;
    f.write("hello.bob", program("hello"));
    BuildSession session;
    session.setFolder(f.path());
    EXPECT_TRUE(session.bobSourcesWithoutProject());
    std::string error;
    EXPECT_FALSE(session.start(Action::Build, "", error));
    EXPECT_EQ(error, "the folder has .bob files but no bob.json5 (Create bob.json5 in the Build panel writes one)");
}

// A real build with bobc (skipped without one): an error in the module stops before the program; fixed, the module
// builds first, then the program, which runs.
TEST(BobBackendTest, ARealBuildOfAModuleAndAProgram) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no built bobc under " << BOB_TEST_ROOT;
    }
    TempFolder f;
    f.write("bob.json5", "{ bobc: " + std::string("\"") + bobc.generic_u8string() + "\", modules: [\"lib\"], targets: [{ name: \"hello\", main: \"hello.bob\" }] }");
    f.write("lib/greet.bob", "module greet, 1.0.0\n{\n    interface {\n        msg twice: (n: int64) -> int64 { return n * tw0; }\n    }\n}\n");
    f.write("hello.bob", "program hello, 0.1.0\nimport greet, 1.0;\n{\n    msg main: (args: array) -> int32 {\n"
                         "        Console printLine: \"twice 21 is \" + (greet twice: 21) printString;\n        return 0;\n    }\n}\n");
    BuildSession session;
    session.setFolder(f.path());
    ASSERT_EQ(session.selected(), "debug");
    std::string error;
    ASSERT_TRUE(session.start(Action::Build, "all", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(120)));
    Status status = session.status();
    EXPECT_FALSE(status.succeeded);
    std::vector<Diagnostic> problems = session.diagnostics();
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].file, (f.path() / "lib" / "greet.bob").lexically_normal());
    EXPECT_EQ(problems[0].line, 4u);
    EXPECT_EQ(problems[0].code, "sema.undeclared");
    EXPECT_EQ(problems[0].message, "undeclared identifier 'tw0'");
    std::size_t next = 0;
    std::string output;
    for (const std::string& line : session.output(0, next)) {
        output += line + "\n";
    }
    EXPECT_EQ(output.find("hello.exe"), std::string::npos) << "the program waits for its module\n" << output;

    f.write("lib/greet.bob", "module greet, 1.0.0\n{\n    interface {\n        msg twice: (n: int64) -> int64 { return n * 2; }\n    }\n}\n");
    ASSERT_TRUE(session.start(Action::Build, "all", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(120)));
    status = session.status();
    EXPECT_TRUE(status.succeeded) << status.summary;
    const fs::path exe = session.outputOf("hello");
    ASSERT_TRUE(fs::exists(exe)) << exe;
    EXPECT_TRUE(fs::exists(exe.parent_path() / "greet.lib"));
    EXPECT_TRUE(fs::exists(exe.parent_path() / "greet.bobi"));
    ProcessOptions run;
    run.args = {exe.u8string()};
    std::vector<std::string> lines;
    EXPECT_EQ(runAndCapture(run, lines, error), 0) << error;
    ASSERT_FALSE(lines.empty());
    EXPECT_EQ(lines[0], "twice 21 is 42");

    // Built again with nothing changed: nothing to do.
    ASSERT_TRUE(session.start(Action::Build, "all", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(60)));
    const std::size_t from = session.status().firstLine;
    output.clear();
    for (const std::string& line : session.output(from, next)) {
        output += line + "\n";
    }
    EXPECT_NE(output.find("Everything is up to date."), std::string::npos) << output;
}

TEST(BobProject, AUefiTargetRunsUnderQemuWithOvmfOrSaysWhatIsMissing) {
    TempFolder f;
    f.write("tools/qemu/qemu-system-x86_64.exe", "");
    bob::Project p;
    std::vector<std::string> errors;
    ASSERT_TRUE(bob::parseProject(R"({ qemu: "tools/qemu/qemu-system-x86_64.exe", targets: [{ name: "boot", main: "boot.bob", kind: "uefi" }] })",
                                  f.path(), p, errors));
    bob::UefiRun run;
    std::string error;
    EXPECT_FALSE(bob::planUefiRun(p, "debug", p.targets[0], {}, {}, run, error));
    EXPECT_NE(error.find("can't run boot: no OVMF firmware (edk2-x86_64-code.fd; looked in "), std::string::npos) << error;
    EXPECT_NE(error.find("Options > Build > bob"), std::string::npos) << error;
    EXPECT_EQ(error.find("no QEMU"), std::string::npos) << error;

    f.write("tools/qemu/share/edk2-x86_64-code.fd", "");   // beside QEMU, as its Windows installer puts it
    ASSERT_TRUE(bob::planUefiRun(p, "debug", p.targets[0], {}, {}, run, error)) << error;
    const fs::path out = (f.path() / "out" / "debug").lexically_normal();
    EXPECT_EQ(run.efi, out / "boot.efi");
    EXPECT_EQ(run.bootFile, out / "boot.esp" / "EFI" / "BOOT" / "BOOTX64.EFI");
    EXPECT_NE(std::find(run.args.begin(), run.args.end(), "format=raw,file=fat:rw:" + (out / "boot.esp").u8string()), run.args.end());
    EXPECT_NE(std::find(run.args.begin(), run.args.end(), "if=pflash,format=raw,readonly=on,file=" + run.ovmf.u8string()), run.args.end());

    // The IDE's option, when bob.json5 names none.
    f.write("fw/mine.fd", "");
    ASSERT_TRUE(bob::planUefiRun(p, "debug", p.targets[0], {}, f.path() / "fw" / "mine.fd", run, error)) << error;
    EXPECT_EQ(run.ovmf, f.path() / "fw" / "mine.fd");
}
