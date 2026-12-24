// Class edits (docs/class-view-plan.md §5.1, CL-3a): one edit over several files, applied to the open buffers (a
// closed file gets a background tab, nothing is saved), undone as one step with the "changed since" check, and the
// checks that run after it. The editors are fakes with plain text and their own undo.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <thread>

#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include "../3rdparty/newui/unittests/testowner.h"
#include "../extension/NativeEditControls/ClassEdits.h"
#include "../extension/NativeEditControls/DocumentTabs.h"

using namespace CodeToolsVsix;
namespace fs = std::filesystem;

namespace {

class TextEditor : public NativeEditor {
public:
    bool load(const wchar_t* path, std::size_t length) override {
        std::ifstream in(fs::path(std::wstring(path, length)), std::ios::binary);
        if (!in) {
            return false;
        }
        text_ = newui::utf8ToWide(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
        clearDirty();
        return true;
    }
    bool save(const wchar_t*, std::size_t) override { return true; }
    bool execCommand(EditorCommand, std::uint32_t, const EditorCommandArgs*) override { return false; }
    bool documentText(std::wstring& out) const override {
        out = text_;
        return true;
    }
    bool replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text) override {
        return replaceDocumentEdits({ TextEdit{ offset, length, text } });
    }
    bool replaceDocumentEdits(const std::vector<TextEdit>& edits) override {
        std::wstring changed = text_;
        if (!applyTextEdits(changed, edits)) {
            return false;
        }
        undo_.push_back(text_);
        text_ = changed;
        markDirty();
        return true;
    }
    bool loadNew(const std::wstring&, const std::wstring& text) override {
        text_ = text;
        markDirty();
        return true;
    }
    // The editor's own undo (what Ctrl+Z in it does): one step.
    void undoOnce() {
        text_ = undo_.back();
        undo_.pop_back();
    }
    std::wstring text_;
    std::vector<std::wstring> undo_;
};

struct Harness {
    fs::path dir = fs::temp_directory_path() /
                   ("class_edits_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    newui::RootView root{ nullptr, newui::Rect(0, 0, 800, 600), "root" };
    DocumentTabs* tabs = nullptr;
    TestOwner owner;
    ClassEdits* edits = nullptr;
    std::vector<std::vector<FileChange>> reported;

    Harness() {
        fs::create_directories(dir);
        tabs = new DocumentTabs([](DocumentType, HWND) -> std::unique_ptr<NativeEditor> { return std::make_unique<TextEditor>(); });
        root.addChild(tabs);
        tabs->setBounds(newui::Rect(0, 0, 800, 600));
        edits = owner.make<ClassEdits>();
        // What DocumentsController answers: the open tab, or a new one behind the one shown.
        edits->onEditorWanted.add([this](ClassEdits&, const std::wstring& path, bool& opened, NativeEditor*& editor) {
            if (const auto open = tabs->find(path)) {
                editor = tabs->editorAt(*open);
            } else {
                editor = tabs->openInBackground(path, DocumentType::CppSource);
                opened = editor != nullptr;
            }
            return newui::SyncReturn::Handled;
        });
        edits->onOpenEditorWanted.add([this](ClassEdits&, const std::wstring& path, NativeEditor*& editor) {
            const auto open = tabs->find(path);
            editor = open ? tabs->editorAt(*open) : nullptr;
            return newui::SyncReturn::Handled;
        });
        edits->onNewEditorWanted.add([this](ClassEdits&, const std::wstring& path, const std::wstring& text, NativeEditor*& editor) {
            editor = tabs->openNew(path, DocumentType::CppSource, [&](NativeEditor& made) { return made.loadNew(path, text); }, false);
            return newui::SyncReturn::Handled;
        });
        edits->onTabDone.add([this](ClassEdits&, const std::wstring& path) {
            if (const auto open = tabs->find(path)) {
                tabs->close(*open);
            }
            return newui::SyncReturn::Handled;
        });
        edits->onApplied.add([this](ClassEdits&, const std::vector<FileChange>& changes) {
            reported.push_back(changes);
            return newui::SyncReturn::Handled;
        });
        write("shape.h", "class Shape {\npublic:\n    int area() const;\n};\n");
        write("shape.cpp", "#include \"shape.h\"\nint Shape::area() const { return 1; }\n");
        write("closed.cpp", "// caf\xC3\xA9\nint x;\n");   // UTF-8: the planners count bytes, the editors UTF-16 units
    }
    ~Harness() {
        tabs->closeAll();
        root.destroy();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void write(const std::string& name, const std::string& text) { std::ofstream(dir / name, std::ios::binary) << text; }
    std::wstring path(const std::string& name) const { return (dir / name).wstring(); }
    std::string disk(const std::string& name) const {
        std::ifstream in(dir / name, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    TextEditor* editor(const std::string& name) const {
        const auto at = tabs->find(path(name));
        return at ? static_cast<TextEditor*>(tabs->editorAt(*at)) : nullptr;
    }
    std::string text(const std::string& name) const {
        TextEditor* e = editor(name);
        return e != nullptr ? newui::wideToUtf8(e->text_) : std::string("<not open>");
    }
    // The edit the tests make: a method declared in shape.h, its body changed in shape.cpp, `static` in closed.cpp.
    ClassEdit sample() const {
        ClassEdit edit;
        edit.label = "Add spin()";
        const std::string header = disk("shape.h");
        edit.files.push_back(ClassEditFile{ path("shape.h"), { ByteEdit{ header.find("};"), 0, "    void spin();\n" } } });
        const std::string source = "#include \"shape.h\"\nint Shape::area() const { return 1; }\n";
        edit.files.push_back(ClassEditFile{ path("shape.cpp"), { ByteEdit{ source.find("1;"), 1, "2" } } });
        edit.files.push_back(ClassEditFile{ path("closed.cpp"), { ByteEdit{ std::string("// caf\xC3\xA9\n").size(), 0, "static " } } });
        return edit;
    }
};

}  // namespace

TEST(ClassEdits, AnEditOverTwoOpenBuffersAndAClosedFileAppliesAndUndoesToIdenticalBytes) {
    Harness h;
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    // shape.cpp has unsaved typing: the edit goes into the buffer, around it.
    h.editor("shape.cpp")->replaceDocumentText(0, 0, L"// typed\n");
    const std::string headerBefore = h.text("shape.h");
    const std::string sourceBefore = h.text("shape.cpp");
    ClassEdit edit = h.sample();
    edit.files[1].edits[0].offset += std::string("// typed\n").size();   // planned on the buffer as it is

    std::string error;
    ASSERT_TRUE(h.edits->apply(edit, error)) << error;
    EXPECT_EQ(h.text("shape.h"), "class Shape {\npublic:\n    int area() const;\n    void spin();\n};\n");
    EXPECT_EQ(h.text("shape.cpp"), "// typed\n#include \"shape.h\"\nint Shape::area() const { return 2; }\n");
    EXPECT_EQ(h.text("closed.cpp"), "// caf\xC3\xA9\nstatic int x;\n");
    EXPECT_EQ(h.tabs->count(), 3u) << "closed.cpp opened";
    EXPECT_EQ(h.tabs->activePath(), h.path("shape.cpp")) << "in the background: the tab shown stays";
    EXPECT_EQ(h.disk("closed.cpp"), "// caf\xC3\xA9\nint x;\n") << "nothing saved";
    EXPECT_EQ(h.disk("shape.h"), headerBefore);
    EXPECT_TRUE(h.edits->canUndo());
    EXPECT_EQ(h.edits->undoLabel(), "Add spin()");
    ASSERT_EQ(h.reported.size(), 1u);
    EXPECT_EQ(h.reported[0].size(), 3u) << "each file goes to the MCP edit observer";

    // One step in each editor: its own undo takes back that file's part only.
    EXPECT_EQ(h.editor("shape.h")->undo_.size(), 1u);

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("shape.h"), headerBefore);
    EXPECT_EQ(h.text("shape.cpp"), sourceBefore) << "the unsaved typing stays";
    EXPECT_EQ(h.editor("closed.cpp"), nullptr) << "the tab it opened closes again";
    EXPECT_EQ(h.tabs->count(), 2u);
    EXPECT_FALSE(h.edits->canUndo());
    ASSERT_EQ(h.reported.size(), 2u);
    EXPECT_EQ(newui::wideToUtf8(h.reported[1][0].after), headerBefore) << "the undo is reported too";
}

namespace {

// What a script does: the text replaced in the open buffer, then recorded for its run.
std::uint64_t scriptReplaces(Harness& h, std::uint64_t run, const std::string& file, const std::wstring& from, const std::wstring& to) {
    TextEditor* editor = h.editor(file);
    FileChange change{ h.path(file), editor->text_, {} };
    editor->replaceDocumentText(editor->text_.find(from), from.size(), to);
    change.after = editor->text_;
    return h.edits->record(change, run, "Python: run " + std::to_string(run));
}

}  // namespace

TEST(ClassEdits, AScriptRunsEditsAreOneUndoStepWithItsClassEdits) {
    Harness h;
    h.edits->addCheck(ClassEdits::kTestCheck, &ClassEdits::testMarkerCheck);
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    scriptReplaces(h, 1, "shape.cpp", L"return 1", L"return 5");
    scriptReplaces(h, 1, "shape.h", L"area", L"size");
    ClassEdit edit = h.sample();
    edit.files.erase(edit.files.begin() + 1);   // shape.cpp: not as sample() expects it
    edit.files[0].edits.push_back(ByteEdit{ 0, 0, std::string("// ") + ClassEdits::kTestMarker + "\n" });
    edit.checks = { ClassEdits::kTestCheck };
    ASSERT_TRUE(h.edits->apply(edit, error)) << error;
    const std::uint64_t id = h.edits->joinRun(1, "Python: run 1");
    EXPECT_EQ(h.edits->diagnosticsOf(id).size(), 1u) << "the class edit's checks go with it";
    scriptReplaces(h, 1, "shape.h", L"size", L"extent");

    EXPECT_EQ(h.edits->undoLabel(), "Python: run 1");
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("shape.h"), h.disk("shape.h"));
    EXPECT_EQ(h.text("shape.cpp"), h.disk("shape.cpp"));
    EXPECT_FALSE(h.edits->canUndo());
    EXPECT_TRUE(h.edits->diagnostics().empty());
}

TEST(ClassEdits, UndoingACreatedFileTakesItsNewFoldersTooUnlessItChanged) {
    Harness h;
    namespace fs = std::filesystem;
    const fs::path top = fs::path(h.path("made"));
    const fs::path file = top / "sub" / "new.txt";
    const auto make = [&](std::uint64_t run) {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << "one\n";
        FileChange change;
        change.path = file.wstring();
        change.after = L"one\n";
        change.kind = FileChange::Kind::Created;
        change.madeFolder = top.wstring();
        h.edits->record(change, run, "Python: make");
    };
    std::string error;
    make(1);
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_FALSE(fs::exists(top)) << "with the folders made for it";

    make(2);
    std::ofstream(top / "sub" / "mine.txt") << "kept";
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_FALSE(fs::exists(file));
    EXPECT_TRUE(fs::exists(top / "sub" / "mine.txt"));

    make(3);
    std::ofstream(file, std::ios::binary) << "changed\n";
    EXPECT_FALSE(h.edits->undo(error)) << "changed since";
    EXPECT_TRUE(fs::exists(file));
    fs::remove(file);

    // Edited in its tab and not saved: the file still has its first text, and goes too.
    make(4);
    ASSERT_NE(h.tabs->open(file.wstring(), DocumentType::CppSource), nullptr);
    scriptReplaces(h, 4, "made/sub/new.txt", L"one", L"two");
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_FALSE(fs::exists(file));
}

TEST(ClassEdits, AScriptsUndoNeverTakesBackWhatSomeoneElseTypedMeanwhile) {
    Harness h;
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    scriptReplaces(h, 1, "shape.cpp", L"return 1", L"return 2");
    h.editor("shape.cpp")->replaceDocumentText(0, 0, L"// typed\n");
    const std::string typed = h.text("shape.cpp");
    scriptReplaces(h, 1, "shape.cpp", L"return 2", L"return 3");

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("shape.cpp"), typed) << "back to the typing, not past it";
    EXPECT_FALSE(h.edits->undo(error)) << "typed in since the script's first edit";
    EXPECT_EQ(h.text("shape.cpp"), typed);
}

TEST(ClassEdits, EachScriptRunIsItsOwnStepAndEditsThatCancelOutLeaveNone) {
    Harness h;
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    scriptReplaces(h, 1, "shape.cpp", L"return 1", L"return 2");
    scriptReplaces(h, 2, "shape.cpp", L"return 2", L"return 3");
    EXPECT_EQ(scriptReplaces(h, 2, "shape.cpp", L"return 3", L"return 2"), 0u);
    EXPECT_EQ(h.edits->undoLabel(), "Python: run 1");
    // Many edits don't push older steps out of the history.
    for (std::size_t i = 0; i < 2 * ClassEdits::kMaxUndo; ++i) {
        scriptReplaces(h, 3, "shape.cpp", L"return ", L"return 1");
    }
    ASSERT_TRUE(h.edits->undo(error)) << error;
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("shape.cpp"), h.disk("shape.cpp"));
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(ClassEdits, AFileEditedByHandSinceRefusesTheWholeUndoAndSaysWhich) {
    Harness h;
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    ASSERT_TRUE(h.edits->apply(h.sample(), error)) << error;
    const std::string headerAfter = h.text("shape.h");

    h.editor("closed.cpp")->replaceDocumentText(0, 0, L"// by hand\n");
    EXPECT_FALSE(h.edits->undo(error));
    EXPECT_NE(error.find("closed.cpp"), std::string::npos) << error;
    EXPECT_EQ(error.find("shape.h"), std::string::npos) << error;
    EXPECT_EQ(h.text("shape.h"), headerAfter) << "nothing undone";
    EXPECT_TRUE(h.edits->canUndo());

    // Ctrl+Z in one editor still undoes that file's part; that file then counts as undone, closed.cpp still refuses.
    h.editor("shape.h")->undoOnce();
    EXPECT_EQ(h.text("shape.h"), h.disk("shape.h"));
    EXPECT_FALSE(h.edits->undo(error));
    EXPECT_NE(error.find("closed.cpp"), std::string::npos) << error;
    EXPECT_EQ(error.find("shape.h"), std::string::npos) << "back to its text before the edit: " << error;
}

TEST(ClassEdits, AFileUndoneInItsOwnEditorCountsAsUndoneAndTheRestIsUndone) {
    Harness h;
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    ASSERT_TRUE(h.edits->apply(h.sample(), error)) << error;
    h.editor("shape.h")->undoOnce();   // Ctrl+Z in shape.h's editor
    const std::size_t shapeHSteps = h.editor("shape.h")->undo_.size();

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("shape.h"), h.disk("shape.h"));
    EXPECT_EQ(h.editor("shape.h")->undo_.size(), shapeHSteps) << "shape.h left alone: nothing to put back";
    EXPECT_EQ(h.text("shape.cpp"), h.disk("shape.cpp"));
    EXPECT_EQ(h.editor("closed.cpp"), nullptr) << "back to the disk text: its tab closes";
    EXPECT_FALSE(h.edits->canUndo());
    ASSERT_EQ(h.reported.size(), 2u);
    EXPECT_EQ(h.reported[1].size(), 2u) << "only the files it put back are reported";
}

TEST(ClassEdits, AnEditThatDoesNotFitOneFileChangesNoFile) {
    Harness h;
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ClassEdit edit = h.sample();
    edit.files[2].edits[0].offset = 7;   // inside the two bytes of the é
    std::string error;
    EXPECT_FALSE(h.edits->apply(edit, error));
    EXPECT_NE(error.find("closed.cpp"), std::string::npos) << error;
    EXPECT_EQ(h.text("shape.h"), h.disk("shape.h"));
    EXPECT_EQ(h.tabs->count(), 1u) << "the tabs it opened to check close again";
    EXPECT_FALSE(h.edits->canUndo());
    EXPECT_TRUE(h.reported.empty());
}

TEST(ClassEdits, ChecksRunAfterTheEditAndTheUndoTakesTheirDiagnosticsAway) {
    Harness h;
    h.edits->addCheck(ClassEdits::kTestCheck, &ClassEdits::testMarkerCheck);
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ClassEdit edit;
    edit.label = "Break it";
    edit.subjects = { "c:@S@Shape@F@area#1" };
    edit.checks = { ClassEdits::kTestCheck, "no-such-check" };
    const std::string header = h.disk("shape.h");
    edit.files.push_back(ClassEditFile{ h.path("shape.h"),
                                        { ByteEdit{ header.find("};"), 0, std::string("    int ") + ClassEdits::kTestMarker + ";\n" } } });
    const std::uint64_t before = h.edits->diagnosticsRun();
    std::string error;
    ASSERT_TRUE(h.edits->apply(edit, error)) << error;   // no run loop here: the checks ran before it returned

    ASSERT_EQ(h.edits->diagnostics().size(), 1u);
    const EditDiagnostic& found = h.edits->diagnostics()[0];
    EXPECT_EQ(found.path, h.path("shape.h"));
    EXPECT_EQ(found.line, 4u);
    EXPECT_EQ(found.column, 9u);
    EXPECT_EQ(found.symbolId, "c:@S@Shape@F@area#1");
    EXPECT_NE(found.message.find("Break it"), std::string::npos) << found.message;
    EXPECT_NE(h.edits->diagnosticsRun(), before);

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_TRUE(h.edits->diagnostics().empty());
}

namespace {

// An edit that puts `insert` at the end of `file`'s line 1, checked with the test check.
ClassEdit markerEdit(const Harness& h, const std::string& label, const std::string& file, const std::string& insert,
                     const std::string& subject) {
    ClassEdit edit;
    edit.label = label;
    edit.subjects = { subject };
    edit.checks = { ClassEdits::kTestCheck };
    const std::string text = h.text(file) == "<not open>" ? h.disk(file) : h.text(file);
    edit.files.push_back(ClassEditFile{ h.path(file), { ByteEdit{ text.find('\n'), 0, insert } } });
    return edit;
}

}  // namespace

TEST(ClassEdits, AnEditsDiagnosticsStayUntilTheProblemIsFixedWhateverEditsComeAfter) {
    Harness h;
    h.edits->addCheck(ClassEdits::kTestCheck, &ClassEdits::testMarkerCheck);
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    ASSERT_TRUE(h.edits->apply(markerEdit(h, "A", "shape.h", std::string(" // ") + ClassEdits::kTestMarker, "a"), error)) << error;
    ASSERT_EQ(h.edits->diagnostics().size(), 1u);

    // B is unrelated and finds nothing: A's error stays.
    ASSERT_TRUE(h.edits->apply(markerEdit(h, "B", "shape.cpp", " // fine", "b"), error)) << error;
    ASSERT_EQ(h.edits->diagnostics().size(), 1u);
    EXPECT_EQ(h.edits->diagnostics()[0].symbolId, "a");

    // A buffer that changes elsewhere doesn't clear it.
    h.editor("shape.cpp")->replaceDocumentText(0, 0, L"// typed\n");
    h.edits->recheck();
    ASSERT_EQ(h.edits->diagnostics().size(), 1u);

    // The marker removed by hand: A's check runs again and comes back empty.
    TextEditor* header = h.editor("shape.h");
    const std::size_t at = header->text_.find(newui::utf8ToWide(ClassEdits::kTestMarker));
    ASSERT_NE(at, std::wstring::npos);
    header->replaceDocumentText(at, std::string(ClassEdits::kTestMarker).size(), L"fixed");
    h.edits->recheck();
    EXPECT_TRUE(h.edits->diagnostics().empty());
}

TEST(ClassEdits, UndoingTheEditThatFoundTheProblemClearsItAndOnlyIt) {
    Harness h;
    h.edits->addCheck(ClassEdits::kTestCheck, &ClassEdits::testMarkerCheck);
    ASSERT_NE(h.tabs->open(h.path("shape.h"), DocumentType::CppSource), nullptr);
    ASSERT_NE(h.tabs->open(h.path("shape.cpp"), DocumentType::CppSource), nullptr);
    std::string error;
    ASSERT_TRUE(h.edits->apply(markerEdit(h, "A", "shape.h", std::string(" // ") + ClassEdits::kTestMarker, "a"), error)) << error;
    ASSERT_TRUE(h.edits->apply(markerEdit(h, "B", "shape.cpp", std::string(" // ") + ClassEdits::kTestMarker, "b"), error)) << error;
    ASSERT_EQ(h.edits->diagnostics().size(), 2u) << "both edits' diagnostics at once";

    ASSERT_TRUE(h.edits->undo(error)) << error;   // B
    ASSERT_EQ(h.edits->diagnostics().size(), 1u);
    EXPECT_EQ(h.edits->diagnostics()[0].symbolId, "a");
    ASSERT_TRUE(h.edits->undo(error)) << error;   // A
    EXPECT_TRUE(h.edits->diagnostics().empty());
}

namespace {

void onLoop(newui::RunLoop& loop, const std::function<void()>& fn) {
    std::promise<void> done;
    loop.post([&]() {
        fn();
        done.set_value();
    });
    done.get_future().wait();
}

}  // namespace

// The worker: a slow check doesn't hold up the UI thread or the next edit's checks, and polls its cancel flag.
TEST(ClassEditsWorker, ASecondEditReturnsAtOnceAndOnlyItsResultsArrive) {
    newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *loopThread.loop;
    loop.waitForStart();

    std::map<std::wstring, std::unique_ptr<TextEditor>> editors;
    editors[L"a.cpp"] = std::make_unique<TextEditor>();
    editors[L"a.cpp"]->text_ = L"int a;\n";
    editors[L"b.cpp"] = std::make_unique<TextEditor>();
    editors[L"b.cpp"]->text_ = L"int b;\n";
    std::atomic<int> slowRuns{ 0 };
    std::atomic<bool> sawCancel{ false };
    std::unique_ptr<TestOwner> owner;
    ClassEdits* edits = nullptr;
    onLoop(loop, [&]() {
        owner = std::make_unique<TestOwner>();
        edits = owner->make<ClassEdits>();
        edits->setRunLoop(&loop);
        auto find = [&editors](const std::wstring& path) {
            auto it = editors.find(path);
            return it != editors.end() ? static_cast<NativeEditor*>(it->second.get()) : nullptr;
        };
        edits->onEditorWanted.add([find](ClassEdits&, const std::wstring& path, bool&, NativeEditor*& editor) {
            editor = find(path);
            return newui::SyncReturn::Handled;
        });
        edits->onOpenEditorWanted.add([find](ClassEdits&, const std::wstring& path, NativeEditor*& editor) {
            editor = find(path);
            return newui::SyncReturn::Handled;
        });
        edits->addCheck(ClassEdits::kTestCheck, &ClassEdits::testMarkerCheck);
        edits->addCheck("slow", [&](const EditCheckInput& input) {
            ++slowRuns;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!input.cancelled() && std::chrono::steady_clock::now() < end) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            sawCancel = sawCancel || input.cancelled();
            return std::vector<EditDiagnostic>{ EditDiagnostic{ input.files.front().first, 1, 1, true, "slow", "" } };
        });
    });
    onLoop(loop, [&]() {
        ClassEdit slow;
        slow.label = "slow";
        slow.checks = { "slow" };
        slow.files.push_back(ClassEditFile{ L"a.cpp", { ByteEdit{ 0, 0, "// a\n" } } });
        std::string error;
        ASSERT_TRUE(edits->apply(slow, error)) << error;
    });
    const auto started = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (slowRuns.load() == 0 && std::chrono::steady_clock::now() < started) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(slowRuns.load(), 1);

    std::chrono::steady_clock::duration took{};
    onLoop(loop, [&]() {
        ClassEdit fast;
        fast.label = "fast";
        fast.checks = { ClassEdits::kTestCheck };
        fast.files.push_back(ClassEditFile{ L"b.cpp", { ByteEdit{ 0, 0, std::string("// ") + ClassEdits::kTestMarker + "\n" } } });
        std::string error;
        const auto t0 = std::chrono::steady_clock::now();
        ASSERT_TRUE(edits->apply(fast, error)) << error;
        took = std::chrono::steady_clock::now() - t0;
    });
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(took).count(), 100) << "apply() doesn't wait for the slow check";

    std::vector<EditDiagnostic> shown;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (shown.empty() && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        onLoop(loop, [&]() { shown = edits->diagnostics(); });
    }
    ASSERT_EQ(shown.size(), 1u);
    EXPECT_EQ(shown[0].path, L"b.cpp");
    EXPECT_TRUE(sawCancel.load()) << "the slow check saw its cancel flag";
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    onLoop(loop, [&]() { shown = edits->diagnostics(); });
    ASSERT_EQ(shown.size(), 1u) << "the slow check (running again after the new edit) hasn't reported";
    EXPECT_EQ(shown[0].path, L"b.cpp");

    onLoop(loop, [&]() { owner.reset(); });   // stops the worker: the slow check sees its cancel flag
    loop.quit();
    loopThread.thread.join();
}

// CL-3d: an edit that makes and deletes files.
TEST(ClassEditFiles, ANewFileIsAnUnsavedTabAndUndoTakesItAway) {
    Harness h;
    ClassEdit edit;
    edit.label = "Add class Polygon";
    edit.files.push_back(ClassEditFile{ h.path("polygon.h"), { ByteEdit{ 0, 0, "class Polygon {};\n" } }, ClassEditFile::Kind::Create });
    const std::string header = h.disk("shape.h");
    edit.files.push_back(ClassEditFile{ h.path("shape.h"), { ByteEdit{ 0, 0, "#include \"polygon.h\"\n" } } });
    std::string error;
    ASSERT_TRUE(h.edits->apply(edit, error)) << error;
    EXPECT_EQ(h.text("polygon.h"), "class Polygon {};\n");
    EXPECT_TRUE(h.editor("polygon.h")->isDirty());
    EXPECT_FALSE(fs::exists(h.dir / "polygon.h")) << "nothing is saved";
    ASSERT_EQ(h.reported.size(), 1u);
    EXPECT_EQ(h.reported[0][0].kind, FileChange::Kind::Created);

    // A second edit making it again is refused, and changes nothing.
    EXPECT_FALSE(h.edits->apply(edit, error));
    EXPECT_EQ(error, "polygon.h already exists");

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("polygon.h"), "<not open>");
    EXPECT_EQ(h.text("shape.h"), "<not open>") << "the tab it opened closes again";
    EXPECT_EQ(h.disk("shape.h"), header);
    ASSERT_EQ(h.reported.back().size(), 2u);
    EXPECT_EQ(h.reported.back()[1].kind, FileChange::Kind::Removed);
}

TEST(ClassEditFiles, ANewFileTypedInSinceIsntUndone) {
    Harness h;
    ClassEdit edit;
    edit.label = "Add class Polygon";
    edit.files.push_back(ClassEditFile{ h.path("polygon.h"), { ByteEdit{ 0, 0, "class Polygon {};\n" } }, ClassEditFile::Kind::Create });
    std::string error;
    ASSERT_TRUE(h.edits->apply(edit, error)) << error;
    h.editor("polygon.h")->replaceDocumentText(0, 0, L"// mine\n");
    EXPECT_FALSE(h.edits->undo(error));
    EXPECT_NE(error.find("polygon.h"), std::string::npos) << error;
}

TEST(ClassEditFiles, ARemovedFileIsDeletedAndUndoWritesItBack) {
    Harness h;
    const std::string before = h.disk("shape.cpp");
    ClassEdit edit;
    edit.label = "Make Shape a template";
    edit.files.push_back(ClassEditFile{ h.path("shape.cpp"), {}, ClassEditFile::Kind::Remove });
    edit.files.push_back(ClassEditFile{ h.path("shape.h"), { ByteEdit{ 0, 0, "template <typename T>\n" } } });
    std::string error;
    ASSERT_TRUE(h.edits->apply(edit, error)) << error;
    EXPECT_FALSE(fs::exists(h.dir / "shape.cpp"));
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.disk("shape.cpp"), before);
    EXPECT_EQ(h.text("shape.h"), "<not open>") << "the tab the edit opened closes again";
}
