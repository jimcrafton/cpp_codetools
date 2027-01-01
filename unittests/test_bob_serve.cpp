// `bobc --serve` from the IDE's side (docs/ide-bob-plan.md, B-3): build::BobServer against the real bobc, skipped
// when bob isn't built or its bobc has no --serve.
#include "build/bobserve.h"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

namespace fs = std::filesystem;
using namespace build;

namespace {

fs::path serveBobc() {
    for (const char* build : {"x64-release", "x64-debug"}) {
        const fs::path p = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        std::error_code ec;
        if (!fs::exists(p, ec)) {
            continue;
        }
        std::vector<std::string> lines;
        std::string error;
        ProcessOptions options;
        options.args = {p.string(), "--help"};
        runAndCapture(options, lines, error);
        for (const std::string& line : lines) {
            if (line.find("--serve") != std::string::npos) {
                return p;
            }
        }
    }
    return {};
}

// What the worker thread hands over, waited for on the test's.
template <typename T>
class Inbox {
public:
    void put(T value) {
        std::lock_guard lock(mutex_);
        items_.push_back(std::move(value));
        ready_.notify_all();
    }
    bool waitFor(std::size_t count, std::chrono::seconds limit = std::chrono::seconds(20)) {
        std::unique_lock lock(mutex_);
        return ready_.wait_for(lock, limit, [&] { return items_.size() >= count; });
    }
    std::vector<T> items() {
        std::lock_guard lock(mutex_);
        return items_;
    }

private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::vector<T> items_;
};

const char* kShop = "program shop, 1.0.0\n"
                    "{\n"
                    "    class Item {\n"
                    "        public { price: int64 := 0; }\n"
                    "        msg cost -> int64 { return price * 2; }\n"
                    "    }\n"
                    "    msg main: (args: array) -> int32 { item: Item; total := item cost; return total asInt32; }\n"
                    "}\n";

} // namespace

TEST(BobServe, ParsesDiagnosticsLines) {
    BobDiagnostics d;
    ASSERT_TRUE(BobServer::parseDiagnostics(
        R"({"method":"diagnostics","params":{"path":"a.bob","version":7,"diagnostics":[{"range":{"line":3,"column":5,"endLine":3,"endColumn":11},)"
        R"("severity":"error","code":"sema.setterSyntax","message":"use :=","fixes":[{"range":{"line":3,"column":5,"endLine":3,"endColumn":11},"text":"level :="}]}]}})",
        d));
    EXPECT_EQ(d.path, "a.bob");
    EXPECT_EQ(d.version, 7);
    ASSERT_EQ(d.problems.size(), 1u);
    EXPECT_EQ(d.problems[0].range.line, 3u);
    EXPECT_EQ(d.problems[0].range.endColumn, 11u);
    EXPECT_EQ(d.problems[0].code, "sema.setterSyntax");
    ASSERT_EQ(d.problems[0].fixes.size(), 1u);
    EXPECT_EQ(d.problems[0].fixes[0].text, "level :=");
    EXPECT_FALSE(BobServer::parseDiagnostics(R"({"id":1,"result":null})", d));
    EXPECT_FALSE(BobServer::parseDiagnostics("not json", d));
}

TEST(BobServe, RequestsWithoutAServerAnswerAtOnce) {
    BobServer server{fs::path()};
    bool answered = false;
    server.definition("a.bob", 1, 1, [&](bool ok, const std::vector<BobLocation>& locations) {
        EXPECT_FALSE(ok);
        EXPECT_TRUE(locations.empty());
        answered = true;
    });
    EXPECT_TRUE(answered);
    server.open("a.bob", "x", 1);   // nothing to send it to
    EXPECT_FALSE(server.running());
}

TEST(BobServe, DiagnosticsDefinitionAndHoverFromBobc) {
    const fs::path bobc = serveBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc with --serve under " << BOB_TEST_ROOT;
    }
    Inbox<BobDiagnostics> pushed;
    Inbox<BobFault> faults;
    BobServer server(bobc);
    BobContainment containment;
    containment.onFault = [&](const BobFault& fault) { faults.put(fault); };
    std::string error;
    ASSERT_TRUE(server.start({}, [&](const BobDiagnostics& d) { pushed.put(d); }, containment, error))
        << error;
    ASSERT_TRUE(server.running());

    // Unicode in the text and the path survive the trip.
    const std::string path = (fs::temp_directory_path() / "caf\xC3\xA9" / "shop.bob").u8string();
    server.open(path, kShop, 1);
    ASSERT_TRUE(pushed.waitFor(1));
    EXPECT_EQ(pushed.items()[0].path, path);
    EXPECT_EQ(pushed.items()[0].version, 1);
    EXPECT_TRUE(pushed.items()[0].problems.empty());

    std::string broken = kShop;
    broken.replace(broken.find("return price"), 12, "return \"\xC3\xA9\"");
    server.change(path, broken, 2);
    ASSERT_TRUE(pushed.waitFor(2));
    const BobDiagnostics second = pushed.items()[1];
    EXPECT_EQ(second.version, 2);
    ASSERT_FALSE(second.problems.empty());
    EXPECT_EQ(second.problems[0].severity, "error");
    EXPECT_EQ(second.problems[0].range.line, 5u);
    EXPECT_EQ(second.problems[0].code.rfind("sema.", 0), 0u) << second.problems[0].code;

    server.change(path, kShop, 3);
    Inbox<std::vector<BobLocation>> definitions;
    server.definition(path, 7, 66, [&](bool ok, const std::vector<BobLocation>& locations) {   // `cost` in `item cost`
        EXPECT_TRUE(ok);
        definitions.put(locations);
    });
    ASSERT_TRUE(definitions.waitFor(1));
    ASSERT_EQ(definitions.items()[0].size(), 1u);
    EXPECT_EQ(definitions.items()[0][0].path, path);
    EXPECT_EQ(definitions.items()[0][0].range.line, 5u);
    EXPECT_EQ(definitions.items()[0][0].range.column, 13u);

    Inbox<std::optional<BobHover>> hovers;
    server.hover(path, 7, 79, [&](bool ok, const std::optional<BobHover>& hover) {   // `total` in `return total`
        EXPECT_TRUE(ok);
        hovers.put(hover);
    });
    ASSERT_TRUE(hovers.waitFor(1));
    ASSERT_TRUE(hovers.items()[0].has_value());
    EXPECT_EQ(hovers.items()[0]->text, "local total: int64");

    // An error answer is ok == false.
    Inbox<bool> unknown;
    server.definition("never opened.bob", 1, 1, [&](bool ok, const std::vector<BobLocation>&) { unknown.put(ok); });
    ASSERT_TRUE(unknown.waitFor(1));
    EXPECT_FALSE(unknown.items()[0]);

    server.stop();
    EXPECT_FALSE(server.running());
    EXPECT_TRUE(faults.items().empty()) << "stop() is no fault";
    bool after = true;
    server.hover(path, 1, 1, [&](bool ok, const std::optional<BobHover>&) { after = ok; });
    EXPECT_FALSE(after);
}

TEST(BobServe, ClassesOfADocumentAndWhetherItParses) {
    const fs::path bobc = serveBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc with --serve";
    }
    BobServer server(bobc);
    std::string error;
    ASSERT_TRUE(server.start({}, nullptr, {}, error)) << error;
    const std::string text = "program scene, 1.0.0\n{\n"
                             "    class Shape {\n"
                             "        public { items: array of: Shape; byName: hashtable keys: string values: Shape; }\n"
                             "        private { @[weak] parent: Shape?; }\n"
                             "        @[static] msg at: (x: int32) -> int32 { return x; }\n"
                             "    }\n"
                             "    extends Shape { msg more { } }\n"
                             "    msg main: (args: array) -> int32 { return 0; }\n}\n";
    server.open("scene.bob", text, 3);
    Inbox<std::vector<BobType>> classes;
    Inbox<std::int64_t> versions;
    server.classes("scene.bob", [&](bool ok, std::int64_t version, const std::vector<BobType>& types) {
        versions.put(ok ? version : -1);
        classes.put(types);
    });
    Inbox<BobDiagnostics> found;
    server.diagnostics("scene.bob", [&](bool, const BobDiagnostics& d) { found.put(d); });
    server.change("scene.bob", "program scene, 1.0.0\n{ class Shape { public { items: ; } }\n", 4);
    server.diagnostics("scene.bob", [&](bool, const BobDiagnostics& d) { found.put(d); });
    ASSERT_TRUE(found.waitFor(2));
    EXPECT_EQ(versions.items().at(0), 3);
    const std::vector<BobType> types = classes.items().at(0);
    ASSERT_EQ(types.size(), 1u);
    const BobType& shape = types[0];
    EXPECT_EQ(shape.kind + " " + shape.module + " " + shape.name, "class scene Shape");
    ASSERT_EQ(shape.fields.size(), 3u);
    EXPECT_EQ(shape.fields[0].type.container, "array");
    ASSERT_EQ(shape.fields[0].type.value.size(), 1u);
    EXPECT_EQ(shape.fields[0].type.value[0].name, "Shape");
    EXPECT_TRUE(shape.fields[0].type.value[0].resolved);
    EXPECT_EQ(shape.fields[1].type.key.size(), 1u);
    EXPECT_EQ(shape.fields[2].access, "private");
    EXPECT_TRUE(shape.fields[2].type.optional);
    EXPECT_EQ(shape.fields[2].type.attributes, std::vector<std::string>{ "weak" });
    const BobRange range = shape.fields[2].range;
    EXPECT_EQ(text.substr(range.offset, range.endOffset - range.offset), "@[weak] parent: Shape?;");
    ASSERT_EQ(shape.messages.size(), 2u);
    EXPECT_TRUE(shape.messages[0].classSide);
    ASSERT_EQ(shape.messages[0].parameters.size(), 1u);
    EXPECT_EQ(shape.messages[0].parameters[0].keyword, "at:");
    EXPECT_TRUE(shape.messages[1].extension);
    EXPECT_FALSE(hasSyntaxError(found.items().at(0)));
    EXPECT_TRUE(hasSyntaxError(found.items().at(1)));
}

TEST(BobServe, SaysWhatEachNameIs) {
    const fs::path bobc = serveBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc with --serve under " << BOB_TEST_ROOT;
    }
    BobServer server(bobc);
    std::string error;
    ASSERT_TRUE(server.start({}, nullptr, BobContainment(), error)) << error;
    server.open("shop.bob", kShop, 7);
    Inbox<std::pair<bool, std::vector<BobToken>>> got;
    server.semanticTokens("shop.bob", [&](bool ok, std::int64_t, const std::vector<BobToken>& tokens) { got.put({ ok, tokens }); });
    ASSERT_TRUE(got.waitFor(1));
    const auto [ok, tokens] = got.items()[0];
    if (!ok) {
        GTEST_SKIP() << "that bobc is from before semanticTokens";
    }
    const std::string text = kShop;
    bool declared = false;
    bool used = false;
    bool readonly = false;
    for (const BobToken& token : tokens) {
        const std::string name = text.substr(token.offset, token.endOffset - token.offset);
        declared = declared || (name == "price" && token.kind == "field" && token.isDeclaration);
        used = used || (name == "price" && token.kind == "field" && !token.isDeclaration);
        readonly = readonly || (name == "args" && token.kind == "parameter" && token.isReadonly);
    }
    EXPECT_TRUE(declared);
    EXPECT_TRUE(used);
    EXPECT_TRUE(readonly);
}

TEST(BobServe, ReferencesAndRenameFromBobc) {
    const fs::path bobc = serveBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc with --serve under " << BOB_TEST_ROOT;
    }
    BobServer server(bobc);
    std::string error;
    ASSERT_TRUE(server.start({}, nullptr, BobContainment(), error)) << error;
    const std::string path = (fs::temp_directory_path() / "shop.bob").u8string();
    server.open(path, kShop, 7);
    Inbox<BobReferences> found;
    Inbox<BobPrepareRename> prepared;
    Inbox<BobRename> renamed;
    const std::string text = kShop;
    // `cost`, where it is declared: line 5, column 13.
    server.references(path, 5, 13, [&](bool ok, const BobReferences& r) { EXPECT_TRUE(ok); found.put(r); });
    server.prepareRename(path, 5, 13, [&](bool ok, const BobPrepareRename& p) { EXPECT_TRUE(ok); prepared.put(p); });
    server.rename(path, 5, 13, "worth", [&](bool ok, const BobRename& r) { EXPECT_TRUE(ok); renamed.put(r); });
    server.rename(path, 5, 13, "1x", [&](bool ok, const BobRename& r) { EXPECT_TRUE(ok); renamed.put(r); });
    ASSERT_TRUE(found.waitFor(1));
    ASSERT_TRUE(prepared.waitFor(1));
    ASSERT_TRUE(renamed.waitFor(2));

    const std::vector<BobReference> uses = found.items()[0].references;
    ASSERT_EQ(uses.size(), 2u);
    EXPECT_EQ(uses[0].kind, "declaration");
    EXPECT_EQ(uses[1].kind, "send");
    EXPECT_EQ(uses[1].range.line, 7u);
    EXPECT_EQ(text.substr(uses[1].range.offset, uses[1].range.endOffset - uses[1].range.offset), "cost");

    EXPECT_FALSE(prepared.items()[0].refusal);
    EXPECT_EQ(prepared.items()[0].placeholder, "cost");
    EXPECT_EQ(prepared.items()[0].range.column, 13u);

    const BobRename done = renamed.items()[0];
    EXPECT_FALSE(done.refusal);
    ASSERT_EQ(done.files.size(), 1u);
    EXPECT_EQ(done.files[0].version, 7);
    ASSERT_EQ(done.files[0].edits.size(), 2u);
    EXPECT_EQ(done.files[0].edits[0].text, "worth");
    ASSERT_TRUE(renamed.items()[1].refusal);
    EXPECT_EQ(renamed.items()[1].refusal->code, "rename.invalidName");
    EXPECT_FALSE(renamed.items()[1].refusal->message.empty());
}

TEST(BobServe, AProcessThatEndsAnswersWhatWaitsAndSaysSo) {
    wchar_t system[MAX_PATH] = {};
    ::GetSystemDirectoryW(system, MAX_PATH);
    BobServer server(fs::path(system) / "where.exe");   // knows no --serve
    Inbox<BobFault> faults;
    BobContainment containment;
    containment.onFault = [&](const BobFault& fault) { faults.put(fault); };
    std::string error;
    ASSERT_TRUE(server.start({}, nullptr, containment, error)) << error;
    Inbox<bool> answers;
    server.outline("a.bob", [&](bool ok, std::int64_t, const std::vector<BobOutlineItem>&) { answers.put(ok); });
    ASSERT_TRUE(faults.waitFor(1));
    EXPECT_EQ(faults.items()[0].kind, BobFault::Kind::ProcessEnded);
    EXPECT_TRUE(faults.items()[0].ended());
    EXPECT_EQ(faults.items()[0].path, "") << "it never ran: not a document's fault";
    ASSERT_TRUE(answers.waitFor(1));
    EXPECT_FALSE(answers.items()[0]);
}

TEST(BobServe, ARequestOverTheLimitEndsTheProcess) {
    const fs::path bobc = serveBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc with --serve";
    }
    BobServer server(bobc);
    Inbox<BobFault> faults;
    BobContainment containment;
    containment.timeLimit = std::chrono::milliseconds(1);
    containment.onFault = [&](const BobFault& fault) { faults.put(fault); };
    std::string error;
    ASSERT_TRUE(server.start({}, nullptr, containment, error)) << error;
    std::string large;   // on a busy computer a small one may be answered before anybody looks at the time
    for (int i = 0; i < 2000; ++i) {
        large += kShop;
    }
    server.open("shop.bob", large, 7);
    Inbox<bool> answers;
    server.outline("shop.bob", [&](bool ok, std::int64_t, const std::vector<BobOutlineItem>&) { answers.put(ok); });
    ASSERT_TRUE(faults.waitFor(1)) << (answers.items().empty() ? "never ended" : "answered in time");
    EXPECT_EQ(faults.items()[0].kind, BobFault::Kind::TimeLimit);
    ASSERT_TRUE(answers.waitFor(1));
    EXPECT_FALSE(answers.items()[0]);
}
