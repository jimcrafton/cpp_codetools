// bob's front end inside the IDE (docs/ide-bob-plan.md, "bobTooling"): build::BobAnalysis. Skipped in a build without bob.
#include "build/bobanalysis.h"
#include "build/process.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace build;

namespace {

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

TEST(BobAnalysis, ReadsABuildsProblemLines) {
    std::string path;
    BobProblem problem;
    ASSERT_TRUE(parseBobProblem(R"({"path":"C:\\a.bob","range":{"line":5,"column":7,"endLine":5,"endColumn":9,"offset":80,"endOffset":82},"severity":"error","code":"sema.x","message":"no","fixes":[{"range":{"line":5,"column":7,"endLine":5,"endColumn":9},"text":"y"}]})", path, problem));
    EXPECT_EQ(path, "C:\\a.bob");
    EXPECT_EQ(problem.range.line, 5u);
    EXPECT_EQ(problem.range.endOffset, 82u);
    EXPECT_EQ(problem.code, "sema.x");
    ASSERT_EQ(problem.fixes.size(), 1u);
    EXPECT_EQ(problem.fixes[0].text, "y");
    EXPECT_FALSE(parseBobProblem("not json", path, problem));
    EXPECT_FALSE(parseBobProblem(R"({"id":1})", path, problem));
}

TEST(BobAnalysis, ReadsTheFrontEndIdBobcPrints) {
    EXPECT_EQ(frontEndIdIn("front end 4ed81019bc3d5908\r"), "4ed81019bc3d5908");
    EXPECT_EQ(frontEndIdIn("bobc 0.1.0"), "");
    EXPECT_EQ(frontEndIdIn("front end "), "");
    EXPECT_EQ(BobAnalysis::frontEndId().size(), BobAnalysis::available() ? 16u : 0u);
}

TEST(BobAnalysis, RequestsThatCannotRunAnswerAtOnce) {
    BobAnalysis bob;
    int answers = 0;
    bob.definition("a.bob", 1, 1, [&](bool ok, const std::vector<BobLocation>&) { answers += ok ? 100 : 1; });
    bob.classes("a.bob", [&](bool ok, std::int64_t, const std::vector<BobType>&) { answers += ok ? 100 : 1; });
    bob.open("a.bob", "", 1);
    EXPECT_EQ(answers, 2);
    EXPECT_FALSE(bob.running());
}

TEST(BobAnalysis, DiagnosticsDefinitionAndHover) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    Inbox<BobDiagnostics> pushed;
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, [&](const BobDiagnostics& d) { pushed.put(d); }));
    ASSERT_TRUE(bob.running());

    // Unicode in the text and the path survive the trip.
    const std::string path = (fs::temp_directory_path() / "caf\xC3\xA9" / "shop.bob").u8string();
    bob.open(path, kShop, 1);
    ASSERT_TRUE(pushed.waitFor(1));
    EXPECT_EQ(pushed.items()[0].path, path);
    EXPECT_EQ(pushed.items()[0].version, 1);
    EXPECT_TRUE(pushed.items()[0].problems.empty());

    std::string broken = kShop;
    broken.replace(broken.find("return price"), 12, "return \"\xC3\xA9\"");
    bob.change(path, broken, 2);
    ASSERT_TRUE(pushed.waitFor(2));
    const BobDiagnostics second = pushed.items()[1];
    EXPECT_EQ(second.version, 2);
    ASSERT_FALSE(second.problems.empty());
    EXPECT_EQ(second.problems[0].severity, "error");
    EXPECT_EQ(second.problems[0].range.line, 5u);
    EXPECT_EQ(second.problems[0].code.rfind("sema.", 0), 0u) << second.problems[0].code;

    bob.change(path, kShop, 3);
    Inbox<std::vector<BobLocation>> definitions;
    bob.definition(path, 7, 66, [&](bool ok, const std::vector<BobLocation>& locations) {   // `cost` in `item cost`
        EXPECT_TRUE(ok);
        definitions.put(locations);
    });
    ASSERT_TRUE(definitions.waitFor(1));
    ASSERT_EQ(definitions.items()[0].size(), 1u);
    EXPECT_EQ(definitions.items()[0][0].path, path);
    EXPECT_EQ(definitions.items()[0][0].range.line, 5u);
    EXPECT_EQ(definitions.items()[0][0].range.column, 13u);

    Inbox<std::optional<BobHover>> hovers;
    bob.hover(path, 7, 79, [&](bool ok, const std::optional<BobHover>& hover) {   // `total` in `return total`
        EXPECT_TRUE(ok);
        hovers.put(hover);
    });
    ASSERT_TRUE(hovers.waitFor(1));
    ASSERT_TRUE(hovers.items()[0].has_value());
    EXPECT_EQ(hovers.items()[0]->text, "local total: int64");

    // An error answer is ok == false.
    Inbox<bool> unknown;
    bob.definition("never opened.bob", 1, 1, [&](bool ok, const std::vector<BobLocation>&) { unknown.put(ok); });
    ASSERT_TRUE(unknown.waitFor(1));
    EXPECT_FALSE(unknown.items()[0]);

    bob.stop();
    EXPECT_FALSE(bob.running());
    bool after = true;
    bob.hover(path, 1, 1, [&](bool ok, const std::optional<BobHover>&) { after = ok; });
    EXPECT_FALSE(after);
}

TEST(BobAnalysis, ClassesOfADocumentAndWhetherItParses) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, nullptr));
    const std::string text = "program scene, 1.0.0\n{\n"
                             "    class Shape {\n"
                             "        public { items: array of: Shape; byName: hashtable keys: string values: Shape; }\n"
                             "        private { @[weak] parent: Shape?; }\n"
                             "        @[static] msg at: (x: int32) -> int32 { return x; }\n"
                             "    }\n"
                             "    extends Shape { msg more { } }\n"
                             "    msg main: (args: array) -> int32 { return 0; }\n}\n";
    bob.open("scene.bob", text, 3);
    Inbox<std::vector<BobType>> classes;
    Inbox<std::int64_t> versions;
    bob.classes("scene.bob", [&](bool ok, std::int64_t version, const std::vector<BobType>& types) {
        versions.put(ok ? version : -1);
        classes.put(types);
    });
    Inbox<BobDiagnostics> found;
    bob.diagnostics("scene.bob", [&](bool, const BobDiagnostics& d) { found.put(d); });
    bob.change("scene.bob", "program scene, 1.0.0\n{ class Shape { public { items: ; } }\n", 4);
    bob.diagnostics("scene.bob", [&](bool, const BobDiagnostics& d) { found.put(d); });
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
    EXPECT_FALSE(found.items().at(0).syntaxError);
    EXPECT_TRUE(found.items().at(1).syntaxError);
}

// A module's importer is checked again when the module's text changes, open or not in an editor; no .bobi is needed.
TEST(BobAnalysis, AChangedModuleChecksItsImportersAgain) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    const std::string module = "module tiles, 1.0.0\n{\n    interface { class Tile { msg area -> int32 { return 1; } } }\n}\n";
    const std::string program = "program app, 1.0.0\nimport tiles, 1.0;\n{\n    msg main: (args: array) -> int32 { t: Tile; return t area; }\n}\n";
    Inbox<BobDiagnostics> pushed;
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, [&](const BobDiagnostics& d) { pushed.put(d); }));
    bob.open("C:/none/app.bob", program, 1);
    bob.open("C:/none/tiles.bob", module, 2);
    const auto waitForApp = [&](bool clean) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < until) {
            BobDiagnostics last;   // of app.bob
            for (const BobDiagnostics& d : pushed.items()) {
                last = d.path == "C:/none/app.bob" ? d : last;
            }
            if (!last.path.empty() && last.problems.empty() == clean) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    EXPECT_TRUE(waitForApp(true));
    std::string renamed = module;
    renamed.replace(renamed.find("area"), 4, "size");
    bob.change("c:\\none\\TILES.bob", renamed, 3);   // the same document
    EXPECT_TRUE(waitForApp(false));
}

// 200 nested groups and blocks are within bob's limits and need more stack than the 1 MB a thread gets by default.
TEST(BobAnalysis, DeeplyNestedTextIsAnsweredNotFatal) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, nullptr));
    Inbox<BobDiagnostics> found;
    for (const std::size_t depth : { 200u, 20000u }) {
        const std::string text = "program deep, 1.0.0\n{\n    msg main: (args: array) -> int32 { return " + std::string(depth, '(') + "1" +
                                 std::string(depth, ')') + "; }\n}\n";
        bob.open("deep.bob", text, static_cast<std::int64_t>(depth));
        bob.diagnostics("deep.bob", [&](bool ok, const BobDiagnostics& d) {
            EXPECT_TRUE(ok);
            found.put(d);
        });
    }
    ASSERT_TRUE(found.waitFor(2, std::chrono::seconds(60)));
    EXPECT_TRUE(found.items()[0].problems.empty());
    ASSERT_FALSE(found.items()[1].problems.empty());
    EXPECT_EQ(found.items()[1].problems[0].code, "parse.tooDeep");
}

// "Console " with nothing after it yet: a syntax error, and still the receiver's messages.
TEST(BobAnalysis, CompletesOnALineThatIsNotFinished) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    struct Offer {
        bool ok = false;
        std::string receiver;
        std::vector<std::string> names;
    };
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, nullptr));
    Inbox<Offer> offers;
    const auto ask = [&](const std::string& typed) {
        bob.open("hello.bob", "program hello, 1.0.0\n{\n    msg main: (args: array) -> int32 {\n        " + typed + "\n        return 0;\n    }\n}\n", 1);
        bob.complete("hello.bob", 4, 9 + typed.size(),
                     [&](bool ok, std::int64_t, const BobRange&, const std::string& receiver, const std::vector<BobCompletion>& items) {
                         Offer offer{ok, receiver, {}};
                         for (const BobCompletion& item : items) {
                             offer.names.push_back(item.name);
                         }
                         offers.put(offer);
                     });
    };
    ask("Console ");
    ask("Conso");
    ASSERT_TRUE(offers.waitFor(2));
    const Offer messages = offers.items()[0];
    EXPECT_TRUE(messages.ok);
    EXPECT_FALSE(messages.receiver.empty());
    EXPECT_NE(std::find(messages.names.begin(), messages.names.end(), "printLine:"), messages.names.end())
        << messages.names.size() << " offered, first " << (messages.names.empty() ? std::string("none") : messages.names.front());
    const Offer names = offers.items()[1];
    EXPECT_NE(std::find(names.names.begin(), names.names.end(), "Console"), names.names.end());
}

TEST(BobAnalysis, ReferencesAndRename) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, nullptr));
    const std::string path = (fs::temp_directory_path() / "shop.bob").u8string();
    bob.open(path, kShop, 7);
    Inbox<BobReferences> found;
    Inbox<BobPrepareRename> prepared;
    Inbox<BobRename> renamed;
    const std::string text = kShop;
    // `cost`, where it is declared: line 5, column 13.
    bob.references(path, 5, 13, [&](bool ok, const BobReferences& r) { EXPECT_TRUE(ok); found.put(r); });
    bob.prepareRename(path, 5, 13, [&](bool ok, const BobPrepareRename& p) { EXPECT_TRUE(ok); prepared.put(p); });
    bob.rename(path, 5, 13, "worth", [&](bool ok, const BobRename& r) { EXPECT_TRUE(ok); renamed.put(r); });
    bob.rename(path, 5, 13, "1x", [&](bool ok, const BobRename& r) { EXPECT_TRUE(ok); renamed.put(r); });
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

TEST(BobAnalysis, SaysWhatEachNameIs) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, nullptr));
    const std::string text = kShop;
    bob.open("shop.bob", text, 3);
    Inbox<std::pair<std::int64_t, std::vector<BobToken>>> got;
    const auto ask = [&]() {
        bob.semanticTokens("shop.bob", [&](bool ok, std::int64_t version, const std::vector<BobToken>& tokens) {
            EXPECT_TRUE(ok);
            got.put({ version, tokens });
        });
    };
    ask();
    const std::string broken = text.substr(0, text.rfind("return total")) + "return ; ( }\n}\n";   // the last line no longer parses
    bob.change("shop.bob", broken, 4);
    ask();
    ASSERT_TRUE(got.waitFor(2));
    const auto said = [](const std::string& source, const std::vector<BobToken>& tokens) {
        std::vector<std::string> out;
        for (const BobToken& t : tokens) {
            out.push_back(source.substr(t.offset, t.endOffset - t.offset) + " " + t.kind + (t.isDeclaration ? " declared" : ""));
        }
        return out;
    };
    const auto has = [](const std::vector<std::string>& all, const char* one) { return std::find(all.begin(), all.end(), one) != all.end(); };
    const auto [version, tokens] = got.items()[0];
    const std::vector<std::string> names = said(text, tokens);
    EXPECT_EQ(version, 3);
    for (const char* each : { "Item class declared", "price field declared", "price field", "cost message declared", "cost message",
                              "args parameter declared", "item local declared", "total local" }) {
        EXPECT_TRUE(has(names, each)) << each;
    }
    const auto [after, left] = got.items()[1];
    const std::vector<std::string> kept = said(broken, left);
    EXPECT_EQ(after, 4);
    EXPECT_TRUE(has(kept, "price field")) << "a line still as it was";
    EXPECT_FALSE(has(kept, "total local declared")) << "a changed one";
}

TEST(BobAnalysis, StoppingAnswersWhatWaits) {
    if (!BobAnalysis::available()) {
        GTEST_SKIP() << "built without bob";
    }
    std::atomic<int> answered{ 0 };
    BobAnalysis bob;
    ASSERT_TRUE(bob.start({}, nullptr));
    bob.open("shop.bob", kShop, 1);
    for (int i = 0; i < 200; ++i) {
        bob.outline("shop.bob", [&](bool, std::int64_t, const std::vector<BobOutlineItem>&) { ++answered; });
    }
    bob.stop();
    EXPECT_EQ(answered.load(), 200);
}
