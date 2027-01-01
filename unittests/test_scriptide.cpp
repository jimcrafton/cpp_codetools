// The `codetools` module over the IDE's hosts (scripting/idehosts.h), here made up, and the snapshot of its API.

#include <scripting/idehosts.h>

#include "script_test_console.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <filesystem>
#include <string>
#include <thread>

using scripting::HostError;
using scripting::ScriptResult;

namespace {

class FakeIde : public scripting::DocumentHost, public scripting::CommandHost, public scripting::ProblemHost, public scripting::OutputHost,
                public scripting::BuildHost, public scripting::CMakeHost, public scripting::ClassHost, public scripting::SymbolHost, public scripting::GitHost, public scripting::ScriptUndoHost,
                public scripting::DesignerHost, public scripting::DebuggerHost, public scripting::CreateHost, public scripting::ProfileHost {
public:
    scripting::BuildState buildState() override {
        scripting::BuildState state;
        state.running = looks_ > 0;   // for that many looks
        looks_ -= looks_ > 0 ? 1 : 0;
        state.action = "Build";
        state.preset = "debug";
        state.succeeded = !state.running;
        state.summary = "Build succeeded";
        return state;
    }
    scripting::BuildSetup buildSetup() override {
        scripting::BuildSetup setup;
        setup.presets.push_back({"debug", "Debug", "C:\\out", "debug", "", "Ninja", false});
        setup.targets.push_back({"app", "executable", "application", "C:\\out\\app.exe"});
        return setup;
    }
    scripting::BuildLines buildOutput(std::size_t maxLines) override { return {"last " + std::to_string(maxLines), 0}; }
    bool waitForBuild(long long) override { throw HostError("a script waits in Python"); }
    void cancelBuild() override { looks_ = 0; }
    void selectBuild(const std::string& preset, const std::string& target) override { note("select " + preset + "/" + target); }
    void startBuild(const std::string& action, const std::string& preset, const std::string& target) override {
        note("start " + action + " " + preset + "/" + target);
        looks_ = target == "forever" ? 1000000 : 3;
    }
    std::string cmakeTarget(const std::string& name) override { return "{\"ok\":true,\"target\":\"" + name + "\",\"sources\":[]}"; }
    scripting::CMakeEditResult editCMake(const scripting::CMakeEdit& edit, bool dryRun) override {
        scripting::CMakeEditResult result;
        result.status = edit.item == "no.cpp" ? "refused" : "changed";
        result.reason = edit.item == "no.cpp" ? "it is listed by a glob" : "";
        result.applied = !dryRun && result.status == "changed";
        result.file = "C:\\work\\CMakeLists.txt";
        result.line = 4;
        note("cmake " + std::to_string(static_cast<int>(edit.kind)) + " " + edit.target + " " + edit.item + " " + edit.scope + (dryRun ? " dry" : ""));
        return result;
    }
    std::string findClasses(const std::string& filter, std::size_t) override { return "{\"ok\":true,\"classes\":[{\"name\":\"" + filter + "\"}]}"; }
    std::string classInfo(const std::string& name, bool) override { throw HostError("no class " + name); }
    std::string classRelations(const std::string&, std::size_t depth) override { return "{\"depth\":" + std::to_string(depth) + "}"; }
    scripting::ClassEditResult editClasses(const std::string& request, const std::string& who) override {
        note(who + " " + request);
        checkLooks_ = 2;
        return {7, "undo", {"Added it"}, {"a.h"}};
    }
    scripting::ClassChecks classChecks(unsigned long long id) override {
        scripting::ClassChecks checks;
        checks.running = --checkLooks_ > 0;
        checks.problems.push_back({"warning", "a.h", 1, 1, "", "id " + std::to_string(id), "", {}});
        return checks;
    }
    unsigned long long startReferences(const scripting::SymbolQuery& q) override {
        note("references " + q.path + ":" + std::to_string(q.line) + ":" + std::to_string(q.column) + " " + q.name);
        checkLooks_ = 3;
        return 21;
    }
    unsigned long long startRename(const scripting::SymbolQuery& q, const std::string& newName) override {
        note("rename " + q.path + " " + q.name + " " + newName);
        checkLooks_ = 3;
        return newName == "taken" ? 23 : 22;
    }
    bool symbolReady(unsigned long long) override { return --checkLooks_ <= 0; }
    unsigned long long startWorkspaceSymbols(const std::string& query, std::size_t limit) override {
        note("symbols " + query + " " + std::to_string(limit));
        checkLooks_ = 2;
        return 24;
    }
    unsigned long long startFileSearch(const scripting::TextSearch& s) override {
        note("search " + s.text + " in " + s.files + (s.matchCase ? " case" : "") + (s.wholeWord ? " word" : "") + (s.regex ? " regex" : "") +
             " " + std::to_string(s.limit));
        checkLooks_ = 2;
        return 25;
    }
    std::string answer(unsigned long long id) override {
        return "{\"ok\":true,\"name\":\"area\",\"count\":" + std::to_string(id) + "}";
    }
    unsigned long long startGit(const scripting::GitQuery& q) override {
        note("git " + std::to_string(static_cast<int>(q.kind)) + " " + q.path + (q.staged ? " staged" : "") + " " + std::to_string(q.count) + " " +
             std::to_string(q.line) + " " + q.message + (q.all ? " all" : ""));
        if (q.message == "none") {
            throw HostError("there is nothing to commit");
        }
        checkLooks_ = 2;
        return static_cast<unsigned long long>(q.kind);
    }
    bool gitReady(unsigned long long) override { return --checkLooks_ <= 0; }
    std::string gitAnswer(unsigned long long id) override {
        static const char* const answers[] = {"{\"ok\":true,\"branch\":\"main\"}", "{\"ok\":true,\"diff\":\"+a\",\"cut\":false}",
                                              "{\"ok\":true,\"commits\":[{\"subject\":\"One\"}]}", "{\"ok\":false,\"error\":\"no such line\"}",
                                              "{\"ok\":true,\"commit\":\"abc\"}"};
        return answers[id];
    }
    unsigned long long startProfileQuery(const scripting::ProfileQuery& q) override {
        const auto time = [](const std::optional<double>& value) { return value ? std::to_string(static_cast<int>(*value * 10)) : "-"; };
        note(q.kind == scripting::ProfileQuery::Kind::List ? std::string("profiles")
                                                           : "report " + q.profile + " " + q.function + " " + time(q.fromSeconds) + ".." + time(q.toSeconds) +
                                                                 (q.system ? " system " : " ") + std::to_string(q.rows));
        checkLooks_ = 2;
        return q.kind == scripting::ProfileQuery::Kind::List ? 0 : q.function == "none" ? 2 : 1;
    }
    bool profileReady(unsigned long long) override { return --checkLooks_ <= 0; }
    unsigned long long startProfiling(const scripting::ProfileStart& start) override {
        note("profile " + start.target + (start.anyway ? " anyway" : "") + (start.client ? " client" : ""));
        if (start.target == "debug") {
            throw HostError("this build isn't optimized");
        }
        recording_ = {7, "recording", true, false, "app.exe", "", ""};
        profileLooks_ = start.target == "long" ? 1000000 : 3;
        profileError_ = start.target == "broken" ? "the build did not succeed" : "";
        return 7;
    }
    void stopProfiling() override {
        note("stop profiling");
        profileLooks_ = 2;
    }
    scripting::ProfileRecording profileRecording(unsigned long long) override {
        if (recording_.running && --profileLooks_ <= 0) {
            recording_.running = false;
            recording_.state = profileError_.empty() ? "done" : "failed";
            recording_.profile = profileError_.empty() ? "new one" : "";
            recording_.error = profileError_;
        }
        return recording_;
    }
    std::string profileAnswer(unsigned long long id) override {
        static const char* const answers[] = {"{\"ok\":true,\"profiles\":[{\"name\":\"one\"}]}", "{\"ok\":true,\"samples\":9}", "{\"ok\":false,\"error\":\"no such function\"}"};
        return answers[id];
    }
    scripting::GitCommitPlan commitPlan(const std::string&, bool) override { return {}; }
    scripting::SymbolRenameResult applyRename(unsigned long long id, const std::string& who) override {
        if (id == 23) {
            throw HostError("there is already a 'taken' (a.h:3)");
        }
        checkLooks_ = 2;
        return {{7, who + ": Rename", {"Renamed area to size"}, {"a.h", "a.cpp"}}, {"in a macro"}};
    }
    void scriptStarting(const std::string& code) override { undo += "[" + code.substr(0, code.find('\n')) + "]"; }
    void scriptEdited(const scripting::FileEdit& edit) override { undo += " " + edit.path + (edit.created ? " (new)" : ""); }
    unsigned long long scriptEditedClasses() override {
        undo += " classes";
        return 8;
    }
    std::string undo;

    scripting::DiagramEditResult editDiagram(const std::string& path, const std::string& operations) override {
        note("diagram " + operations);
        return {{"Shape"}, {path, L"", L"x"}};
    }
    std::string designState(const scripting::DesignQuery& query) override {
        return "{\"ok\":true,\"path\":\"" + query.path + "\",\"only\":\"" + query.component + "\",\"all\":" + (query.allProperties ? "true" : "false") + "}";
    }
    std::string designClasses(const std::string&, const std::string& className) override { return "{\"class\":\"" + className + "\"}"; }
    scripting::DesignEditResult editDesign(const std::string& path, const std::string& operations, const std::string& description,
                                           const std::string& who) override {
        if (operations == "[]") {
            throw HostError("operations must be a non-empty list");
        }
        note(who + ": " + description + " " + operations);
        return {path, who, {"okButton"}, {"form.newui", L"", L"x"}};
    }
    scripting::DesignWireResult wireDesign(const scripting::DesignWiring& w) override {
        note("wire " + w.component + "." + w.delegate + " " + w.handler + (w.reuse ? " reuse" : ""));
        return {w.path, "onOkClick", "c@C.onOkClick", {"Form.h", L"", L"x"}, {"form.newui", L"", L"x"}};
    }
    scripting::DesignControllerResult createDesignController(const std::string& path, const std::string& className, const std::string&) override {
        scripting::DesignControllerResult result{path, "form", className == "New", {className + ".h", L"", L"x"}, {"form.newui", L"", L"x"}};
        result.header.created = result.created;
        return result;
    }
    scripting::DesignFiles designFiles(const std::string&, const std::string&) override { return {}; }

    void startDebugging(const scripting::DebugStart& start) override {
        note("debug " + start.exe + " " + start.arguments);
        debugLooks_ = start.arguments == "forever" ? 1000000 : 3;
        debugStartError_ = start.arguments == "broken" ? "not started, the build did not succeed" : "";
    }
    std::string debugStartError() override { return debugStartError_; }
    std::string debugCommand(const std::string& name, const std::string& arguments) override {
        if (name != "debug_status") {
            note(name + " " + arguments);
        }
        if (name == "debug_evaluate") {
            throw HostError("no symbol x");
        }
        if (name == "debug_run_to") {
            debugLooks_ = 2;
            return R"({"state":"running","temporaryBreakpointId":9})";
        }
        if (name == "debug_continue" || name == "debug_step_over") {
            debugLooks_ = 2;
        }
        if (name == "debug_set_breakpoint") {
            return R"({"ok":true,"id":4})";
        }
        if (name == "debug_read_memory") {
            return R"({"dump":"0000000000001000 41 42                                            |AB|\n"})";
        }
        if (name == "debug_registers") {
            return R"({"registers":[{"name":"rax","value":"0x10"}]})";
        }
        const bool moving = debugLooks_ > 0;
        debugLooks_ -= moving ? 1 : 0;
        return std::string("{\"ok\":true,\"state\":\"") + (moving ? "running" : "paused") + "\"" + debugError + "}";
    }
    std::string debugError;

    std::vector<scripting::DocumentInfo> documents() override {
        return {{"C:\\work\\a.txt", false, false, false}, {"C:\\work\\b.txt", true, true, false}};
    }
    scripting::DocumentInfo open(const std::string& path, std::size_t line, std::size_t column) override {
        note("open " + path + " " + std::to_string(line) + ":" + std::to_string(column));
        return {path, true, false, false};
    }
    scripting::DocumentFormat format(const std::string& path, std::optional<std::pair<std::size_t, std::size_t>> lines) override {
        scripting::DocumentFormat format;
        format.plan = [this, path, lines]() { note("format " + path + (lines ? " " + std::to_string(lines->first) + "-" + std::to_string(lines->second) : "")); };
        format.apply = []() {
            scripting::DocumentEditResult result;
            result.replacements = 2;
            return result;
        };
        return format;
    }
    scripting::DocumentLines read(const std::string&, long long startLine, std::optional<long long> endLine, bool) override {
        note("read " + std::to_string(startLine) + ".." + (endLine ? std::to_string(*endLine) : "end"));
        return {2, 1, 2, false, "caf\xC3\xA9\n"};
    }
    scripting::DocumentEditResult edit(const std::string& path, const scripting::DocumentEdit& edit) override {
        if (edit.oldText == std::string("missing")) {
            throw HostError("oldText was not found");
        }
        note("edit " + path + (edit.oldText ? " " + *edit.oldText + (edit.replaceAll ? " all" : "")
                                            : " " + std::to_string(edit.line) + ":" + std::to_string(edit.column) + "-" +
                                                  std::to_string(*edit.endLine) + ":" + std::to_string(*edit.endColumn)) + " -> " + edit.newText);
        scripting::DocumentEditResult result;
        result.replacements = 3;
        return result;
    }
    std::string save(const std::string& path) override {
        note("save " + path);
        return "C:\\work\\named.txt";
    }
    void close(const std::string& path, bool discard) override { note("close " + path + (discard ? " discard" : "")); }
    std::vector<scripting::CommandInfo> commands() override { return {{"file.save", true, true}, {"build.cancel", false, true}}; }
    std::optional<scripting::CommandInfo> findCommand(const std::string&) override { return std::nullopt; }
    void runCommand(const std::string& id) override { note("run " + id); }
    std::vector<scripting::Problem> problems(std::size_t, bool notes) override {
        return {{notes ? "note" : "error", "C:\\work\\a.cpp", 3, 7, "C2065", "undeclared", "compiler", {{"a", "b"}}}};
    }
    std::string output(std::size_t maxChars) override { return "tail " + std::to_string(maxChars); }

    scripting::CreateResult newFile(const scripting::NewFileSpec& spec, bool dryRun) override {
        note("new file " + spec.path + " " + spec.kind + ">" + spec.target);
        scripting::CreateResult result = created(spec.path, dryRun);
        result.target = spec.target;
        return result;
    }
    scripting::CreateResult addTarget(const scripting::NewTargetSpec& spec, bool dryRun, bool yes) override {
        std::string all;
        for (const std::string& item : spec.sources) {
            all += " " + item;
        }
        for (const std::string& item : spec.links) {
            all += " -> " + item;
        }
        note("add " + spec.kind + " " + spec.name + " in " + spec.folder + all);
        const bool asks = spec.kind == "googletest";
        scripting::CreateResult result = created(spec.name + "/main.cpp", dryRun || (asks && !yes));
        result.question = asks ? "Download GoogleTest?" : "";
        return result;
    }
    std::vector<scripting::ProjectTemplateInfo> templates() override {
        return {{"console", "Console app", "A program", {{"tests", "Add tests"}}, {{"newui", "newui folder", "C:\\newui"}}}};
    }
    scripting::CreateResult newProject(const scripting::NewProjectSpec& spec, bool dryRun) override {
        std::string all;
        for (const auto& [id, on] : spec.options) {
            all += " " + id + (on ? "=on" : "=off");
        }
        for (const auto& [id, value] : spec.fields) {
            all += " " + id + "=" + value;
        }
        note("project " + spec.projectTemplate + " " + spec.name + " in " + spec.folder + all + (spec.open ? " open" : "") + (spec.configure ? " configure" : ""));
        scripting::CreateResult result = created(spec.name + "/main.cpp", dryRun);
        result.folder = spec.folder + "\\" + spec.name;
        return result;
    }

    std::string log;
    bool alwaysOnMain = true;

private:
    // One new file and one edit.
    static scripting::CreateResult created(const std::string& path, bool dryRun) {
        scripting::CreateResult result;
        result.applied = !dryRun;
        result.summary = "Created " + path;
        scripting::FileEdit made{path, L"", L"x"};
        made.created = true;
        result.files = {made, {"CMakeLists.txt", L"", L"x"}};
        return result;
    }
    void note(const std::string& what) {
        log += what + "\n";
        alwaysOnMain = alwaysOnMain && std::this_thread::get_id() == main_;
    }
    std::thread::id main_ = std::this_thread::get_id();
    int looks_ = 0;
    int checkLooks_ = 0;
    int debugLooks_ = 0;
    std::string debugStartError_;
    scripting::ProfileRecording recording_;
    int profileLooks_ = 0;
    std::string profileError_;
};

class IdeModule : public ::testing::Test {
protected:
    void SetUp() override {
        console().run("import codetools");
        scripting::setIdeHosts({&ide_, &ide_, &ide_, &ide_, &ide_, &ide_, &ide_, &ide_, &ide_, &ide_, nullptr, &ide_, &ide_, &ide_, nullptr, &ide_});
    }
    void TearDown() override { scripting::setIdeHosts({}); }

    std::string output(const std::string& code) {
        const ScriptResult result = console().run(code);
        EXPECT_TRUE(result.ok) << result.error;
        return result.output;
    }

    FakeIde ide_;
};

}  // namespace

TEST_F(IdeModule, OpensReadsEditsAndSavesADocument) {
    EXPECT_EQ(output("import pathlib\n"
                     "d = codetools.open(pathlib.PureWindowsPath('C:/work/b.txt'), line=4)\n"
                     "print(d.path, d.dirty, d.active)\n"
                     "print(d.text == 'caf\\u00e9\\n', d.lines(2, 3) != '')\n"
                     "print(d.replace('x', 'y', all=True))\n"
                     "d.replace_range(1, 2, 3, 4, 'new')\n"
                     "d.save()\n"
                     "print(d.path)\n"
                     "d.close(discard=True)\n"),
              "C:\\work\\b.txt True True\nTrue True\n3\nC:\\work\\named.txt\n");
    EXPECT_EQ(ide_.log, "open C:\\work\\b.txt 4:1\nread 1..end\nread 2..3\nedit C:\\work\\b.txt x all -> y\n"
                        "edit C:\\work\\b.txt 1:2-3:4 -> new\nsave C:\\work\\b.txt\nclose C:\\work\\named.txt discard\n");
}

TEST_F(IdeModule, ListsDocumentsCommandsProblemsAndOutput) {
    EXPECT_EQ(output("print(codetools.documents())\nprint(codetools.active_document())"),
              "[<codetools.Document C:\\work\\a.txt>, <codetools.Document C:\\work\\b.txt>]\n<codetools.Document C:\\work\\b.txt>\n");
    EXPECT_EQ(output("print([(c.id, c.enabled) for c in codetools.commands()])\ncodetools.run_command('file.save')"),
              "[('file.save', True), ('build.cancel', False)]\n");
    EXPECT_EQ(ide_.log, "run file.save\n");
    EXPECT_EQ(output("p = codetools.problems()[0]\nprint(p, p.line, p.column, p.fixes[0].new)"),
              "<codetools.Problem C:\\work\\a.cpp:3: error C2065: undeclared> 3 7 b\n");
    EXPECT_EQ(output("codetools.problems(notes=True)[0].severity"), "'note'\n");
    EXPECT_EQ(output("codetools.output(max_chars=5)"), "'tail 5'\n");
}

TEST_F(IdeModule, FormatsAFileOrSomeOfItsLines) {
    EXPECT_EQ(output("print(codetools.format('C:/work/a.cpp'), codetools.format('C:/work/a.cpp', 4), codetools.format('C:/work/a.cpp', lines=(2, 9)))"), "2 2 2\n");
    EXPECT_EQ(ide_.log, "format C:/work/a.cpp\nformat C:/work/a.cpp 4-4\nformat C:/work/a.cpp 2-9\n");
}

TEST_F(IdeModule, AFailedOperationRaisesError) {
    EXPECT_EQ(output("try:\n    codetools.open('C:/x').replace('missing', '')\nexcept codetools.Error as e:\n    print('caught', e)"),
              "caught oldText was not found\n");
    scripting::setIdeHosts({});
    const ScriptResult closed = console().run("codetools.documents()");
    EXPECT_FALSE(closed.ok);
    EXPECT_NE(closed.error.find("Error: the IDE is not available"), std::string::npos) << closed.error;
}

TEST_F(IdeModule, ABackgroundScriptsCallsRunOnTheMainThread) {
    MainQueue queue;
    console().setHost(&queue);
    ASSERT_TRUE(console().runInBackground("d = codetools.open('C:/x')\nd.replace('a', 'b')\ncodetools.run_command('file.save')\n"
                                          "try:\n    d.replace('missing', '')\nexcept codetools.Error:\n    print('raised')"));
    EXPECT_TRUE(queue.pumpUntil([&] { return queue.finished; }));
    EXPECT_TRUE(queue.result.ok) << queue.result.error;
    EXPECT_EQ(queue.result.output, "raised\n");
    EXPECT_TRUE(ide_.alwaysOnMain);
    EXPECT_NE(ide_.log.find("run file.save"), std::string::npos);
    EXPECT_TRUE(console().abort());
    console().setHost(nullptr);
}

TEST_F(IdeModule, BuildsAndWaitsAndEditsTheProject) {
    EXPECT_EQ(output("print(codetools.build('app'), codetools.build(wait=False).running, codetools.configure('debug').succeeded)"),
              "<codetools.BuildState debug: Build succeeded> True True\n");
    EXPECT_EQ(ide_.log, "start build /app\nstart build /\nstart configure debug/\n");
    EXPECT_EQ(output("codetools.build(target='forever', wait=False)\nprint(codetools.wait_for_build(timeout=0.1).running)\ncodetools.cancel_build()"), "True\n");
    EXPECT_EQ(output("print(codetools.build_state().action, codetools.presets(), codetools.targets()[0].artifact, codetools.build_output(5))"),
              "build [<codetools.Preset debug>] C:\\out\\app.exe last 5\n");
    ide_.log.clear();
    EXPECT_EQ(output("e = codetools.add_source('app', 'new.cpp')\nprint(e, e.applied)\nprint(codetools.add_link('app', 'zlib', 'public', dry_run=True).applied)\n"
                     "try:\n    codetools.remove_source('app', 'no.cpp')\nexcept codetools.Error as x:\n    print(x)\nprint(codetools.cmake_target('app'))"),
              "<codetools.CMakeEdit changed C:\\work\\CMakeLists.txt:4> True\nFalse\nit is listed by a glob\n{'target': 'app', 'sources': []}\n");
    EXPECT_EQ(ide_.log, "cmake 0 app new.cpp \ncmake 2 app zlib public dry\ncmake 1 app no.cpp \n");
}

TEST_F(IdeModule, ReadsAndEditsClasses) {
    EXPECT_EQ(output("print(codetools.find_classes('Shape'), codetools.class_relations('Shape', 2))\n"
                     "try:\n    codetools.class_info('Nope')\nexcept codetools.Error as x:\n    print(x)"),
              "{'classes': [{'name': 'Shape'}]} {'depth': 2}\nno class Nope\n");
    EXPECT_EQ(output("codetools.edit_classes([{'op': 'add_field', 'class': 'Shape'}])"),
              "{'operations': ['Added it'], 'files': ['a.h'], 'problems': [<codetools.Problem a.h:1: warning : id 8>], 'checks_running': False}\n");
    EXPECT_EQ(ide_.log, "Python {\"operations\": [{\"op\": \"add_field\", \"class\": \"Shape\"}]}\n");
}

TEST_F(IdeModule, EachRunTellsTheUndoItsEdits) {
    output("d = codetools.open('C:/x')\nd.replace('a', 'b')\ncodetools.add_source('app', 'new.cpp')\n"
           "codetools.add_source('app', 'new.cpp', dry_run=True)\ncodetools.edit_classes([])");
    output("d.replace('b', 'c')");
    EXPECT_EQ(ide_.undo, "[d = codetools.open('C:/x')] C:/x C:\\work\\CMakeLists.txt classes[d.replace('b', 'c')] C:/x");
}

TEST_F(IdeModule, ReadsAndChangesADesign) {
    EXPECT_EQ(output("import pathlib\nprint(codetools.designer_state('ok', path=pathlib.PurePosixPath('f.newui')), codetools.designer_classes('Button'))"),
              "{'path': 'f.newui', 'only': 'ok', 'all': False} {'class': 'Button'}\n");
    EXPECT_EQ(output("print(codetools.designer_edit([{'op': 'add', 'text': '\\U0001f600', 'x': 1.23456789}], 'add OK'))\n"
                     "print(codetools.designer_wire('okButton', 'onClick'), codetools.designer_create_controller('Old'),\n"
                     "      codetools.designer_create_controller('New'), codetools.edit_diagram('a.ctdiagram', [{'op': 'relayout'}]))\n"
                     "try:\n    codetools.designer_edit([], 'x')\nexcept codetools.Error as e:\n    print(e)"),
              "['okButton']\nonOkClick Old.h New.h ['Shape']\noperations must be a non-empty list\n");
    EXPECT_EQ(ide_.log, "Python: add OK [{\"op\": \"add\", \"text\": \"\xF0\x9F\x98\x80\", \"x\": 1.23456789}]\nwire okButton.onClick \n"
                        "diagram [{\"op\": \"relayout\"}]\n");
    const std::string told = ide_.undo.substr(ide_.undo.rfind(']') + 1);
    EXPECT_EQ(told, " form.newui Form.h form.newui form.newui New.h (new) form.newui a.ctdiagram") << ide_.undo;
}

TEST_F(IdeModule, ReadsProfiles) {
    EXPECT_EQ(output("import pathlib\nprint(codetools.profile_list()[0]['name'], codetools.profile_report())\n"
                     "codetools.profile_report(pathlib.PurePosixPath('a.ctprofile'), 'find', start=0.5, end=2, system=True, rows=5)\n"
                     "try:\n    codetools.profile_report(function='none')\nexcept codetools.Error as e:\n    print(e)"),
              "one {'samples': 9}\nno such function\n");
    EXPECT_EQ(ide_.log, "profiles\nreport   -..- 20\nreport a.ctprofile find 5..20 system 5\nreport  none -..- 20\n");
    EXPECT_TRUE(ide_.alwaysOnMain);
}

TEST_F(IdeModule, RecordsAProfile) {
    EXPECT_EQ(output("print(codetools.profile_state() == '', codetools.profile_start('app'), codetools.profile_state())\n"
                     "print(codetools.profile_start('long', anyway=True, wait=False) == '', codetools.profile_state(), codetools.profile_stop())\n"
                     "for name in ('debug', 'broken'):\n    try:\n        codetools.profile_start(name)\n    except codetools.Error as e:\n        print(e)\n"
                     "try:\n    codetools.profile_start('long', timeout=0.1)\nexcept codetools.Error as e:\n    print(e)"),
              "True new one done\nTrue recording new one\nthis build isn't optimized\nthe build did not succeed\nthe profile isn't made yet: recording\n");
    EXPECT_EQ(ide_.log, "profile app\nprofile long anyway\nstop profiling\nprofile debug\nprofile broken\nprofile long\n");
}

TEST_F(IdeModule, CreatesFilesAndTargets) {
    EXPECT_EQ(output("import pathlib\n"
                     "r = codetools.new_file(pathlib.PurePosixPath('src/a.cpp'), add_to_target='auto')\nprint(r, r.applied, r.created, r.changed, r.target)\n"
                     "print(codetools.new_file('b.h', 'header', dry_run=True))\n"
                     "print(codetools.add_target('static', 'core', 'libs', sources=['a.cpp', pathlib.PurePosixPath('b.cpp')], links=['zlib']))"),
              "<codetools.CreateResult Created src/a.cpp> True ['src/a.cpp'] ['CMakeLists.txt'] auto\n<codetools.CreateResult not applied>\n"
              "<codetools.CreateResult Created core/main.cpp>\n");
    EXPECT_EQ(ide_.log, "new file src/a.cpp >auto\nnew file b.h header>\nadd static core in libs a.cpp b.cpp -> zlib\n");
    EXPECT_EQ(ide_.undo.substr(ide_.undo.rfind(']') + 1), " src/a.cpp (new) CMakeLists.txt core/main.cpp (new) CMakeLists.txt")
        << "one run's step, without the dry run: " << ide_.undo;
}

TEST_F(IdeModule, ATargetsQuestionNeedsAnAnswer) {
    EXPECT_EQ(output("try:\n    codetools.add_target('googletest', 't')\nexcept codetools.Error as e:\n    print(e)\n"
                     "print(codetools.add_target('googletest', 't', answer=False).applied, codetools.add_target('googletest', 't', dry_run=True).question)\n"),
              "Download GoogleTest? (add_target(..., answer=True) says yes)\nFalse Download GoogleTest?\n");
    EXPECT_EQ(ide_.undo.find("main.cpp"), std::string::npos) << ide_.undo;
    EXPECT_EQ(output("codetools.add_target('googletest', 't', answer=True).applied"), "True\n");
}

TEST_F(IdeModule, MakesProjectsButNotForRunScript) {
    EXPECT_EQ(output("t = codetools.templates()[0]\nprint(t.id, t.name, t.options, t.fields)"), "console Console app {'tests': 'Add tests'} {'newui': 'C:\\\\newui'}\n");
    const std::string make = "codetools.new_project('console', 'app', 'C:/p', options={'tests': True}, fields={'newui': ''}, configure=False).folder";
    EXPECT_EQ(output(make), "'C:/p\\\\app'\n");
    EXPECT_EQ(ide_.log, "project console app in C:/p tests=on newui= open\n");
    ide_.log.clear();

    scripting::ScriptContext context;
    context.fromMcp = true;
    EXPECT_NE(console().run(make, context).error.find("run it yourself"), std::string::npos);
    EXPECT_NE(console().run("codetools._mcp = False\n" + make, context).error.find("run it yourself"), std::string::npos) << "nothing a script can set";
    EXPECT_NE(output("import threading\ndef other():\n    try:\n        " + make + "\n    except codetools.Error as e:\n        print(e)\n"
                     "t = threading.Thread(target=other); t.start(); t.join()").find("own thread"), std::string::npos);
    EXPECT_EQ(ide_.log, "");
}

TEST_F(IdeModule, DebugsAndWaitsForTheStops) {
    EXPECT_EQ(output("print(codetools.debug_set_breakpoint('a.cpp', 7, condition='i == 2'))\n"
                     "print(codetools.debug_start('C:/x.exe', 'a b'), codetools.debug_continue(timeout=0), codetools.debug_wait())\n"
                     "print(codetools.debug_run_to('a.cpp', 9), codetools.debug_registers(), codetools.debug_read_memory(4096, 2))\n"
                     "try:\n    codetools.debug_evaluate('x')\nexcept codetools.Error as e:\n    print(e)\n"
                     "try:\n    codetools.debug_start(args='broken')\nexcept codetools.Error as e:\n    print(e)"),
              "4\n{'state': 'paused'} {'state': 'running'} {'state': 'paused'}\n{'state': 'paused'} {'rax': 16} b'AB'\n"
              "no symbol x\nnot started, the build did not succeed\n");
    EXPECT_NE(ide_.log.find("debug_remove_breakpoint {\"id\": 9}"), std::string::npos) << ide_.log;
    EXPECT_NE(ide_.log.find("debug_read_memory {\"address\": \"0x1000\", \"length\": 2}"), std::string::npos) << ide_.log;
    ide_.debugError = ",\"error\":\"run control failed\"";
    EXPECT_EQ(output("try:\n    codetools.debug_step_over()\nexcept codetools.Error as e:\n    print(e)\nprint(codetools.debug_state()['error'])"),
              "run control failed\nrun control failed\n");
}

TEST_F(IdeModule, CancelStopsAScriptThatWaitsForTheDebugger) {
    MainQueue queue;
    console().setHost(&queue);
    ASSERT_TRUE(console().runInBackground("codetools.debug_start(args='forever')"));
    EXPECT_FALSE(queue.pumpUntil([&] { return queue.finished; }, std::chrono::seconds(1)));
    console().cancel();
    EXPECT_TRUE(queue.pumpUntil([&] { return queue.finished; }));
    EXPECT_TRUE(queue.result.cancelled);
    EXPECT_TRUE(console().abort());
    console().setHost(nullptr);
}

TEST_F(IdeModule, CancelStopsAScriptThatWaitsForABuild) {
    MainQueue queue;
    console().setHost(&queue);
    ASSERT_TRUE(console().runInBackground("codetools.build('forever')"));
    const auto started = std::chrono::steady_clock::now();
    EXPECT_FALSE(queue.pumpUntil([&] { return queue.finished; }, std::chrono::seconds(1)));
    console().cancel();
    EXPECT_TRUE(queue.pumpUntil([&] { return queue.finished; }));
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(4));
    EXPECT_TRUE(queue.result.cancelled);
    EXPECT_TRUE(console().abort());
    console().setHost(nullptr);
}

// A script file in a temp folder, run as the IDE runs one.
class ScriptFiles : public IdeModule {
protected:
    ScriptFiles() : folder_(std::filesystem::temp_directory_path() / ("scriptfiles_" + std::to_string(::GetCurrentProcessId()))) {
        std::filesystem::create_directories(folder_);
    }
    ~ScriptFiles() override {
        output("codetools.off()");
        std::error_code ignored;
        std::filesystem::remove_all(folder_, ignored);
    }
    std::string path(const char* name) const { return (folder_ / name).u8string(); }
    void write(const char* name, const std::string& text) const { std::ofstream(folder_ / name, std::ios::binary) << text; }
    scripting::ScriptResult runFile(const std::string& source, const std::vector<std::string>& arguments = {}) {
        scripting::ScriptContext context;
        context.file = path("tool.py");
        context.arguments = arguments;
        return console().run(source, context);
    }
    // The event's handlers, run in the background as the IDE does; what they printed and the error.
    std::string handle(const scripting::ScriptEvent& event) {
        MainQueue queue;
        console().setHost(&queue);
        EXPECT_TRUE(console().handleInBackground(event));
        EXPECT_TRUE(queue.pumpUntil([&] { return queue.finished; }));
        console().setHost(nullptr);
        return queue.result.output + queue.result.error;
    }
    std::filesystem::path folder_;
};

TEST_F(ScriptFiles, AFileRunsAsPythonRunsAScript) {
    write("beside.py", "value = 1\n");
    write("json.py", "raise RuntimeError('not this one')\n");
    scripting::ScriptResult result = runFile("\xEF\xBB\xBFimport sys, json, beside\nleft_behind = 1\nif __name__ == '__main__':\n"
                                             "    print(args, sys.argv[1:], __file__ == sys.argv[0], beside.value)\n", {"a", "b c"});
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.output, "['a', 'b c'] ['a', 'b c'] True 1\n");
    write("beside.py", "value = 22\n");
    EXPECT_EQ(runFile("import beside\nprint(beside.value)").output, "22\n") << "edited since";
    EXPECT_EQ(output("'left_behind' in globals()"), "False\n") << "its names stay out of the console";
    EXPECT_EQ(output("import sys\nprint(any('scriptfiles' in p for p in sys.path))"), "False\n");
    EXPECT_EQ(ide_.undo.rfind("[tool.py]", 0), 0u) << ide_.undo;

    result = runFile("print('x')\n1/0\n");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("tool.py(2)"), std::string::npos) << result.error;
}

TEST_F(ScriptFiles, HandlersGetTheirEventsAndOneThatFailsStopsNoOther) {
    EXPECT_FALSE(scripting::scriptListensTo("file_saved"));
    const std::string source = "import codetools\n"
                               "@codetools.on('file_saved')\ndef first(path): print('first', path); 1/0\n"
                               "@codetools.on('file_saved')\ndef second(path):\n    import beside\n    print('second', beside.value)\n"
                               "codetools.on('build_finished', lambda state: print(state))\n"
                               "codetools.on('debugger_stopped', print)\n";
    write("beside.py", "value = 3\n");
    ASSERT_TRUE(runFile(source).ok);
    ASSERT_TRUE(runFile(source).ok);   // again: its handlers are replaced, not doubled
    EXPECT_TRUE(scripting::scriptListensTo("file_saved"));
    EXPECT_FALSE(scripting::scriptListensTo("folder_opened"));

    const std::string said = handle({"file_saved", "C:\\a.cpp", std::nullopt, std::nullopt});
    EXPECT_EQ(said.rfind("first C:\\a.cpp\nTraceback", 0), 0u) << said;
    EXPECT_NE(said.find("ZeroDivisionError"), std::string::npos) << said;
    EXPECT_NE(said.find("\nsecond 3\n"), std::string::npos) << said;
    EXPECT_EQ(said.find("first", 5), said.rfind("first")) << "the traceback names it once: " << said;
    EXPECT_NE(ide_.undo.find("[on file_saved]"), std::string::npos) << ide_.undo;

    EXPECT_EQ(handle({"build_finished", "", ide_.buildState(), std::nullopt}), "<codetools.BuildState debug: Build succeeded>\n");
    EXPECT_EQ(handle({"debugger_stopped", "", std::nullopt, scripting::DebugStop{"step", "C:\\a.cpp", 7, "main"}}),
              "<codetools.DebugStop step C:\\a.cpp:7>\n");

    EXPECT_EQ(output("codetools.off('file_saved')"), "2\n");
    EXPECT_FALSE(scripting::scriptListensTo("file_saved"));
    EXPECT_EQ(output("codetools.off()"), "2\n");
    EXPECT_FALSE(scripting::scriptListensTo("build_finished"));
    EXPECT_EQ(output("try:\n    codetools.on('nope', print)\nexcept ValueError as e:\n    print(e)"),
              "no event 'nope': there are file_saved, build_finished, debugger_stopped, folder_opened\n");
}

// Every public name of the module with its signature: a change to what scripts can call shows up in review. To accept one, run
// scripting_tests with CODETOOLS_UPDATE_PYTHON_API=1 and read the diff; docs/py-codetools-module.md follows it.
// A run_script run: only the recorded files of its folder, with the recorded texts, and nothing it leaves behind.
TEST_F(ScriptFiles, AnMcpRunImportsOnlyWhatWasRecorded) {
    std::filesystem::create_directories(folder_ / "pkg");
    write("_util.py", "value = 'on disk now'\n");
    write("pkg/mod.py", "import _util, tool\nvalue = _util.value\n");
    write("late.py", "raise RuntimeError('ran')\n");
    write("shadow.pyc", "");
    write("tool.py", "own = 2\n");
    scripting::ScriptContext context;
    context.file = path("tool.py");
    context.fromMcp = true;
    context.modules = {{path("_util.py"), "value = 'recorded'\n"}, {(folder_ / "pkg" / "mod.py").u8string(), "import _util, tool\nvalue = _util.value\n"},
                       {path("tool.py"), "own = 1\n"}};
    const auto run = [&](const std::string& source) { return console().run(source, context); };

    ASSERT_TRUE(runFile("import _util; _util.mark = 'the user\\'s'").ok);
    scripting::ScriptResult result = run("import _util, pkg.mod, json, time\nprint(_util.value, pkg.mod.value, hasattr(_util, 'mark'))\n");
    EXPECT_EQ(result.output, "recorded recorded False\n") << result.error;
    result = run("import late\n");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("late.py was not there to import when the user was asked"), std::string::npos) << result.error;
    result = run("open(r'" + path("made.py") + "', 'w').write('x = 1')\nimport importlib; importlib.invalidate_caches()\nimport made\n");
    EXPECT_NE(result.error.find("made.py was not there"), std::string::npos) << result.error;
    result = run("import shadow\n");
    EXPECT_NE(result.error.find("shadow.pyc was not there"), std::string::npos) << "bytecode without a source: " << result.error;

    EXPECT_EQ(output("import sys\nprint([f for f in sys.meta_path if 'Finder' == type(f).__name__[1:]], sys.modules['_util'].mark)"),
              "[] the user's\n") << "the finder is gone, the user's modules are back";
    EXPECT_EQ(runFile("import late").error.find("was not there"), std::string::npos) << "the user's own runs import anything";
    EXPECT_EQ(runFile("import _util\nprint(_util.value)").output, "on disk now\n");
}

TEST_F(ScriptFiles, HandlersAreListedByWhoAddedThemAndAnMcpRunsGoWithIt) {
    const std::string add = "import codetools\n@codetools.on('file_saved')\ndef saved(path): print('from', __name__)\n";
    ASSERT_TRUE(runFile(add).ok);
    EXPECT_EQ(output("codetools.on('folder_opened', print)\nprint(len(codetools.handlers()))"), "2\n");

    scripting::ScriptContext context;
    context.file = path("tool.py");
    context.fromMcp = true;
    const std::string list = "print([(h.event, h.function, h.source) for h in codetools.handlers()])\n";
    scripting::ScriptResult result = console().run(add + list, context);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_NE(result.output.find("('folder_opened', 'print', 'console'), ('file_saved', 'saved', 'run_script')]"), std::string::npos) << result.output;
    std::vector<scripting::ScriptHandler> handlers = scripting::scriptHandlers();
    ASSERT_EQ(handlers.size(), 2u) << "the run's own is gone, the user's of the same file is not";
    EXPECT_EQ(handlers[0].source(), path("tool.py"));
    EXPECT_NE(handlers[0].run, handlers[1].run);
    EXPECT_EQ(handlers[1].source(), "console");
    EXPECT_EQ(handle({"file_saved", "C:\\a.cpp", std::nullopt, std::nullopt}), "from __main__\n");
    EXPECT_FALSE(console().run(add + "1/0\n", context).ok);
    EXPECT_EQ(scripting::scriptHandlers().size(), 2u) << "also when it fails";

    // A thread it leaves behind cannot add one either.
    result = console().run("import codetools, threading\ndef late():\n    try: codetools.on('file_saved', print)\n"
                           "    except RuntimeError as e: print(e)\nt = threading.Thread(target=late); t.start(); t.join()\n", context);
    EXPECT_NE(result.output.find("own thread only"), std::string::npos) << result.output << result.error;

    const unsigned long long version = scripting::scriptHandlersVersion();
    EXPECT_EQ(scripting::removeScriptHandlers([&](const scripting::ScriptHandler& h) { return h.id == handlers[0].id; }), 1u);
    EXPECT_NE(scripting::scriptHandlersVersion(), version);
    EXPECT_FALSE(scripting::scriptListensTo("file_saved"));
    EXPECT_EQ(handle({"file_saved", "C:\\a.cpp", std::nullopt, std::nullopt}), "");
    EXPECT_EQ(output("codetools.off()"), "1\n");
}

TEST_F(IdeModule, FindsReferencesAndRenames) {
    EXPECT_EQ(output("r = codetools.references('a.h', name='area')\n"
                     "print(r['name'], r['count'], 'ok' in r)\n"
                     "d = codetools.rename('a.h', 'size', line=3, column=5)\n"
                     "print(d['operations'], d['files'], d['notes'], d['checks_running'], len(d['problems']))\n"
                     "try:\n"
                     "    codetools.rename('a.h', 'taken', name='area')\n"
                     "except codetools.Error as e:\n"
                     "    print(e)\n"),
              "area 21 False\n['Renamed area to size'] ['a.h', 'a.cpp'] ['in a macro'] False 1\nthere is already a 'taken' (a.h:3)\n");
    EXPECT_EQ(ide_.log, "references a.h:0:0 area\nrename a.h  size\nrename a.h area taken\n");
}

TEST_F(IdeModule, FindsSymbolsAndTextInTheFolder) {
    EXPECT_EQ(output("print(codetools.workspace_symbols('cmpUnit')['count'])\n"
                     "print(codetools.find_in_files('a+', files='*.h', regex=True, limit=5)['count'])\n"),
              "24\n25\n");
    EXPECT_EQ(ide_.log, "symbols cmpUnit 50\nsearch a+ in *.h regex 5\n");
}

TEST_F(IdeModule, AsksGit) {
    EXPECT_EQ(output("g = codetools.git\n"
                     "print(g.status(), g.diff('a.h', staged=True), g.log(count=3)[0]['subject'], g.commit('Fix', all=True))\n"
                     "for f in (lambda: g.blame('a.h', 9), lambda: g.commit('none')):\n"
                     "    try:\n"
                     "        f()\n"
                     "    except codetools.Error as e:\n"
                     "        print(e)\n"),
              "{'branch': 'main'} +a One {'commit': 'abc'}\nno such line\nthere is nothing to commit\n");
    EXPECT_EQ(ide_.log, "git 0  20 0 \ngit 1 a.h staged 20 0 \ngit 2  3 0 \ngit 4  20 0 Fix all\ngit 3 a.h 20 9 \ngit 4  20 0 none\n");
}

TEST_F(IdeModule, ItsApiIsTheSnapshots) {
    const std::string api = output(R"(
import codetools
def signature(f):
    return (f.__doc__ or '').split('\n')[0]
for name in sorted(n for n in vars(codetools) if not n.startswith('_')):
    value = getattr(codetools, name)
    if isinstance(value, type(codetools)):
        for member in sorted(n for n in vars(value) if not n.startswith('_')):
            print(name + '.' + signature(vars(value)[member]))
        continue
    if not isinstance(value, type):
        print(signature(value))
        continue
    print('class ' + name + '(' + value.__base__.__name__.replace('pybind11_object', '') + ')')
    for member in sorted(n for n in vars(value) if not n.startswith('_')):
        m = vars(value)[member]
        print('    ' + (member + (' [read, write]' if m.fset else ' [read]') if isinstance(m, property) else signature(m)))
)");
    if (std::getenv("CODETOOLS_UPDATE_PYTHON_API") != nullptr) {
        std::ofstream(PYTHON_API_FILE, std::ios::binary) << api;
    }
    std::ifstream in(PYTHON_API_FILE, std::ios::binary);
    std::string expected((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string lf;
    for (char c : expected) {
        if (c != '\r') {
            lf += c;
        }
    }
    EXPECT_EQ(api, lf);
}
