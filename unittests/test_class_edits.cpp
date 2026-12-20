// Class edits (docs/class-view-plan.md §5.1, CL-3a): one edit over several files, applied to the open buffers (a
// closed file gets a background tab, nothing is saved), undone as one step with the "changed since" check, and the
// checks that run after it. The editors are fakes with plain text and their own undo.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <newui/rootview.h>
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

    // Ctrl+Z in one editor still undoes that file's part.
    h.editor("shape.h")->undoOnce();
    EXPECT_EQ(h.text("shape.h"), h.disk("shape.h"));
    EXPECT_FALSE(h.edits->undo(error)) << "still refused: two files changed since now";
    EXPECT_NE(error.find("shape.h"), std::string::npos) << error;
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
