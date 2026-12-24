// Member edits through the language back end (docs/class-view-plan.md §5.1, §5.2, CL-3b): a view's request planned by
// the C++ back end into one class edit, applied to the buffers and undone to the same bytes, and the checks that read
// the code through classmodel::CodeIndex (here a fake one) and the class model.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <iterator>
#include <map>
#include <memory>

#include <classmodel/codeindex.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include "../3rdparty/newui/unittests/testowner.h"
#include "../extension/NativeEditControls/ClassEdits.h"
#include "../extension/NativeEditControls/ClassTools.h"
#include "../extension/NativeEditControls/CppClassEditBackend.h"
#include "../extension/NativeEditControls/DocumentTabs.h"
#include "../extension/NativeEditControls/ExplorerClasses.h"
#include "../extension/NativeEditControls/ProblemList.h"
#include "../extension/NativeEditControls/WorkspaceInfo.h"

#include <cmakemodel/model.h>
#include <cpptools/classprovider.h>
#include <cpptools/projectindex.h>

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
    bool save(const wchar_t* path, std::size_t length) override {
        std::ofstream out(fs::path(std::wstring(path, length)), std::ios::binary);
        out << newui::wideToUtf8(text_);
        if (!out) {
            return false;
        }
        clearDirty();
        return true;
    }
    bool execCommand(EditorCommand, std::uint32_t, const EditorCommandArgs*) override { return false; }
    bool loadNew(const std::wstring&, const std::wstring& text) override {
        text_ = text;
        markDirty();
        return true;
    }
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
        text_ = changed;
        markDirty();
        return true;
    }
    void showBuildProblems(const std::string& source, std::uint64_t, const std::vector<BuildProblem>& problems) override {
        marks_[source] = problems.size();
    }
    std::wstring text_;
    std::map<std::string, std::size_t> marks_;   // problems shown, by source
};

const char* kHeader =
    "class Shape {\n"
    "public:\n"
    "    int area() const;\n"
    "    Shape* shapeAt(int x, int y);\n"
    "    MACRO_MADE(thing)\n"
    "private:\n"
    "    int size_ = 0;\n"
    "    int count_ = 0;\n"
    "};\n";
const char* kSource =
    "#include \"geo.h\"\n"
    "\n"
    "int Shape::area() const\n"
    "{\n"
    "    return shapeAt(0, 0) != nullptr;\n"
    "}\n"
    "\n"
    "Shape* Shape::shapeAt(int x, int y)\n"
    "{\n"
    "    return this;\n"
    "}\n";

const std::string kShape = "c:@S@Shape";
const std::string kCircle = "c:@S@Circle";
const std::string kShapeAt = "c:@S@Shape@F@shapeAt#I#I#";
const std::string kArea = "c:@S@Shape@F@area#1";
const std::string kSize = "c:@S@Shape@FI@size_";
const std::string kCount = "c:@S@Shape@FI@count_";
const std::string kThing = "c:@S@Shape@F@thing#";

// The code as the checks see it: references to shapeAt from a free function, from Shape::area and from Circle::draw.
class FakeIndex : public classmodel::CodeIndex {
public:
    std::string geo;      // geo.cpp
    std::string user;     // user.cpp
    std::string circle;   // circle.cpp
    std::string header;   // geo.h, for the cross-check
    std::vector<classmodel::CodeDeclaration> headerDecls;
    bool readsHeader = false;   // readText says it read exactly the header's text

    std::vector<classmodel::CodeReference> referencesTo(const std::string& id) const override {
        std::vector<classmodel::CodeReference> out;
        if (id == kShapeAt) {
            out.push_back(ref(geo, 5, 60));
            out.push_back(ref(user, 3, 40));
            out.push_back(ref(circle, 4, 70));
        }
        return out;
    }
    std::vector<classmodel::CodeDeclaration> declarationsOf(const std::string& id) const override {
        std::vector<classmodel::CodeDeclaration> out;
        if (id == kShape || id == kCircle) {
            classmodel::CodeDeclaration d;
            d.id = id;
            d.kind = classmodel::DeclarationKind::Type;
            out.push_back(d);
        }
        return out;
    }
    std::vector<classmodel::CodeDeclaration> membersOf(const std::string&) const override { return {}; }
    std::vector<classmodel::CodeDeclaration> declarationsIn(const std::string& file) const override {
        std::vector<classmodel::CodeDeclaration> out;
        if (file == header) {
            return headerDecls;
        }
        if (file == geo) {
            out.push_back(decl(kArea, "area", "Shape::area", classmodel::DeclarationKind::Method, kShape, 30, 90));
        } else if (file == user) {
            out.push_back(decl("c:@F@useIt", "useIt", "useIt", classmodel::DeclarationKind::Function, "", 20, 80));
        } else if (file == circle) {
            out.push_back(decl("c:@S@Circle@F@draw#", "draw", "Circle::draw", classmodel::DeclarationKind::Method, kCircle, 40, 100));
        }
        return out;
    }
    bool sameAs(const classmodel::CodeIndex& other) const override { return &other == this; }
    bool readText(const std::string& file, const std::string&) const override { return readsHeader && file == header; }

    static classmodel::CodeDeclaration decl(const std::string& id, const std::string& name, const std::string& qualified,
                                            classmodel::DeclarationKind kind, const std::string& parent, std::size_t start,
                                            std::size_t end) {
        classmodel::CodeDeclaration d;
        d.id = id;
        d.name = name;
        d.qualifiedName = qualified;
        d.kind = kind;
        d.parentId = parent;
        d.startOffset = start;
        d.endOffset = end;
        return d;
    }

private:
    static classmodel::CodeReference ref(const std::string& file, std::size_t line, std::size_t offset) {
        classmodel::CodeReference r;
        r.file = file;
        r.line = line;
        r.column = 12;
        r.offset = offset;
        r.endOffset = offset + 7;
        r.use = classmodel::ReferenceUse::Call;
        return r;
    }
};

classmodel::SourceRange at(const fs::path& file, std::size_t line) {
    classmodel::SourceRange r;
    r.file = file.generic_u8string();
    r.line = line;
    return r;
}

struct Harness {
    fs::path dir = fs::temp_directory_path() /
                   ("member_edits_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    newui::RootView root{ nullptr, newui::Rect(0, 0, 800, 600), "root" };
    DocumentTabs* tabs = nullptr;
    TestOwner owner;
    ClassEdits* edits = nullptr;
    CppClassEditBackend* backend = nullptr;
    std::shared_ptr<FakeIndex> index = std::make_shared<FakeIndex>();
    std::shared_ptr<const classmodel::CodeIndex> codeIndex = index;   // what the checks read (a real index in some tests)
    std::shared_ptr<ClassSnapshot> classes = std::make_shared<ClassSnapshot>();
    cpptools::ProjectIndex real;
    std::size_t reindexed = 0;   // times an edit asked for the index to read a file again
    std::function<std::shared_ptr<const classmodel::CodeIndex>(const std::string&, const std::string&)> refresh;
    std::vector<std::string> unindexed;   // what onUnindexedFilesWanted answers
    // onReloadAsked: how it answers (unset: not at all), how often it was asked, and the label it named.
    std::optional<bool> reloadAnswer;
    std::size_t reloadAsks = 0;
    std::string reloadAskedFor;

    Harness() {
        fs::create_directories(dir);
        std::ofstream(dir / "geo.h", std::ios::binary) << kHeader;
        std::ofstream(dir / "geo.cpp", std::ios::binary) << kSource;
        index->geo = (dir / "geo.cpp").generic_u8string();
        index->user = (dir / "user.cpp").generic_u8string();
        index->circle = (dir / "circle.cpp").generic_u8string();
        index->header = (dir / "geo.h").generic_u8string();

        auto shape = std::make_shared<classmodel::Type>();
        shape->id = kShape;
        shape->name = shape->qualifiedName = "Shape";
        shape->language = "c++";
        shape->definition = at(dir / "geo.h", 1);
        shape->decl = *shape->definition;
        auto method = [&](const std::string& id, const std::string& name, std::size_t line, std::size_t defLine) {
            classmodel::Method m;
            m.id = id;
            m.name = name;
            m.signature = name + "()";
            m.access = classmodel::Access::Public;
            m.decl = at(dir / "geo.h", line);
            if (defLine > 0) {
                m.definition = at(dir / "geo.cpp", defLine);
            }
            return m;
        };
        shape->methods.push_back(method(kArea, "area", 3, 3));
        shape->methods.push_back(method(kShapeAt, "shapeAt", 4, 8));
        classmodel::Method thing = method(kThing, "thing", 5, 0);
        thing.origin = classmodel::Origin::Macro;
        shape->methods.push_back(thing);
        classmodel::Field size;
        size.id = kSize;
        size.name = "size_";
        size.access = classmodel::Access::Private;
        size.decl = at(dir / "geo.h", 7);
        shape->fields.push_back(size);
        size.id = kCount;
        size.name = "count_";
        size.decl = at(dir / "geo.h", 8);
        shape->fields.push_back(size);
        auto circle = std::make_shared<classmodel::Type>();
        circle->id = kCircle;
        circle->name = circle->qualifiedName = "Circle";
        circle->language = "c++";
        circle->baseIds = { kShape };
        classes->types[kShape] = shape;
        classes->types[kCircle] = circle;

        tabs = new DocumentTabs([](DocumentType, HWND) -> std::unique_ptr<NativeEditor> { return std::make_unique<TextEditor>(); });
        root.addChild(tabs);
        tabs->setBounds(newui::Rect(0, 0, 800, 600));
        edits = owner.make<ClassEdits>();
        auto cpp = std::make_unique<CppClassEditBackend>();
        backend = cpp.get();
        backend->setFlagsProvider([](const std::string&) { return std::vector<std::string>{ "-std=c++17", "-xc++" }; });
        edits->addBackend(std::move(cpp));
        edits->onEditorWanted.add([this](ClassEdits&, const std::wstring& path, bool& opened, NativeEditor*& editor) {
            if (NativeEditor* buffer = tabs->bufferFor(path)) {
                editor = buffer;
            } else {
                editor = tabs->openInBackground(path, DocumentType::CppSource);
                opened = editor != nullptr;
            }
            return newui::SyncReturn::Handled;
        });
        edits->onOpenEditorWanted.add([this](ClassEdits&, const std::wstring& path, NativeEditor*& editor) {
            editor = tabs->bufferFor(path);
            return newui::SyncReturn::Handled;
        });
        edits->onHiddenEditorWanted.add([this](ClassEdits&, const std::wstring& path, std::uint64_t id, const std::string& label,
                                               NativeEditor*& editor) {
            editor = tabs->openHidden(path, DocumentType::CppSource, id, label);
            return newui::SyncReturn::Handled;
        });
        edits->onHiddenDone.add([this](ClassEdits&, const std::wstring& path) {
            if (const auto hidden = tabs->findHidden(path)) {
                tabs->closeHidden(*hidden);
            }
            return newui::SyncReturn::Handled;
        });
        edits->onIndexRefreshWanted.add([this](ClassEdits&, const std::string& file, const std::string& text,
                                               std::shared_ptr<const classmodel::CodeIndex>& fresh) {
            ++reindexed;
            if (refresh) {
                fresh = refresh(file, text);
            }
            return newui::SyncReturn::Handled;
        });
        // A hidden buffer's file changed on disk: the rule the IDE uses (DocumentsController), the question answered here.
        tabs->onHiddenChangedOnDisk.add([this](DocumentTabs&, const std::wstring& path, bool& reload) {
            std::string from;
            reload = edits->reloadHidden(path, from);
            return newui::SyncReturn::Handled;
        });
        edits->onReloadAsked.add([this](ClassEdits&, const std::wstring&, const std::string& label, bool& reload) {
            ++reloadAsks;
            reloadAskedFor = label;
            if (!reloadAnswer.has_value()) {
                return newui::SyncReturn::Ignored;
            }
            reload = *reloadAnswer;
            return newui::SyncReturn::Handled;
        });
        edits->onUnindexedFilesWanted.add([this](ClassEdits&, std::vector<std::string>& files) {
            files = unindexed;
            return newui::SyncReturn::Handled;
        });
        edits->onTabDone.add([this](ClassEdits&, const std::wstring& path) {
            if (const auto open = tabs->find(path)) {
                tabs->close(*open);
            }
            return newui::SyncReturn::Handled;
        });
        edits->onContextWanted.add([this](ClassEdits&, std::shared_ptr<const classmodel::CodeIndex>& i,
                                          std::shared_ptr<const ClassSnapshot>& c) {
            i = codeIndex;
            c = classes;
            return newui::SyncReturn::Handled;
        });
    }
    ~Harness() {
        tabs->closeAll();
        root.destroy();
        // A hidden buffer opened as a tab handed its published text to the editor; the fake editor never clears it.
        const std::string mine = cpptools::ProjectIndex::normalizePath(dir.generic_u8string());
        for (const auto& entry : WorkspaceInfo::instance().unsavedTexts()) {
            if (entry.first.rfind(mine, 0) == 0) {
                WorkspaceInfo::instance().setUnsavedText(entry.first, nullptr);
            }
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    std::wstring path(const std::string& name) const { return fs::path(dir / name).make_preferred().wstring(); }
    std::string text(const std::string& name) const {
        const auto open = tabs->find(path(name));
        if (!open) {
            std::ifstream in(dir / name, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        std::wstring t;
        tabs->editorAt(*open)->documentText(t);
        return newui::wideToUtf8(t);
    }
    // The buffer's text: a tab's or a hidden buffer's, else the disk's.
    std::string buffer(const std::string& name) const {
        if (NativeEditor* editor = tabs->bufferFor(path(name))) {
            std::wstring t;
            editor->documentText(t);
            return newui::wideToUtf8(t);
        }
        return text(name);
    }
    bool request(MemberEditRequest r, std::string* error = nullptr) {
        std::string why;
        const bool ok = edits->request(r, why);
        if (error != nullptr) {
            *error = why;
        }
        return ok;
    }
    void write(const std::string& name, const std::string& text) const { std::ofstream(dir / name, std::ios::binary) << text; }
    // Replaces a file's text in its open buffer (as typing would) and lets the checks run again.
    void type(const std::string& name, const std::string& text) {
        bool opened = false;
        NativeEditor* editor = nullptr;
        edits->onEditorWanted.syncCallFirst(*edits, path(name), opened, editor);
        std::wstring now;
        editor->documentText(now);
        editor->replaceDocumentText(0, now.size(), newui::utf8ToWide(text));
        edits->recheck();
    }
    // The checks read a real index and class model of `files` (written first) instead of the fakes.
    void useRealCode(const std::vector<std::pair<std::string, std::string>>& files) {
        std::vector<std::string> paths;
        for (const auto& f : files) {
            write(f.first, f.second);
            paths.push_back((dir / f.first).generic_u8string());
        }
        real.setFlagsProvider([](const std::string&) { return std::vector<std::string>{ "-std=c++17", "-xc++" }; });
        real.indexFiles(paths, {}, 2);
        codeIndex = real.snapshot();
        refresh = [this](const std::string& file, const std::string& text) {
            real.updateFile(file, &text);
            return std::shared_ptr<const classmodel::CodeIndex>(real.snapshot());
        };
        cpptools::CppClassProvider provider(real);
        classes->types.clear();
        for (classmodel::Type& t : provider.typesOfIndexed(paths)) {
            const std::string id = t.id;
            classes->types[id] = std::make_shared<classmodel::Type>(std::move(t));
        }
    }
    const classmodel::Type* classNamed(const std::string& name) const {
        for (const auto& t : classes->types) {
            if (t.second->name == name) {
                return t.second.get();
            }
        }
        return nullptr;
    }
    std::string member(const std::string& className, const std::string& name) const {
        const classmodel::Type* t = classNamed(className);
        if (t == nullptr) {
            return std::string();
        }
        for (const classmodel::Method& m : t->methods) {
            if (m.name == name) {
                return m.id;
            }
        }
        for (const classmodel::Field& f : t->fields) {
            if (f.name == name) {
                return f.id;
            }
        }
        return std::string();
    }
    // The errors in `file` (by name), each "line: message".
    std::vector<std::string> errorsIn(const std::string& name) const {
        std::vector<std::string> out;
        for (const EditDiagnostic& d : edits->diagnostics()) {
            if (d.isError && newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(d.path))) ==
                                 newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(path(name))))) {
                out.push_back(std::to_string(d.line) + ": " + d.message);
            }
        }
        return out;
    }
    std::string all() const {
        std::string out;
        for (const EditDiagnostic& d : edits->diagnostics()) {
            out += newui::wideToUtf8(d.path) + ":" + std::to_string(d.line) + ": " + d.message + "\n";
        }
        return out;
    }
    std::vector<std::string> messages(bool errors) const {
        std::vector<std::string> out;
        for (const EditDiagnostic& d : edits->diagnostics()) {
            if (d.isError == errors) {
                out.push_back(d.message);
            }
        }
        return out;
    }
};

MemberEditRequest access(const std::string& member, classmodel::Access to, bool moveField = false) {
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Access;
    r.classId = kShape;
    r.memberId = member;
    r.access = to;
    r.moveField = moveField;
    return r;
}

}  // namespace

TEST(MemberEditBackend, MakingShapeAtPrivateReportsEachUseOutsideTheClassAndUndoesToTheSameBytes) {
    Harness h;
    std::string error;
    ASSERT_TRUE(h.request(access(kShapeAt, classmodel::Access::Private), &error)) << error;
    EXPECT_EQ(h.text("geo.h"),
              "class Shape {\npublic:\n    int area() const;\n    MACRO_MADE(thing)\nprivate:\n    int size_ = 0;\n"
              "    int count_ = 0;\n    Shape* shapeAt(int x, int y);\n};\n");
    EXPECT_EQ(h.text("geo.cpp"), kSource) << "the definition doesn't change";
    EXPECT_EQ(h.edits->undoLabel(), "Make shapeAt private");
    // Shape::area may call it; useIt and Circle::draw may not.
    const std::vector<EditDiagnostic> found = h.edits->diagnostics();
    ASSERT_EQ(found.size(), 2u) << (found.empty() ? std::string() : found[0].message);
    EXPECT_EQ(found[0].message, "'shapeAt' is private in Shape: used in useIt");
    EXPECT_EQ(found[0].path, h.path("user.cpp"));
    EXPECT_EQ(found[0].line, 3u);
    EXPECT_EQ(found[0].symbolId, kShapeAt) << "on the member's row too";
    EXPECT_EQ(found[1].message, "'shapeAt' is private in Shape: used in Circle::draw");

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("geo.h"), kHeader) << "identical bytes";
    EXPECT_TRUE(h.edits->diagnostics().empty());
}

TEST(MemberEditBackend, ProtectedStillLetsDerivedClassesIn) {
    Harness h;
    ASSERT_TRUE(h.request(access(kShapeAt, classmodel::Access::Protected)));
    EXPECT_EQ(h.messages(true), (std::vector<std::string>{ "'shapeAt' is protected in Shape: used in useIt" }));
}

TEST(MemberEditBackend, AnEditKeepsTheBuffersUnsavedChangesAndUndoGivesThemBack) {
    Harness h;
    bool opened = false;
    NativeEditor* editor = nullptr;
    h.edits->onEditorWanted.syncCallFirst(*h.edits, h.path("geo.h"), opened, editor);
    ASSERT_NE(editor, nullptr);
    ASSERT_TRUE(editor->replaceDocumentText(0, 0, L"// unsaved\n"));
    const std::string unsaved = h.text("geo.h");
    // Line numbers in the model are one behind the buffer now: the planners still find the member by name. (The label
    // above size_ goes: what is above it is public already.)
    std::string error;
    ASSERT_TRUE(h.request(access(kSize, classmodel::Access::Public), &error)) << error;
    EXPECT_EQ(h.text("geo.h"), "// unsaved\nclass Shape {\npublic:\n    int area() const;\n    Shape* shapeAt(int x, int y);\n"
                               "    MACRO_MADE(thing)\n    int size_ = 0;\nprivate:\n    int count_ = 0;\n};\n");
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("geo.h"), unsaved);
}

TEST(MemberEditBackend, FieldNotesTheDataMemberMadePublicAndTheLayoutChange) {
    Harness h;
    ASSERT_TRUE(h.request(access(kSize, classmodel::Access::Public)));
    EXPECT_EQ(h.messages(false), (std::vector<std::string>{ "'size_' is a public data member now" }));
    std::string error;
    ASSERT_TRUE(h.edits->undo(error)) << error;

    // Shift: count_ moves to the end of public, ahead of size_. The layout note lasts while the order differs.
    ASSERT_TRUE(h.request(access(kCount, classmodel::Access::Public, true), &error)) << error;
    EXPECT_EQ(h.text("geo.h"), "class Shape {\npublic:\n    int area() const;\n    Shape* shapeAt(int x, int y);\n"
                               "    MACRO_MADE(thing)\n    int count_ = 0;\nprivate:\n    int size_ = 0;\n};\n");
    const std::vector<std::string> notes = h.messages(false);
    ASSERT_EQ(notes.size(), 2u);
    EXPECT_EQ(notes[0], "'count_' is a public data member now");
    EXPECT_NE(notes[1].find("the layout of Shape changed"), std::string::npos) << notes[1];
}

TEST(MemberEditBackend, MembersFromMacrosAreNotEditedAndTheReasonIsGiven) {
    Harness h;
    std::string error;
    EXPECT_FALSE(h.request(access(kThing, classmodel::Access::Private), &error));
    EXPECT_EQ(error, "'thing' can't be edited here: it comes from a macro expansion: edit the macro");
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(MemberEditBackend, AnotherLanguageWithoutABackEndIsRefused) {
    Harness h;
    auto bob = std::make_shared<classmodel::Type>(*h.classes->types[kShape]);
    bob->language = "bob";
    h.classes->types[kShape] = bob;
    std::string error;
    EXPECT_FALSE(h.request(access(kShapeAt, classmodel::Access::Private), &error));
    EXPECT_EQ(error, "classes in bob can't be edited here yet");
    EXPECT_EQ(h.edits->backendFor("c++")->language(), "c++");
}

TEST(MemberEditBackend, ToggleAddAndDeleteGoThroughTheBackEnd) {
    Harness h;
    std::string error;
    MemberEditRequest t;
    t.op = MemberEditRequest::Op::Toggle;
    t.classId = kShape;
    t.memberId = kArea;
    t.toggle = MemberEditRequest::Toggle::Const;
    t.on = false;
    ASSERT_TRUE(h.request(t, &error)) << error;
    EXPECT_NE(h.text("geo.h").find("    int area();\n"), std::string::npos);
    EXPECT_NE(h.text("geo.cpp").find("int Shape::area()\n{"), std::string::npos);
    EXPECT_EQ(h.edits->undoLabel(), "Make area not const");
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("geo.cpp"), kSource);

    MemberEditRequest add;
    add.op = MemberEditRequest::Op::AddMethod;
    add.classId = kShape;
    add.access = classmodel::Access::Public;
    add.text = "void grow(int by)";
    ASSERT_TRUE(h.request(add, &error)) << error;
    EXPECT_EQ(h.text("geo.cpp"), std::string(kSource) + "\nvoid Shape::grow(int by)\n{\n}\n") << "after the class's last definition";

    MemberEditRequest del;
    del.op = MemberEditRequest::Op::Delete;
    del.classId = kShape;
    del.memberId = kShapeAt;
    ASSERT_TRUE(h.request(del, &error)) << error;
    EXPECT_EQ(h.text("geo.h").find("shapeAt"), std::string::npos);
    EXPECT_EQ(h.text("geo.cpp").find("shapeAt(int x"), std::string::npos);
    ASSERT_TRUE(h.edits->undo(error)) << error;
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.text("geo.h"), kHeader);
    EXPECT_EQ(h.text("geo.cpp"), kSource);
}

// CL-3b follow-ups: delete, compile and cross-checks.

namespace {

// The uses of shapeAt that FakeIndex reports, as files.
void writeUses(Harness& h) {
    h.write("user.cpp", "#include \"geo.h\"\n\nint useIt(Shape& s) { return s.shapeAt(1, 2) != nullptr; }\n");
    h.write("circle.cpp", "#include \"geo.h\"\nstruct Circle : Shape {\n    void draw()\n    { shapeAt(0, 0); }\n};\n");
}

MemberEditRequest deletion(const std::string& classId, const std::string& member) {
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Delete;
    r.classId = classId;
    r.memberId = member;
    return r;
}

MemberEditRequest toggle(const std::string& classId, const std::string& member, MemberEditRequest::Toggle which, bool on) {
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Toggle;
    r.classId = classId;
    r.memberId = member;
    r.toggle = which;
    r.on = on;
    return r;
}

bool hasLine(const std::vector<std::string>& errors, std::size_t line, const std::string& part) {
    for (const std::string& e : errors) {
        if (e.rfind(std::to_string(line) + ": ", 0) == 0 && e.find(part) != std::string::npos) {
            return true;
        }
    }
    return false;
}

}  // namespace

TEST(MemberEditBackend, DeletingAMemberStillUsedIsAnErrorAtEachUseUntilTheUsesAreGone) {
    Harness h;
    writeUses(h);
    std::string error;
    ASSERT_TRUE(h.request(deletion(kShape, kShapeAt), &error)) << error;
    const std::vector<EditDiagnostic> found = h.edits->diagnostics();
    ASSERT_EQ(found.size(), 3u) << h.all();
    EXPECT_EQ(found[0].message, "'shapeAt' was deleted from Shape: used in Shape::area");
    EXPECT_EQ(found[0].path, h.path("geo.cpp"));
    EXPECT_EQ(found[0].line, 5u);
    EXPECT_EQ(found[0].symbolId, kShape) << "on the class's row: the member's is gone";
    EXPECT_EQ(found[1].message, "'shapeAt' was deleted from Shape: used in useIt");
    EXPECT_EQ(found[1].path, h.path("user.cpp"));
    EXPECT_EQ(found[1].line, 3u);
    EXPECT_EQ(found[1].column, 32u);
    EXPECT_EQ(found[2].message, "'shapeAt' was deleted from Shape: used in Circle::draw");

    // A use taken out stops being reported; a line added above another moves its error with it.
    h.type("user.cpp", "#include \"geo.h\"\n\nint useIt(Shape& s) { return 0; }\n");
    h.type("circle.cpp", "#include \"geo.h\"\n// moved\nstruct Circle : Shape {\n    void draw()\n    { shapeAt(0, 0); }\n};\n");
    std::vector<std::string> left = h.messages(true);
    ASSERT_EQ(left.size(), 2u) << h.all();
    EXPECT_EQ(h.errorsIn("circle.cpp"), (std::vector<std::string>{ "5: 'shapeAt' was deleted from Shape: used in Circle::draw" }));

    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_TRUE(h.edits->diagnostics().empty()) << h.all();
}

TEST(MemberEditBackend, DeleteErrorsGoWhenTheLastUseGoes) {
    Harness h;
    writeUses(h);
    std::string error;
    ASSERT_TRUE(h.request(deletion(kShape, kShapeAt), &error)) << error;
    ASSERT_EQ(h.messages(true).size(), 3u) << h.all();
    h.type("geo.cpp", "#include \"geo.h\"\n\nint Shape::area() const\n{\n    return 0;\n}\n");
    h.type("user.cpp", "#include \"geo.h\"\n");
    h.type("circle.cpp", "#include \"geo.h\"\n");
    EXPECT_TRUE(h.edits->diagnostics().empty()) << h.all();
    EXPECT_TRUE(h.edits->canUndo());
}

TEST(MemberEditBackend, CompileCheckConstRemovedBreaksACallOnAConstObject) {
    Harness h;
    h.useRealCode({ { "geo.h", "class Shape {\npublic:\n    int area() const;\n    int size_ = 0;\n};\n" },
                    { "geo.cpp", "#include \"geo.h\"\nint Shape::area() const { return size_; }\n" },
                    { "user.cpp", "#include \"geo.h\"\nint measure(const Shape& s)\n{\n    return s.area();\n}\n" } });
    const std::string shape = h.classNamed("Shape") != nullptr ? h.classNamed("Shape")->id : std::string();
    const std::string area = h.member("Shape", "area");
    ASSERT_FALSE(area.empty());
    std::string error;
    ASSERT_TRUE(h.request(toggle(shape, area, MemberEditRequest::Toggle::Const, false), &error)) << error;
    const std::vector<std::string> errors = h.errorsIn("user.cpp");
    EXPECT_TRUE(hasLine(errors, 4, "not marked const")) << h.all();
    EXPECT_TRUE(h.errorsIn("geo.cpp").empty()) << "the definition changed with it: " << h.all();
    for (const EditDiagnostic& d : h.edits->diagnostics()) {
        EXPECT_EQ(d.symbolId, area) << "on the member's row";
    }
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_TRUE(h.edits->diagnostics().empty()) << h.all();
}

TEST(MemberEditBackend, CompileCheckPureAddedBreaksNewShape) {
    Harness h;
    h.useRealCode({ { "geo.h", "class Shape {\npublic:\n    virtual int area() const;\n};\n" },
                    { "geo.cpp", "#include \"geo.h\"\nint Shape::area() const { return 0; }\n" },
                    { "user.cpp", "#include \"geo.h\"\nShape* make()\n{\n    return new Shape;\n}\n" } });
    const std::string shape = h.classNamed("Shape") != nullptr ? h.classNamed("Shape")->id : std::string();
    const std::string area = h.member("Shape", "area");
    ASSERT_FALSE(area.empty());
    std::string error;
    ASSERT_TRUE(h.request(toggle(shape, area, MemberEditRequest::Toggle::Pure, true), &error)) << error;
    EXPECT_TRUE(hasLine(h.errorsIn("user.cpp"), 4, "abstract class")) << h.all();
}

TEST(MemberEditBackend, CompileCheckStaticAddedBreaksABodyUsingAField) {
    Harness h;
    h.useRealCode({ { "geo.h", "class Shape {\npublic:\n    int grow();\n    int size_ = 0;\n};\n" },
                    { "geo.cpp", "#include \"geo.h\"\nint Shape::grow()\n{\n    return size_ + 1;\n}\n" } });
    const std::string shape = h.classNamed("Shape") != nullptr ? h.classNamed("Shape")->id : std::string();
    const std::string grow = h.member("Shape", "grow");
    ASSERT_FALSE(grow.empty());
    std::string error;
    ASSERT_TRUE(h.request(toggle(shape, grow, MemberEditRequest::Toggle::Static, true), &error)) << error;
    EXPECT_TRUE(hasLine(h.errorsIn("geo.cpp"), 4, "size_")) << h.all();
    // Fixed by hand: the error goes.
    h.type("geo.cpp", "#include \"geo.h\"\nint Shape::grow()\n{\n    return 1;\n}\n");
    EXPECT_TRUE(h.edits->diagnostics().empty()) << h.all();
}

TEST(MemberEditBackend, TheCompileCheckSaysWhenItWasCapped) {
    Harness h;
    std::vector<std::pair<std::string, std::string>> files = {
        { "geo.h", "class Shape {\npublic:\n    int area() const;\n};\n" },
        { "geo.cpp", "#include \"geo.h\"\nint Shape::area() const { return 0; }\n" } };
    for (std::size_t i = 0; i < CppClassEditBackend::kMaxCompileFiles + 2; ++i) {
        files.push_back({ "use" + std::to_string(i) + ".cpp",
                          "#include \"geo.h\"\nint use" + std::to_string(i) + "(const Shape& s) { return s.area(); }\n" });
    }
    h.useRealCode(files);
    const std::string shape = h.classNamed("Shape") != nullptr ? h.classNamed("Shape")->id : std::string();
    std::string error;
    ASSERT_TRUE(h.request(toggle(shape, h.member("Shape", "area"), MemberEditRequest::Toggle::Const, false), &error)) << error;
    const std::vector<std::string> notes = h.messages(false);
    ASSERT_EQ(notes.size(), 1u) << h.all();
    EXPECT_EQ(notes[0], "the compile check read 20 of 24 files (those nearest geo.h)");
    EXPECT_EQ(h.messages(true).size(), 18u) << "the uses in the files it read: " << h.all();
}

TEST(MemberEditBackend, AClassBodyThatDisagreesWithTheIndexIsRefused) {
    Harness h;
    // The index says area spans size_'s line: the scanner and the index read the class differently.
    const std::string header = kHeader;
    const std::size_t size = header.find("int size_");
    classmodel::CodeDeclaration area = FakeIndex::decl(kArea, "area", "Shape::area", classmodel::DeclarationKind::Method, kShape,
                                                       size, size + 10);
    area.line = 7;
    h.index->headerDecls = { area };
    h.index->readsHeader = true;
    std::string error;
    EXPECT_FALSE(h.request(access(kCount, classmodel::Access::Public), &error));
    EXPECT_EQ(error, "can't edit Shape safely: the class body didn't read as the index says, near line 7");
    EXPECT_EQ(h.text("geo.h"), kHeader);

    // When the index read other text it can't tell, and the edit goes ahead.
    h.index->readsHeader = false;
    EXPECT_TRUE(h.request(access(kCount, classmodel::Access::Public), &error)) << error;
}

namespace {

std::vector<std::string> linesOf(const std::string& text, const std::string& leaveOut) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(at, end - at);
        const std::size_t a = line.find_first_not_of(" \t");
        const std::string t = a == std::string::npos ? std::string() : line.substr(a);
        if (t != leaveOut && t != "public:" && t != "private:" && t != "protected:") {
            out.push_back(line);
        }
        at = end + 1;
    }
    return out;
}

// A hard class body: the edit either gives `expected`, moving only `memberLine` (and labels), or is refused with the
// cross-check's reason.
void editsOrRefuses(const std::string& header, const std::string& memberName, const std::string& memberLine,
                    classmodel::Access to, const std::string& expected) {
    Harness h;
    h.useRealCode({ { "canvas.h", header } });
    const classmodel::Type* canvas = h.classNamed("Canvas");
    ASSERT_NE(canvas, nullptr);
    ASSERT_TRUE(h.codeIndex->readText((h.dir / "canvas.h").generic_u8string(), header)) << "the cross-check runs";
    const std::string id = h.member("Canvas", memberName);
    ASSERT_FALSE(id.empty()) << memberName;
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Access;
    r.classId = canvas->id;
    r.memberId = id;
    r.access = to;
    std::string error;
    if (!h.request(r, &error)) {
        EXPECT_EQ(error.rfind("can't edit Canvas safely: the class body didn't read as the index says, near line ", 0), 0u) << error;
        EXPECT_EQ(h.text("canvas.h"), header);
        return;
    }
    const std::string after = h.text("canvas.h");
    EXPECT_EQ(after, expected);
    EXPECT_EQ(linesOf(after, memberLine), linesOf(header, memberLine)) << after;
    std::size_t count = 0;
    for (std::size_t at = after.find(memberLine); at != std::string::npos; at = after.find(memberLine, at + 1)) {
        ++count;
    }
    EXPECT_EQ(count, 1u) << after;
}

}  // namespace

TEST(MemberEditBackend, ANestedClassWithItsOwnLabelsEditsOrRefuses) {
    editsOrRefuses("class Canvas {\npublic:\n    struct Inner {\n    private:\n        int hidden_ = 0;\n    public:\n"
                   "        int shown() const { return hidden_; }\n    };\n    int width() const;\nprivate:\n    int w_ = 0;\n};\n",
                   "width", "int width() const;", classmodel::Access::Private,
                   "class Canvas {\npublic:\n    struct Inner {\n    private:\n        int hidden_ = 0;\n    public:\n"
                   "        int shown() const { return hidden_; }\n    };\nprivate:\n    int w_ = 0;\n    int width() const;\n};\n");
}

TEST(MemberEditBackend, ALambdaInADefaultInitializerEditsOrRefuses) {
    editsOrRefuses("class Canvas {\npublic:\n    int (*f_)() = [] { int x = 1; return x; };\nprivate:\n    int after_ = 0;\n};\n",
                   "after_", "int after_ = 0;", classmodel::Access::Public,
                   "class Canvas {\npublic:\n    int (*f_)() = [] { int x = 1; return x; };\n    int after_ = 0;\n};\n");
}

TEST(MemberEditBackend, AnEnumClassInTheBodyEditsOrRefuses) {
    editsOrRefuses("class Canvas {\npublic:\n    enum class Mode { A, B };\n    Mode mode_ = Mode::A;\n    int other_ = 0;\n};\n",
                   "mode_", "Mode mode_ = Mode::A;", classmodel::Access::Private,
                   "class Canvas {\npublic:\n    enum class Mode { A, B };\nprivate:\n    Mode mode_ = Mode::A;\npublic:\n"
                   "    int other_ = 0;\n};\n");
}

TEST(MemberEditBackend, IfLinesBetweenMembersEditOrRefuse) {
    editsOrRefuses("class Canvas {\npublic:\n#if 1\n    int a_ = 0;\n#else\n    int a_ = 1;\n#endif\n    int b_ = 0;\n};\n",
                   "b_", "int b_ = 0;", classmodel::Access::Private,
                   "class Canvas {\npublic:\n#if 1\n    int a_ = 0;\n#else\n    int a_ = 1;\n#endif\nprivate:\n    int b_ = 0;\n};\n");
}

// CL-3c: project-wide edits (rename, a field's type, Change Signature) and hidden buffers.

namespace {

const char* kGeoH =
    "#pragma once\n"
    "#define DRAW_ALL(s) (s).shapeAt(0, 0)\n"
    "class Shape {\n"
    "public:\n"
    "    Shape();\n"
    "    virtual ~Shape();\n"
    "    Shape* shapeAt(int x, int y);\n"
    "    virtual void move(int dx, int dy = 0);\n"
    "    int size_ = 0;\n"
    "    int count_ = 0;\n"
    "};\n";
const char* kGeoCpp =
    "#include \"geo.h\"\n"
    "Shape::Shape() {}\n"
    "Shape::~Shape() {}\n"
    "Shape* Shape::shapeAt(int x, int y)\n"
    "{\n"
    "    return size_ > x + y ? this : nullptr;\n"
    "}\n"
    "void Shape::move(int dx, int dy)\n"
    "{\n"
    "    size_ += dx + dy;\n"
    "}\n";
const char* kUserCpp =
    "#include \"geo.h\"\n"
    "int useIt(Shape& s)\n"
    "{\n"
    "    s.move(1, 2);\n"
    "    return s.shapeAt(1, 2) != nullptr;\n"
    "}\n";
const char* kCircleCpp =
    "#include \"geo.h\"\n"
    "struct Circle : Shape {\n"
    "    void move(int dx, int dy) override { Shape::move(dx, dy); }\n"
    "    void draw() { shapeAt(0, 0); }\n"
    "};\n";

std::vector<std::pair<std::string, std::string>> geoProject() {
    return { { "geo.h", kGeoH }, { "geo.cpp", kGeoCpp }, { "user.cpp", kUserCpp }, { "circle.cpp", kCircleCpp } };
}

MemberEditRequest rename(const std::string& classId, const std::string& member, const std::string& to) {
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Rename;
    r.classId = classId;
    r.memberId = member;
    r.text = to;
    return r;
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
    return text;
}

}  // namespace

TEST(MemberEditBackend, RenameChangesEveryUseInEveryFileAndOneUndoRestoresThem) {
    Harness h;
    h.useRealCode(geoProject());
    const std::string shape = h.classNamed("Shape")->id;
    std::string error;
    ASSERT_TRUE(h.request(rename(shape, h.member("Shape", "shapeAt"), "cellAt"), &error)) << error;
    EXPECT_EQ(h.edits->undoLabel(), "Rename shapeAt to cellAt");
    // DRAW_ALL isn't used here, so nothing is reported about its body.
    EXPECT_EQ(h.buffer("geo.h"), replaced(kGeoH, "Shape* shapeAt(", "Shape* cellAt("));
    EXPECT_EQ(h.buffer("geo.cpp"), replaced(kGeoCpp, "Shape::shapeAt", "Shape::cellAt"));
    EXPECT_EQ(h.buffer("user.cpp"), replaced(kUserCpp, "shapeAt", "cellAt"));
    EXPECT_EQ(h.buffer("circle.cpp"), replaced(kCircleCpp, "shapeAt", "cellAt"));
    EXPECT_TRUE(h.messages(true).empty()) << h.all();
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.buffer("geo.h"), kGeoH);
    EXPECT_EQ(h.buffer("geo.cpp"), kGeoCpp);
    EXPECT_EQ(h.buffer("user.cpp"), kUserCpp);
    EXPECT_EQ(h.buffer("circle.cpp"), kCircleCpp);
}

TEST(MemberEditBackend, ARenameTouchingAMacroBodyReportsItAndTheCompileCheckSeesTheBreak) {
    Harness h;
    auto files = geoProject();
    files[2].second = "#include \"geo.h\"\nint useIt(Shape& s)\n{\n    DRAW_ALL(s);\n    return 0;\n}\n";
    h.useRealCode(files);
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, h.member("Shape", "shapeAt"), "cellAt"), &error)) << error;
    const std::vector<std::string> notes = h.messages(false);
    bool reported = false;
    for (const std::string& n : notes) {
        reported = reported || n == "not renamed: inside macro DRAW_ALL, user.cpp:4";
    }
    EXPECT_TRUE(reported) << h.all();
    EXPECT_NE(h.buffer("geo.h").find("(s).shapeAt(0, 0)"), std::string::npos) << "the macro's text isn't changed";
    // The compile check: clang places the break in the macro's body, where the old name is spelled.
    EXPECT_TRUE(hasLine(h.errorsIn("geo.h"), 2, "no member named 'shapeAt'")) << h.all();
}

TEST(MemberEditBackend, RenameRefusesANameAlreadyTakenInTheClassItsBasesOrItsDerivedClasses) {
    Harness h;
    h.useRealCode(geoProject());
    const std::string shape = h.classNamed("Shape")->id;
    std::string error;
    EXPECT_FALSE(h.request(rename(shape, h.member("Shape", "shapeAt"), "size_"), &error));
    EXPECT_EQ(error, "Shape already has a member named 'size_'");
    EXPECT_FALSE(h.request(rename(shape, h.member("Shape", "shapeAt"), "draw"), &error));
    EXPECT_EQ(error, "Circle already has a member named 'draw' (derived from Shape)");
    EXPECT_FALSE(h.request(rename(shape, std::string(), "Circle"), &error));
    EXPECT_EQ(error, "there is already a class Circle");
    EXPECT_FALSE(h.request(rename(shape, h.member("Shape", "shapeAt"), "not a name"), &error));
    EXPECT_EQ(error, "' ' can't be in a name");
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(MemberEditBackend, RenamingAVirtualMethodRenamesItsOverrides) {
    Harness h;
    h.useRealCode(geoProject());
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, h.member("Shape", "move"), "shift"), &error)) << error;
    EXPECT_EQ(h.buffer("circle.cpp"), replaced(kCircleCpp, "move", "shift"));
    EXPECT_EQ(h.buffer("user.cpp"), replaced(kUserCpp, "move", "shift"));
    EXPECT_NE(h.buffer("geo.cpp").find("void Shape::shift(int dx, int dy)"), std::string::npos);
}

TEST(MemberEditBackend, RenamingAClassTakesItsConstructorsDestructorAndUses) {
    Harness h;
    h.useRealCode(geoProject());
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, std::string(), "Figure"), &error)) << error;
    EXPECT_NE(h.buffer("geo.h").find("class Figure {\npublic:\n    Figure();\n    virtual ~Figure();\n    Figure* shapeAt"), std::string::npos)
        << h.buffer("geo.h");
    EXPECT_NE(h.buffer("geo.cpp").find("Figure::Figure() {}\nFigure::~Figure() {}\nFigure* Figure::shapeAt"), std::string::npos)
        << h.buffer("geo.cpp");
    EXPECT_EQ(h.buffer("user.cpp"), replaced(kUserCpp, "Shape", "Figure"));
    EXPECT_EQ(h.buffer("circle.cpp"), replaced(kCircleCpp, "Shape", "Figure"));
    EXPECT_TRUE(h.messages(true).empty()) << h.all();
}

TEST(MemberEditBackend, ARenameListsTheOldNameInFilesTheIndexDoesntRead) {
    Harness h;
    h.useRealCode(geoProject());
    h.write("tool.cpp", "// not built\nvoid t(Shape& s) { s.shapeAt(1, 1); }\nint shapeAtX = 0;\n");
    h.unindexed = { (h.dir / "tool.cpp").generic_u8string() };
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, h.member("Shape", "shapeAt"), "cellAt"), &error)) << error;
    // geo.h's DRAW_ALL isn't used anywhere: its body is listed too.
    EXPECT_EQ(h.messages(false), (std::vector<std::string>{ "may use 'shapeAt' (in macro DRAW_ALL): geo.h:2",
                                                            "not renamed: tool.cpp:2 isn't in the index (it may use 'shapeAt')" }));
    EXPECT_NE(h.text("tool.cpp").find("s.shapeAt(1, 1)"), std::string::npos);
}

TEST(MemberEditBackend, ARenameOfManyFilesThatArentOpenUsesHiddenBuffers) {
    Harness h;
    auto files = geoProject();
    for (std::size_t i = 0; i < 6; ++i) {
        files.push_back({ "use" + std::to_string(i) + ".cpp",
                          "#include \"geo.h\"\nint use" + std::to_string(i) + "(Shape& s) { return s.shapeAt(" + std::to_string(i) + ", 0) != nullptr; }\n" });
    }
    h.useRealCode(files);
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, h.member("Shape", "shapeAt"), "cellAt"), &error)) << error;
    EXPECT_EQ(h.tabs->count(), 0u) << "no tab opened";
    EXPECT_EQ(h.tabs->hiddenCount(), 10u) << "geo.h, geo.cpp, user.cpp, circle.cpp and use0..5";
    EXPECT_EQ(h.tabs->hiddenLabelAt(0), "Rename shapeAt to cellAt");
    EXPECT_EQ(h.tabs->hiddenGroupAt(0), h.edits->lastEditId());
    EXPECT_EQ(h.text("use3.cpp").find("cellAt"), std::string::npos) << "the disk isn't written";
    EXPECT_NE(h.buffer("use3.cpp").find("s.cellAt(3, 0)"), std::string::npos);
    EXPECT_TRUE(h.tabs->hiddenEditorAt(0)->isDirty());

    // Opening one makes its buffer the tab's document, the edit kept.
    ASSERT_NE(h.tabs->open(h.path("use3.cpp"), DocumentType::CppSource), nullptr);
    EXPECT_EQ(h.tabs->count(), 1u);
    EXPECT_EQ(h.tabs->hiddenCount(), 9u);
    EXPECT_NE(h.text("use3.cpp").find("s.cellAt(3, 0)"), std::string::npos);

    // Undo restores every file, and the hidden buffers go (their text is the file's again).
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.tabs->hiddenCount(), 0u);
    EXPECT_EQ(h.text("use3.cpp"), files[7].second);
    EXPECT_EQ(h.buffer("geo.h"), kGeoH);
}

TEST(MemberEditBackend, AFewFilesThatArentOpenStillGetBackgroundTabs) {
    Harness h;
    h.useRealCode(geoProject());
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, h.member("Shape", "shapeAt"), "cellAt"), &error)) << error;
    EXPECT_EQ(h.tabs->count(), 4u);
    EXPECT_EQ(h.tabs->hiddenCount(), 0u);
}

TEST(MemberEditBackend, AValueFieldMadeAPointerRewritesItsUsesAndForwardDeclaresTheClass) {
    Harness h;
    h.useRealCode({ { "path.h", "#pragma once\nclass Path {\npublic:\n    int size() const { return 0; }\n};\n" },
                    { "canvas.h", "#pragma once\n#include <cstddef>\n\nclass Path;\nclass Canvas {\npublic:\n    int width() const;\n    int length_ = 0;\n};\n" },
                    { "canvas.cpp", "#include \"canvas.h\"\nint Canvas::width() const { return length_ + 1; }\n" },
                    { "shape.h", "#pragma once\nclass Shape {\npublic:\n    int box_ = 0;\n};\n" },
                    { "user.cpp", "#include \"shape.h\"\nint f(Shape& s) { return s.box_ + 1; }\n" } });
    // int box_ -> Path* box_: Path isn't known in shape.h: a forward declaration.
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::FieldType;
    r.classId = h.classNamed("Shape")->id;
    r.memberId = h.member("Shape", "box_");
    r.text = "Path*";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("shape.h"), "#pragma once\n\nclass Path;\nclass Shape {\npublic:\n    Path* box_ = 0;\n};\n");
    ASSERT_TRUE(h.edits->undo(error)) << error;

    // A value: the header is included.
    r.text = "Path";
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("shape.h"), "#pragma once\n#include \"path.h\"\n\nclass Shape {\npublic:\n    Path box_ = 0;\n};\n");
}

TEST(MemberEditBackend, AFieldTurnedPointerRewritesTheDotAtItsUses) {
    Harness h;
    h.useRealCode({ { "path.h", "#pragma once\nclass Path {\npublic:\n    int size() const { return 0; }\n};\n" },
                    { "shape.h", "#pragma once\n#include \"path.h\"\nclass Shape {\npublic:\n    int length() const;\n    Path path_;\n};\n" },
                    { "shape.cpp", "#include \"shape.h\"\nint Shape::length() const { return path_.size(); }\n" },
                    { "user.cpp", "#include \"shape.h\"\nint f(Shape& s) { return s.path_.size(); }\n" } });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::FieldType;
    r.classId = h.classNamed("Shape")->id;
    r.memberId = h.member("Shape", "path_");
    r.text = "Path*";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("shape.h").find("    Path* path_;\n"), std::string::npos) << h.buffer("shape.h");
    EXPECT_EQ(h.buffer("shape.cpp"), "#include \"shape.h\"\nint Shape::length() const { return path_->size(); }\n");
    EXPECT_EQ(h.buffer("user.cpp"), "#include \"shape.h\"\nint f(Shape& s) { return s.path_->size(); }\n");
    EXPECT_EQ(h.edits->undoLabel(), "Make path_ Path*");
    EXPECT_TRUE(h.messages(true).empty()) << h.all();
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.buffer("user.cpp"), "#include \"shape.h\"\nint f(Shape& s) { return s.path_.size(); }\n");
}

TEST(MemberEditBackend, ChangeSignatureRewritesTheDeclarationDefinitionOverridesAndCalls) {
    Harness h;
    h.useRealCode(geoProject());
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Signature;
    r.classId = h.classNamed("Shape")->id;
    r.memberId = h.member("Shape", "move");
    // move(int dx, int dy = 0) -> move(int dx, int dy = 0, bool snap = false), callers pass true.
    r.parameters.resize(3);
    r.parameters[0].from = 0;
    r.parameters[1].from = 1;
    r.parameters[2].declaration = "bool snap";
    r.parameters[2].defaultValue = "false";
    r.parameters[2].valueAtCalls = "true";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("geo.h").find("    virtual void move(int dx, int dy = 0, bool snap = false);\n"), std::string::npos) << h.buffer("geo.h");
    EXPECT_NE(h.buffer("geo.cpp").find("void Shape::move(int dx, int dy, bool snap)\n"), std::string::npos) << h.buffer("geo.cpp");
    EXPECT_NE(h.buffer("user.cpp").find("    s.move(1, 2, true);\n"), std::string::npos) << h.buffer("user.cpp");
    EXPECT_NE(h.buffer("circle.cpp").find("void move(int dx, int dy, bool snap = false) override { Shape::move(dx, dy, true); }"),
              std::string::npos)
        << h.buffer("circle.cpp");
    EXPECT_TRUE(h.messages(true).empty()) << h.all();
    ASSERT_TRUE(h.edits->undo(error)) << error;

    // Remove dy: calls drop their second argument.
    r.parameters.resize(1);
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("user.cpp").find("    s.move(1);\n"), std::string::npos) << h.buffer("user.cpp");
    EXPECT_NE(h.buffer("circle.cpp").find("void move(int dx) override { Shape::move(dx); }"), std::string::npos) << h.buffer("circle.cpp");
    // The definition's body still uses dy: the compile check says so.
    EXPECT_EQ(h.errorsIn("geo.cpp"), (std::vector<std::string>{ "10: use of undeclared identifier 'dy'" })) << h.all();
}

TEST(MemberEditBackend, ChangeSignatureReordersAndRefusesANewParameterWithNothingToPass) {
    Harness h;
    h.useRealCode(geoProject());
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Signature;
    r.classId = h.classNamed("Shape")->id;
    r.memberId = h.member("Shape", "shapeAt");
    r.parameters.resize(2);
    r.parameters[0].from = 1;
    r.parameters[1].from = 0;
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("geo.h").find("Shape* shapeAt(int y, int x);"), std::string::npos);
    EXPECT_NE(h.buffer("user.cpp").find("s.shapeAt(2, 1)"), std::string::npos);
    ASSERT_TRUE(h.edits->undo(error)) << error;
    r.parameters.resize(3);
    r.parameters[2].declaration = "int z";
    EXPECT_FALSE(h.request(r, &error));
    EXPECT_EQ(error, "the new parameter 'int z' needs a default value or a value to pass at the calls");
}

TEST(MemberEditBackend, TheCrossCheckAsksForTheIndexToReadTheHeaderInsteadOfSkipping) {
    Harness h;
    // The fake index read some other text; asked again, it has read this one (and its extents disagree).
    auto fresh = std::make_shared<FakeIndex>(*h.index);
    fresh->readsHeader = true;
    const std::string header = kHeader;
    classmodel::CodeDeclaration area = FakeIndex::decl(kArea, "area", "Shape::area", classmodel::DeclarationKind::Method, kShape,
                                                       header.find("int size_"), header.find("int size_") + 10);
    area.line = 7;
    fresh->headerDecls = { area };
    h.refresh = [fresh](const std::string&, const std::string&) { return std::shared_ptr<const classmodel::CodeIndex>(fresh); };
    std::string error;
    EXPECT_FALSE(h.request(access(kCount, classmodel::Access::Public), &error));
    EXPECT_EQ(h.reindexed, 1u);
    EXPECT_EQ(error, "can't edit Shape safely: the class body didn't read as the index says, near line 7");
}

// CL-3c: the hidden buffers' disk-change rule and the question before closing.

namespace {

// `count` files that aren't open, each "int fN = N;\n", changed by one edit (a comment line on top): past
// ClassEdits::kHiddenAfter they go to hidden buffers.
void hiddenEdit(Harness& h, std::size_t count, const std::string& label, const std::string& prefix = "f") {
    ClassEdit edit;
    edit.label = label;
    for (std::size_t i = 0; i < count; ++i) {
        const std::string name = prefix + std::to_string(i) + ".cpp";
        h.write(name, "int " + prefix + std::to_string(i) + " = " + std::to_string(i) + ";\n");
        ClassEditFile file;
        file.path = h.path(name);
        file.edits.push_back(ByteEdit{ 0, 0, "// " + label + "\n" });
        edit.files.push_back(file);
    }
    std::string error;
    if (!h.edits->apply(edit, error)) {
        throw std::runtime_error("hiddenEdit: " + error);
    }
}

// The file written behind the buffer's back, and the watcher reporting it.
void changeOnDisk(Harness& h, const std::string& name, const std::string& text) {
    h.write(name, text);
    newui::FileWatcher::Change change;
    change.action = newui::FileWatcher::Action::Modified;
    change.path = newui::wideToUtf8(h.path(name));
    h.tabs->applyDiskChanges({ change });
}

// Typed into a buffer after the edit: a line at its end.
void typeInto(Harness& h, const std::string& name, const std::string& line) {
    NativeEditor* editor = h.tabs->bufferFor(h.path(name));
    std::wstring now;
    ASSERT_NE(editor, nullptr);
    ASSERT_TRUE(editor->documentText(now));
    ASSERT_TRUE(editor->replaceDocumentText(now.size(), 0, newui::utf8ToWide(line)));
}

std::string original(std::size_t i, const std::string& prefix = "f") {
    return "int " + prefix + std::to_string(i) + " = " + std::to_string(i) + ";\n";
}

}  // namespace

TEST(HiddenBufferDiskRule, AnUntouchedBufferReloadsWithoutAskingAndTheEditLetsTheFileBe) {
    Harness h;
    hiddenEdit(h, 6, "Rename f to g");
    ASSERT_EQ(h.tabs->hiddenCount(), 6u);
    changeOnDisk(h, "f2.cpp", "int f2 = 22;   // changed elsewhere\n");
    EXPECT_EQ(h.reloadAsks, 0u);
    EXPECT_EQ(h.buffer("f2.cpp"), "int f2 = 22;   // changed elsewhere\n") << "reloaded: the disk's text";
    EXPECT_EQ(h.buffer("f3.cpp"), "// Rename f to g\n" + original(3)) << "the others keep the edit";

    // The undo puts the other files back and leaves the reloaded one as the disk has it.
    std::string error;
    ASSERT_TRUE(h.edits->undo(error)) << error;
    EXPECT_EQ(h.buffer("f2.cpp"), "int f2 = 22;   // changed elsewhere\n");
    EXPECT_EQ(h.buffer("f3.cpp"), original(3));
}

TEST(HiddenBufferDiskRule, ABufferTypedInSinceIsAskedAboutOncePerEditAndKeptOnNo) {
    Harness h;
    hiddenEdit(h, 6, "Rename f to g");
    typeInto(h, "f1.cpp", "int mine = 1;\n");
    typeInto(h, "f4.cpp", "int mine = 4;\n");
    h.reloadAnswer = false;

    changeOnDisk(h, "f1.cpp", "int f1 = 11;\n");
    EXPECT_EQ(h.reloadAsks, 1u);
    EXPECT_EQ(h.reloadAskedFor, "Rename f to g");
    EXPECT_EQ(h.buffer("f1.cpp"), "// Rename f to g\n" + original(1) + "int mine = 1;\n") << "kept";
    EXPECT_EQ(h.tabs->hiddenCount(), 6u);

    // Another file of the same edit: the answer stands, no second question.
    changeOnDisk(h, "f4.cpp", "int f4 = 44;\n");
    EXPECT_EQ(h.reloadAsks, 1u);
    EXPECT_EQ(h.buffer("f4.cpp"), "// Rename f to g\n" + original(4) + "int mine = 4;\n");

    // An untouched file of that edit still reloads without asking.
    changeOnDisk(h, "f5.cpp", "int f5 = 55;\n");
    EXPECT_EQ(h.reloadAsks, 1u);
    EXPECT_EQ(h.buffer("f5.cpp"), "int f5 = 55;\n");
}

TEST(HiddenBufferDiskRule, YesReloadsThisAndTheEditsOtherTouchedFilesWithoutAskingAgain) {
    Harness h;
    hiddenEdit(h, 6, "Rename f to g");
    typeInto(h, "f1.cpp", "int mine = 1;\n");
    typeInto(h, "f4.cpp", "int mine = 4;\n");
    h.reloadAnswer = true;
    changeOnDisk(h, "f1.cpp", "int f1 = 11;\n");
    EXPECT_EQ(h.buffer("f1.cpp"), "int f1 = 11;\n");
    changeOnDisk(h, "f4.cpp", "int f4 = 44;\n");
    EXPECT_EQ(h.buffer("f4.cpp"), "int f4 = 44;\n");
    EXPECT_EQ(h.reloadAsks, 1u);
}

TEST(HiddenBufferDiskRule, EachEditIsAskedAboutOnItsOwn) {
    Harness h;
    hiddenEdit(h, 6, "Rename f to g");
    hiddenEdit(h, 6, "Rename h to k", "h");
    typeInto(h, "f0.cpp", "int mine = 0;\n");
    typeInto(h, "h0.cpp", "int mine = 0;\n");
    h.reloadAnswer = false;
    changeOnDisk(h, "f0.cpp", "int f0 = 10;\n");
    EXPECT_EQ(h.reloadAskedFor, "Rename f to g");
    changeOnDisk(h, "h0.cpp", "int h0 = 10;\n");
    EXPECT_EQ(h.reloadAsks, 2u);
    EXPECT_EQ(h.reloadAskedFor, "Rename h to k");
}

TEST(HiddenBufferDiskRule, AnUnansweredQuestionKeepsTheBufferAndAsksAgainNextTime) {
    Harness h;
    hiddenEdit(h, 6, "Rename f to g");
    typeInto(h, "f1.cpp", "int mine = 1;\n");
    changeOnDisk(h, "f1.cpp", "int f1 = 11;\n");
    EXPECT_EQ(h.reloadAsks, 1u);
    EXPECT_EQ(h.buffer("f1.cpp"), "// Rename f to g\n" + original(1) + "int mine = 1;\n");
    h.reloadAnswer = true;
    changeOnDisk(h, "f1.cpp", "int f1 = 111;\n");
    EXPECT_EQ(h.reloadAsks, 2u);
    EXPECT_EQ(h.buffer("f1.cpp"), "int f1 = 111;\n");
}

namespace {

// Answers settleHidden's question; counts it and keeps its text.
struct SettleAnswers {
    explicit SettleAnswers(Harness& h) {
        h.tabs->onHiddenSettleAsked.add([this](DocumentTabs&, const std::string& text, DocumentTabs::SettleAnswer& out) {
            ++asked;
            question = text;
            if (!answer.has_value()) {
                return newui::SyncReturn::Ignored;
            }
            out = *answer;
            return newui::SyncReturn::Handled;
        });
    }
    std::optional<DocumentTabs::SettleAnswer> answer;
    std::size_t asked = 0;
    std::string question;
};

// Saves every hidden buffer, as the IDE's Save all does for them.
bool saveHidden(Harness& h) {
    for (std::size_t i = 0; i < h.tabs->hiddenCount(); ++i) {
        const std::wstring path = h.tabs->hiddenPathAt(i);
        NativeEditor* editor = h.tabs->hiddenEditorAt(i);
        if (!editor->save(path.c_str(), path.size())) {
            return false;
        }
        h.tabs->editorSaved(editor);
    }
    return true;
}

}  // namespace

TEST(HiddenBufferClosePrompt, NothingUnsavedIsNotAskedAbout) {
    Harness h;
    SettleAnswers answers(h);
    bool saved = false;
    EXPECT_TRUE(h.tabs->settleHidden([&]() { return saved = true; }));
    EXPECT_EQ(answers.asked, 0u);
    EXPECT_FALSE(saved);
}

TEST(HiddenBufferClosePrompt, TheQuestionNamesTheEditsOnceAndCancelKeepsEverything) {
    Harness h;
    SettleAnswers answers(h);
    hiddenEdit(h, 6, "Rename h to k", "h");
    hiddenEdit(h, 7, "Rename f to g");
    answers.answer = DocumentTabs::SettleAnswer::Cancel;
    bool saved = false;
    EXPECT_FALSE(h.tabs->settleHidden([&]() { return saved = true; }));
    EXPECT_EQ(answers.asked, 1u);
    EXPECT_EQ(answers.question, "\"Rename f to g\", \"Rename h to k\" changed 13 files that aren't open, and they aren't saved.\n\nSave them?");
    EXPECT_FALSE(saved);
    EXPECT_EQ(h.tabs->hiddenCount(), 13u);
}

TEST(HiddenBufferClosePrompt, DiscardClosesThemWithoutWriting) {
    Harness h;
    SettleAnswers answers(h);
    hiddenEdit(h, 6, "Rename f to g");
    answers.answer = DocumentTabs::SettleAnswer::Discard;
    bool saved = false;
    EXPECT_TRUE(h.tabs->settleHidden([&]() { return saved = true; }));
    EXPECT_FALSE(saved);
    EXPECT_EQ(h.tabs->hiddenCount(), 0u);
    EXPECT_EQ(h.text("f3.cpp"), original(3));
}

TEST(HiddenBufferClosePrompt, SaveSavesThenClosesAndAFailedSaveKeepsThem) {
    Harness h;
    SettleAnswers answers(h);
    hiddenEdit(h, 6, "Rename f to g");
    answers.answer = DocumentTabs::SettleAnswer::Save;
    EXPECT_FALSE(h.tabs->settleHidden([]() { return false; }));
    EXPECT_EQ(h.tabs->hiddenCount(), 6u) << "the save failed: nothing closes";

    EXPECT_TRUE(h.tabs->settleHidden([&]() { return saveHidden(h); }));
    EXPECT_EQ(h.tabs->hiddenCount(), 0u);
    EXPECT_EQ(h.text("f3.cpp"), "// Rename f to g\n" + original(3));
    EXPECT_EQ(answers.asked, 2u);
}

TEST(HiddenBufferClosePrompt, UnansweredCountsAsCancel) {
    Harness h;
    SettleAnswers answers(h);
    hiddenEdit(h, 6, "Rename f to g");
    EXPECT_FALSE(h.tabs->settleHidden([]() { return true; }));
    EXPECT_EQ(answers.asked, 1u);
    EXPECT_EQ(h.tabs->hiddenCount(), 6u);
}

TEST(HiddenBufferClosePrompt, OnlyUnsavedBuffersAreCountedAndTheSavedOnesCloseToo) {
    Harness h;
    SettleAnswers answers(h);
    hiddenEdit(h, 6, "Rename f to g");
    for (std::size_t i = 1; i < 6; ++i) {
        const std::wstring path = h.path("f" + std::to_string(i) + ".cpp");
        NativeEditor* editor = h.tabs->bufferFor(path);
        ASSERT_NE(editor, nullptr);
        ASSERT_TRUE(editor->save(path.c_str(), path.size()));
        h.tabs->editorSaved(editor);
    }
    answers.answer = DocumentTabs::SettleAnswer::Discard;
    EXPECT_TRUE(h.tabs->settleHidden([]() { return true; }));
    EXPECT_EQ(answers.question, "\"Rename f to g\" changed 1 file that aren't open, and they aren't saved.\n\nSave them?");
    EXPECT_EQ(h.tabs->hiddenCount(), 0u);
}

// CL-3c follow-ups: what references can't reach.

TEST(MemberEditBackend, ARenameListsAUseThroughATemplateParameterAndKeepsItWhileItsLineDoes) {
    Harness h;
    auto files = geoProject();
    files[2].second =
        "#include \"geo.h\"\n"
        "template <class T> bool call(T& t) { return t.shapeAt(1, 2) != nullptr; }\n"
        "int useIt(Shape& s) { return call(s) ? 1 : 0; }\n";
    h.useRealCode(files);
    std::string error;
    ASSERT_TRUE(h.request(rename(h.classNamed("Shape")->id, h.member("Shape", "shapeAt"), "cellAt"), &error)) << error;
    const std::vector<std::string> notes = h.messages(false);
    EXPECT_NE(std::find(notes.begin(), notes.end(), "may use 'shapeAt' (in a template?): user.cpp:2"), notes.end()) << h.all();
    EXPECT_NE(h.buffer("user.cpp").find("t.shapeAt(1, 2)"), std::string::npos) << "not changed";

    // Fixed by hand: the warning goes with the old name.
    std::string fixed = h.buffer("user.cpp");
    fixed.replace(fixed.find("t.shapeAt") + 2, 7, "cellAt");
    h.type("user.cpp", fixed);
    const std::vector<std::string> after = h.messages(false);
    EXPECT_EQ(std::find(after.begin(), after.end(), "may use 'shapeAt' (in a template?): user.cpp:2"), after.end()) << h.all();
}

TEST(MemberEditBackend, ChangeSignatureListsUsesThatArentCallsAtTheUse) {
    Harness h;
    auto files = geoProject();
    files[2].second =
        "#include \"geo.h\"\n"
        "#include <functional>\n"
        "void useIt(Shape& s)\n"
        "{\n"
        "    s.move(1, 2);\n"
        "    void (Shape::*step)(int, int) = &Shape::move;\n"
        "    auto later = std::bind(&Shape::move, &s, 3, 4);\n"
        "    (s.*step)(5, 6);\n"
        "    later();\n"
        "}\n";
    h.useRealCode(files);
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Signature;
    r.classId = h.classNamed("Shape")->id;
    r.memberId = h.member("Shape", "move");
    r.parameters.resize(1);
    r.parameters[0].from = 0;   // dy removed
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("user.cpp").find("    s.move(1);\n"), std::string::npos) << h.buffer("user.cpp");
    EXPECT_NE(h.buffer("user.cpp").find("= &Shape::move;"), std::string::npos) << "not changed";
    const std::vector<std::string> notes = h.messages(false);
    for (const char* expected : { "not changed: user.cpp:6 uses 'move' without calling it: its arguments can't be rewritten",
                                  "not changed: user.cpp:7 uses 'move' without calling it: its arguments can't be rewritten" }) {
        EXPECT_NE(std::find(notes.begin(), notes.end(), expected), notes.end()) << expected << "\n" << h.all();
    }
    // Each sits at its use.
    std::size_t atUse = 0;
    for (const EditDiagnostic& d : h.edits->diagnostics()) {
        if (!d.isError && d.message.find("without calling it") != std::string::npos) {
            EXPECT_EQ(newui::wideToUtf8(fs::path(d.path).filename().wstring()), "user.cpp");
            EXPECT_TRUE(d.line == 6 || d.line == 7) << d.line;
            ++atUse;
        }
    }
    EXPECT_EQ(atUse, 2u);
}

TEST(HiddenBufferText, PublishesItsTextAndOpeningReplaysItsEditsIntoTheEditor) {
    Harness h;
    hiddenEdit(h, 6, "Rename f to g");
    auto published = [&](const std::string& name) {
        const std::shared_ptr<const std::string> text =
            WorkspaceInfo::instance().unsavedText(cpptools::ProjectIndex::normalizePath(newui::wideToUtf8(h.path(name))));
        return text ? *text : std::string("(none)");
    };
    EXPECT_EQ(h.tabs->hiddenEditorAt(0)->windowHandle(), nullptr) << "no window";
    EXPECT_EQ(published("f1.cpp"), "// Rename f to g\n" + original(1));
    typeInto(h, "f1.cpp", "int mine = 1;\n");
    EXPECT_EQ(published("f1.cpp"), "// Rename f to g\n" + original(1) + "int mine = 1;\n");
    std::size_t f1 = 0;
    while (f1 < h.tabs->hiddenCount() && fs::path(h.tabs->hiddenPathAt(f1)).filename() != "f1.cpp") {
        ++f1;
    }
    ASSERT_LT(f1, h.tabs->hiddenCount());
    h.tabs->hiddenEditorAt(f1)->showBuildProblems("class edit", 7, { BuildProblem{ 1, 1, true, "x" }, BuildProblem{ 2, 1, false, "y" } });

    // Opened: a real editor (here the test's) with both edits, the buffer gone.
    NativeEditor* editor = h.tabs->open(h.path("f1.cpp"), DocumentType::CppSource);
    ASSERT_NE(editor, nullptr);
    EXPECT_EQ(h.tabs->hiddenCount(), 5u);
    EXPECT_EQ(h.text("f1.cpp"), "// Rename f to g\n" + original(1) + "int mine = 1;\n");
    EXPECT_TRUE(editor->isDirty());
    EXPECT_EQ(static_cast<TextEditor*>(editor)->marks_["class edit"], 2u) << "the marks it was given";

    // Closed unsaved (discarded): no longer published.
    SettleAnswers answers(h);
    answers.answer = DocumentTabs::SettleAnswer::Discard;
    EXPECT_TRUE(h.tabs->settleHidden([]() { return true; }));
    EXPECT_EQ(published("f2.cpp"), "(none)");
}

// --- CL-3d: new classes and templates through the back end: applied, then undone to the same bytes ---

namespace {

struct ProjectHarness : Harness {
    std::shared_ptr<cmakemodel::Model> cmake = std::make_shared<cmakemodel::Model>();
    std::map<std::string, std::string> before;   // every file's text before the edit

    ProjectHarness() {
        edits->onNewEditorWanted.add([this](ClassEdits&, const std::wstring& path, const std::wstring& text, NativeEditor*& editor) {
            editor = tabs->openNew(path, DocumentType::CppSource, [&](NativeEditor& made) { return made.loadNew(path, text); }, false);
            return newui::SyncReturn::Handled;
        });
        edits->onProjectWanted.add([this](ClassEdits&, std::shared_ptr<const cmakemodel::Model>& m, std::string& root) {
            m = cmake;
            root = dir.generic_u8string();
            return newui::SyncReturn::Handled;
        });
        cmake->sourceDir = dir.generic_u8string();
    }
    // A target "geo" in CMakeLists.txt listing `sources`.
    void target(const std::vector<std::string>& sources) {
        std::string text = "add_library(geo STATIC";
        cmakemodel::Target t;
        t.name = "geo";
        t.kind = cmakemodel::ProductKind::Library;
        t.type = cmakemodel::TargetType::StaticLibrary;
        t.defined = { "CMakeLists.txt", 1, "add_library" };
        for (const std::string& s : sources) {
            text += "\n    " + s;
            t.sources.push_back({ s, false, "Source Files", "", t.defined });
        }
        write("CMakeLists.txt", text + ")\n");
        cmake->targets.push_back(t);
    }
    void remember(const std::vector<std::string>& names) {
        for (const std::string& n : names) {
            before[n] = buffer(n);
        }
    }
    // Undo, then every remembered file is back to its bytes (and new files are gone).
    void undoToSameBytes(const std::vector<std::string>& made = {}) {
        std::string error;
        ASSERT_TRUE(edits->undo(error)) << error;
        for (const auto& entry : before) {
            EXPECT_EQ(buffer(entry.first), entry.second) << entry.first;
        }
        for (const std::string& n : made) {
            EXPECT_EQ(tabs->bufferFor(path(n)), nullptr) << n;
            EXPECT_FALSE(fs::exists(dir / n)) << n;
        }
    }
    std::string id(const std::string& className) const {
        const classmodel::Type* t = classNamed(className);
        return t != nullptr ? t->id : std::string();
    }
    // Unsaved buffers read by the index, as the explorer reads a new file's (CL-3d).
    void indexBuffers(const std::vector<std::string>& names) {
        std::vector<std::string> paths = real.files();
        for (const std::string& n : names) {
            const std::string p = (dir / n).generic_u8string();
            const std::string text = buffer(n);
            real.updateFile(p, &text);
            paths.push_back(p);
        }
        codeIndex = real.snapshot();
        cpptools::CppClassProvider provider(real);
        classes->types.clear();
        for (classmodel::Type& t : provider.typesOfIndexed(paths)) {
            const std::string typeId = t.id;
            classes->types[typeId] = std::make_shared<classmodel::Type>(std::move(t));
        }
    }
};

const char* kPlainHeader = "#pragma once\n\nclass Box {\npublic:\n    int get() const;\n};\n";
const char* kPlainSource = "#include \"box.h\"\n\nint Box::get() const\n{\n    return 1;\n}\n";

}  // namespace

TEST(ClassEditsCl3d, AddClassMakesTheHeaderAndCppAsUnsavedTabsAndListsTheCpp) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    h.remember({ "CMakeLists.txt" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::NewClass;
    r.text = "LineSegment";
    r.nearClassId = h.id("Box");
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("line_segment.h"), "#pragma once\n\nclass LineSegment {\npublic:\n};\n");
    EXPECT_EQ(h.buffer("line_segment.cpp"), "#include \"line_segment.h\"\n");
    EXPECT_FALSE(fs::exists(h.dir / "line_segment.h")) << "nothing is saved";
    EXPECT_EQ(h.buffer("CMakeLists.txt"), "add_library(geo STATIC\n    box.cpp\n    line_segment.cpp)\n");
    EXPECT_EQ(h.edits->undoLabel(), "Add class LineSegment");
    h.undoToSameBytes({ "line_segment.h", "line_segment.cpp" });
}

TEST(ClassEditsCl3d, AddClassRefusesANameThatIsntOneOrIsTaken) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::NewClass;
    r.nearClassId = h.id("Box");
    std::string error;
    r.text = "2d";
    EXPECT_FALSE(h.request(r, &error));
    EXPECT_EQ(error, "'2d' isn't a C++ name.");
    r.text = "Box";
    EXPECT_FALSE(h.request(r, &error));
    EXPECT_EQ(error, "The project already has a class named Box.");
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(ClassEditsCl3d, AnAddedClassTemplateIsAHeaderOnly) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    h.remember({ "CMakeLists.txt" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::NewClass;
    r.text = "Grid";
    r.scope = "geo";
    r.text2 = "typename T";
    r.nearClassId = h.id("Box");
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("grid.h"), "#pragma once\n\nnamespace geo {\n\ntemplate <typename T>\nclass Grid {\npublic:\n};\n\n}  // namespace geo\n");
    EXPECT_EQ(h.tabs->bufferFor(h.path("grid.cpp")), nullptr);
    EXPECT_EQ(h.buffer("CMakeLists.txt"), h.before["CMakeLists.txt"]);
    EXPECT_EQ(CppClassEditBackend::newClassId("geo", "Grid", "typename T"), "c:@N@geo@ST>1#T@Grid");
    h.undoToSameBytes({ "grid.h" });
}

TEST(ClassEditsCl3d, MakingAClassATemplateDeletesItsEmptiedCppAndTakesItOutOfTheBuild) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    h.remember({ "box.h", "box.cpp", "CMakeLists.txt" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::TemplateParameter;
    r.classId = h.id("Box");
    r.text = "typename T";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"),
              "#pragma once\n\ntemplate <typename T>\nclass Box {\npublic:\n    int get() const;\n};\n\n"
              "template <typename T>\nint Box<T>::get() const\n{\n    return 1;\n}\n");
    EXPECT_FALSE(fs::exists(h.dir / "box.cpp"));
    EXPECT_EQ(h.buffer("CMakeLists.txt"), "add_library(geo STATIC)\n");
    EXPECT_EQ(h.edits->undoLabel(), "Make Box a template");
    h.undoToSameBytes();
    EXPECT_TRUE(fs::exists(h.dir / "box.cpp"));
}

TEST(ClassEditsCl3d, NotATemplateMakesACppBesideTheHeaderAndListsIt) {
    ProjectHarness h;
    const char* header = "#pragma once\n\ntemplate <typename T>\nclass Box {\npublic:\n    int get() const;\n};\n\n"
                         "template <typename T>\nint Box<T>::get() const\n{\n    return 1;\n}\n";
    h.useRealCode({ { "box.h", header }, { "other.cpp", "#include \"box.h\"\n" } });
    h.target({ "other.cpp" });
    h.remember({ "box.h", "CMakeLists.txt" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::NotTemplate;
    r.classId = h.id("Box");
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), kPlainHeader);
    EXPECT_EQ(h.buffer("box.cpp"), kPlainSource);
    EXPECT_EQ(h.buffer("CMakeLists.txt"), "add_library(geo STATIC\n    other.cpp\n    box.cpp)\n");
    h.undoToSameBytes({ "box.cpp" });
}

TEST(ClassEditsCl3d, TemplateParametersAreAddedAndRenamed) {
    ProjectHarness h;
    const char* header = "#pragma once\n\ntemplate <typename T>\nclass Box {\npublic:\n    T get() const;\n};\n\n"
                         "template <typename T>\nT Box<T>::get() const\n{\n    return T();\n}\n";
    h.useRealCode({ { "box.h", header }, { "use.cpp", "#include \"box.h\"\n" } });
    h.remember({ "box.h" });
    MemberEditRequest add;
    add.op = MemberEditRequest::Op::TemplateParameter;
    add.classId = h.id("Box");
    add.text = "int N";
    std::string error;
    ASSERT_TRUE(h.request(add, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\ntemplate <typename T, int N>\nclass Box {\npublic:\n    T get() const;\n};\n\n"
                                 "template <typename T, int N>\nT Box<T, N>::get() const\n{\n    return T();\n}\n");
    h.undoToSameBytes();

    MemberEditRequest rename;
    rename.op = MemberEditRequest::Op::RenameTemplateParameter;
    rename.classId = h.id("Box");
    rename.text2 = "T";
    rename.text = "Item";
    ASSERT_TRUE(h.request(rename, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\ntemplate <typename Item>\nclass Box {\npublic:\n    Item get() const;\n};\n\n"
                                 "template <typename Item>\nItem Box<Item>::get() const\n{\n    return Item();\n}\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl3d, AMethodBecomesAMemberTemplateAndItsReturnTypeANewClassParameter) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    h.remember({ "box.h", "box.cpp", "CMakeLists.txt" });
    MemberEditRequest t;
    t.op = MemberEditRequest::Op::MemberTemplate;
    t.classId = h.id("Box");
    t.memberId = h.member("Box", "get");
    t.on = true;
    t.text = "typename U";
    std::string error;
    ASSERT_TRUE(h.request(t, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\nclass Box {\npublic:\n    template <typename U>\n    int get() const;\n};\n\n"
                                 "template <typename U>\nint Box::get() const\n{\n    return 1;\n}\n");
    EXPECT_FALSE(fs::exists(h.dir / "box.cpp")) << "nothing left in it";
    h.undoToSameBytes();

    MemberEditRequest type;
    type.op = MemberEditRequest::Op::ReturnType;
    type.classId = h.id("Box");
    type.memberId = h.member("Box", "get");
    type.text = "X";
    type.addTemplateParameter = "typename X";
    ASSERT_TRUE(h.request(type, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\ntemplate <typename X>\nclass Box {\npublic:\n    X get() const;\n};\n\n"
                                 "template <typename X>\nX Box<X>::get() const\n{\n    return 1;\n}\n");
    EXPECT_EQ(h.buffer("CMakeLists.txt"), "add_library(geo STATIC)\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl3d, AParameterIsRenamedAndANewOneWithoutADefaultLeavesTheCallsToTheCheck) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nclass Box {\npublic:\n    void scale(double factor);\n};\n";
    const char* source = "#include \"box.h\"\n\nvoid Box::scale(double factor)\n{\n    (void)factor;\n}\n";
    h.useRealCode({ { "box.h", header }, { "box.cpp", source } });
    h.remember({ "box.h", "box.cpp" });
    MemberEditRequest rename;
    rename.op = MemberEditRequest::Op::RenameParameter;
    rename.classId = h.id("Box");
    rename.memberId = h.member("Box", "scale");
    rename.index = 0;
    rename.text = "by";
    std::string error;
    ASSERT_TRUE(h.request(rename, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\nclass Box {\npublic:\n    void scale(double by);\n};\n");
    EXPECT_EQ(h.buffer("box.cpp"), "#include \"box.h\"\n\nvoid Box::scale(double by)\n{\n    (void)by;\n}\n");
    EXPECT_EQ(h.edits->undoLabel(), "Rename factor to by in scale");
    h.undoToSameBytes();

    MemberEditRequest add;
    add.op = MemberEditRequest::Op::Signature;
    add.classId = h.id("Box");
    add.memberId = h.member("Box", "scale");
    MemberEditParameter kept;
    kept.from = 0;
    MemberEditParameter added;
    added.declaration = "bool snap";
    add.parameters = { kept, added };
    EXPECT_FALSE(h.request(add, &error)) << "the dialog's rule: a value for the calls or a default";
    add.callsMayFail = true;
    ASSERT_TRUE(h.request(add, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\nclass Box {\npublic:\n    void scale(double factor, bool snap);\n};\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl3d, MoveToNamespaceRenamesTheBlockAndQualifiedUses) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nnamespace geo {\n\nclass Box {\npublic:\n    int get() const;\n};\n\n}  // namespace geo\n";
    const char* source = "#include \"box.h\"\n\nnamespace geo {\n\nint Box::get() const\n{\n    return 1;\n}\n\n}  // namespace geo\n";
    const char* user = "#include \"box.h\"\n\nint use()\n{\n    geo::Box b;\n    return b.get();\n}\n";
    h.useRealCode({ { "box.h", header }, { "box.cpp", source }, { "use.cpp", user } });
    h.remember({ "box.h", "box.cpp", "use.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::MoveNamespace;
    r.classId = h.id("Box");
    r.text = "shapes";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\nnamespace shapes {\n\nclass Box {\npublic:\n    int get() const;\n};\n\n}  // namespace shapes\n");
    EXPECT_EQ(h.buffer("box.cpp"), "#include \"box.h\"\n\nnamespace shapes {\n\nint Box::get() const\n{\n    return 1;\n}\n\n}  // namespace shapes\n");
    EXPECT_EQ(h.buffer("use.cpp"), "#include \"box.h\"\n\nint use()\n{\n    shapes::Box b;\n    return b.get();\n}\n");
    EXPECT_EQ(h.edits->undoLabel(), "Move Box to shapes");
    h.undoToSameBytes();
}

TEST(ClassEditsCl3d, RenamingANewClassBeforeItIsSavedRenamesItsFiles) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    MemberEditRequest add;
    add.op = MemberEditRequest::Op::NewClass;
    add.text = "LineSegment";
    add.nearClassId = h.id("Box");
    std::string error;
    ASSERT_TRUE(h.request(add, &error)) << error;
    h.indexBuffers({ "line_segment.h", "line_segment.cpp" });
    ASSERT_FALSE(h.id("LineSegment").empty());
    h.remember({ "line_segment.h", "line_segment.cpp", "CMakeLists.txt" });
    MemberEditRequest rename;
    rename.op = MemberEditRequest::Op::Rename;
    rename.classId = h.id("LineSegment");
    rename.text = "Segment";
    ASSERT_TRUE(h.request(rename, &error)) << error;
    EXPECT_EQ(h.tabs->bufferFor(h.path("line_segment.h")), nullptr);
    EXPECT_EQ(h.buffer("segment.h"), "#pragma once\n\nclass Segment {\npublic:\n};\n");
    EXPECT_EQ(h.buffer("segment.cpp"), "#include \"segment.h\"\n");
    EXPECT_EQ(h.buffer("CMakeLists.txt"), "add_library(geo STATIC\n    box.cpp\n    segment.cpp)\n");
    h.undoToSameBytes({ "segment.h", "segment.cpp" });
}

TEST(ClassEditsCl3d, AddClassFromAFolderPutsItsFilesThere) {
    ProjectHarness h;
    h.useRealCode({ { "box.h", kPlainHeader }, { "box.cpp", kPlainSource } });
    h.target({ "box.cpp" });
    fs::create_directories(h.dir / "parts");
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::NewClass;
    r.text = "Wheel";
    r.scope = "parts";
    r.folder = (h.dir / "parts").generic_u8string();
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("parts/wheel.h"), "#pragma once\n\nnamespace parts {\n\nclass Wheel {\npublic:\n};\n\n}  // namespace parts\n");
    EXPECT_NE(h.buffer("CMakeLists.txt").find("parts/wheel.cpp"), std::string::npos) << h.buffer("CMakeLists.txt");
    h.undoToSameBytes({ "parts/wheel.h", "parts/wheel.cpp" });
}

TEST(ClassEditsCl3d, AParameterRetypedToANewTemplateParameterMakesTheClassATemplate) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nclass Box {\npublic:\n    void put(int item);\n};\n";
    const char* source = "#include \"box.h\"\n\nvoid Box::put(int item)\n{\n    (void)item;\n}\n";
    h.useRealCode({ { "box.h", header }, { "box.cpp", source } });
    h.target({ "box.cpp" });
    h.remember({ "box.h", "box.cpp", "CMakeLists.txt" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::Signature;
    r.classId = h.id("Box");
    r.memberId = h.member("Box", "put");
    MemberEditParameter p;
    p.from = 0;
    p.declaration = "T item";
    r.parameters = { p };
    r.addTemplateParameter = "typename T";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("box.h"), "#pragma once\n\ntemplate <typename T>\nclass Box {\npublic:\n    void put(T item);\n};\n\n"
                                 "template <typename T>\nvoid Box<T>::put(T item)\n{\n    (void)item;\n}\n");
    EXPECT_FALSE(fs::exists(h.dir / "box.cpp"));
    EXPECT_EQ(h.buffer("CMakeLists.txt"), "add_library(geo STATIC)\n");
    h.undoToSameBytes();
}

// --- CL-3d follow-ups ---

TEST(ClassEditsCl3d, AReturnTypeChangesInEveryOverride) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nclass Shape {\npublic:\n    virtual int area() const;\n};\n\n"
                         "class Circle : public Shape {\npublic:\n    int area() const override;\n};\n";
    const char* source = "#include \"geo.h\"\n\nint Shape::area() const\n{\n    return 0;\n}\n\nint Circle::area() const\n{\n    return 1;\n}\n";
    h.useRealCode({ { "geo.h", header }, { "geo.cpp", source } });
    h.remember({ "geo.h", "geo.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::ReturnType;
    r.classId = h.id("Shape");
    r.memberId = h.member("Shape", "area");
    r.text = "double";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("geo.h"), "#pragma once\n\nclass Shape {\npublic:\n    virtual double area() const;\n};\n\n"
                                 "class Circle : public Shape {\npublic:\n    double area() const override;\n};\n");
    EXPECT_EQ(h.buffer("geo.cpp"), "#include \"geo.h\"\n\ndouble Shape::area() const\n{\n    return 0;\n}\n\ndouble Circle::area() const\n{\n    return 1;\n}\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl3d, AReturnTypeIsRefusedWhereAnOverrideIsCovariant) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nclass Shape {\npublic:\n    virtual Shape* clone() const;\n};\n\n"
                         "class Circle : public Shape {\npublic:\n    Circle* clone() const override;\n};\n";
    h.useRealCode({ { "geo.h", header } });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::ReturnType;
    r.classId = h.id("Shape");
    r.memberId = h.member("Shape", "clone");
    r.text = "const Shape*";
    std::string error;
    EXPECT_FALSE(h.request(r, &error));
    EXPECT_EQ(error, "Circle::clone returns Circle* (covariant): it wouldn't follow 'const Shape*'");
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(ClassEditsCl3d, MoveToNamespaceFollowsUsingsAndListsWhatAHeadersDirectiveHides) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nnamespace geo {\n\nclass Box {\npublic:\n    int get() const { return 1; }\n};\n\n}  // namespace geo\n";
    const char* all = "#pragma once\n#include \"box.h\"\nusing namespace geo;\n";
    const char* decl = "#include \"box.h\"\nusing geo::Box;\nint a() { Box b; return b.get(); }\n";
    const char* directive = "#include \"box.h\"\nusing namespace geo;\nint c() { Box b; return b.get(); }\n";
    const char* unseen = "#include \"all.h\"\nint d() { Box b; return b.get(); }\n";
    h.useRealCode({ { "box.h", header }, { "all.h", all }, { "decl.cpp", decl }, { "directive.cpp", directive }, { "unseen.cpp", unseen } });
    h.remember({ "box.h", "decl.cpp", "directive.cpp", "unseen.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::MoveNamespace;
    r.classId = h.id("Box");
    r.text = "shapes";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("decl.cpp"), "#include \"box.h\"\nusing shapes::Box;\nint a() { shapes::Box b; return b.get(); }\n");
    EXPECT_EQ(h.buffer("directive.cpp"), "#include \"box.h\"\nusing namespace geo;\nint c() { shapes::Box b; return b.get(); }\n");
    EXPECT_EQ(h.buffer("unseen.cpp"), unseen) << "left for the compile check";
    const std::vector<std::string> notes = h.messages(false);
    EXPECT_NE(std::find(notes.begin(), notes.end(),
                        "not changed: unseen.cpp:2 names Box through a 'using namespace geo' it doesn't hold: it needs shapes::Box"),
              notes.end()) << h.all();
    h.undoToSameBytes();
}

// --- CL-4: relationships ---

namespace {

const char* kCanvasH = "#pragma once\n\nclass Canvas {\npublic:\n    Canvas();\n    void add();\n\nprivate:\n    int count_ = 0;\n};\n";
const char* kCanvasCpp = "#include \"canvas.h\"\n\nCanvas::Canvas()\n{\n}\n\nvoid Canvas::add()\n{\n    ++count_;\n}\n";
const char* kShapeH = "#pragma once\n\nclass Shape {\npublic:\n    virtual ~Shape() = default;\n};\n";

MemberEditRequest relate(ProjectHarness& h, const std::string& from, const std::string& to, const std::string& kind) {
    MemberEditRequest r;
    r.op = kind == "inherits" ? MemberEditRequest::Op::AddBase : MemberEditRequest::Op::AddRelationship;
    r.classId = h.id(from);
    r.nearClassId = h.id(to);
    r.text = kind;
    r.access = kind == "inherits" ? classmodel::Access::Public : classmodel::Access::Private;
    return r;
}

} // namespace

TEST(ClassEditsCl4, HasManyOwnedWritesTheFieldAndTheInclude) {
    ProjectHarness h;
    h.useRealCode({ { "canvas.h", kCanvasH }, { "canvas.cpp", kCanvasCpp }, { "shape.h", kShapeH } });
    h.remember({ "canvas.h", "canvas.cpp", "shape.h" });
    std::string error;
    ASSERT_TRUE(h.request(relate(h, "Canvas", "Shape", "has-many-owned"), &error)) << error;
    EXPECT_EQ(h.buffer("canvas.h"), "#pragma once\n#include <memory>\n#include <vector>\n\n#include \"shape.h\"\n\nclass Canvas {\npublic:\n    Canvas();\n    void add();\n\n"
                                    "private:\n    int count_ = 0;\n    std::vector<std::unique_ptr<Shape>> shapes_;\n};\n");
    EXPECT_EQ(h.edits->undoLabel(), "Add shapes_ to Canvas (has many, owned)");
    h.undoToSameBytes();
}

TEST(ClassEditsCl4, EachKindWritesItsMember) {
    const std::vector<std::pair<std::string, std::string>> kinds = {
        { "has-one-owned", "    std::unique_ptr<Shape> shape_;\n" },
        { "has-one-value", "    Shape shape_;\n" },
        { "has-many-value", "    std::vector<Shape> shapes_;\n" },
        { "keyed", "    std::map<int, std::unique_ptr<Shape>> shapes_;\n" },
        { "refers-one", "    Shape* shape_ = nullptr;\n" },
        { "refers-many", "    std::vector<Shape*> shapes_;\n" },
        { "shares", "    std::shared_ptr<Shape> shape_;\n" },
        { "weak", "    std::weak_ptr<Shape> shape_;\n" },
    };
    for (const auto& kind : kinds) {
        ProjectHarness h;
        h.useRealCode({ { "canvas.h", kCanvasH }, { "canvas.cpp", kCanvasCpp }, { "shape.h", kShapeH } });
        h.remember({ "canvas.h" });
        MemberEditRequest r = relate(h, "Canvas", "Shape", kind.first);
        r.scope = "int";
        std::string error;
        ASSERT_TRUE(h.request(r, &error)) << kind.first << ": " << error;
        EXPECT_NE(h.buffer("canvas.h").find("    int count_ = 0;\n" + kind.second + "};\n"), std::string::npos) << kind.first << "\n" << h.buffer("canvas.h");
        // A pointer or reference needs only a declaration.
        const bool declared = kind.first == "refers-one" || kind.first == "refers-many";
        EXPECT_EQ(h.buffer("canvas.h").find(declared ? "class Shape;\n" : "#include \"shape.h\"\n") != std::string::npos, true) << kind.first;
        h.undoToSameBytes();
    }
}

TEST(ClassEditsCl4, InheritsFromAddsTheBaseAndRefusesACycle) {
    ProjectHarness h;
    h.useRealCode({ { "canvas.h", kCanvasH }, { "canvas.cpp", kCanvasCpp }, { "shape.h", kShapeH } });
    h.remember({ "canvas.h" });
    std::string error;
    ASSERT_TRUE(h.request(relate(h, "Canvas", "Shape", "inherits"), &error)) << error;
    EXPECT_NE(h.buffer("canvas.h").find("#include \"shape.h\"\n\nclass Canvas : public Shape {\n"), std::string::npos) << h.buffer("canvas.h");
    h.undoToSameBytes();
    // The relationship's other way round, when Shape derives from Canvas already.
    ProjectHarness g;
    g.useRealCode({ { "canvas.h", kCanvasH }, { "shape.h", "#pragma once\n#include \"canvas.h\"\n\nclass Shape : public Canvas {\n};\n" } });
    EXPECT_FALSE(g.request(relate(g, "Canvas", "Shape", "inherits"), &error));
    EXPECT_EQ(error, "Shape derives from Canvas: Canvas can't derive from it");
}

TEST(ClassEditsCl4, OwnsToSharesRewritesMakeUnique) {
    ProjectHarness h;
    const char* header = "#pragma once\n#include <memory>\n#include <vector>\n\nclass Shape {\n};\n\nclass Canvas {\npublic:\n    void add();\n\n"
                         "private:\n    std::vector<std::unique_ptr<Shape>> shapes_;\n};\n";
    const char* source = "#include \"canvas.h\"\n\nvoid Canvas::add()\n{\n    shapes_.push_back(std::make_unique<Shape>());\n}\n";
    h.useRealCode({ { "canvas.h", header }, { "canvas.cpp", source } });
    h.remember({ "canvas.h", "canvas.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::FieldType;
    r.classId = h.id("Canvas");
    r.memberId = h.member("Canvas", "shapes_");
    r.text = "std::vector<std::shared_ptr<Shape>>";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("canvas.h").find("    std::vector<std::shared_ptr<Shape>> shapes_;\n"), std::string::npos);
    EXPECT_EQ(h.buffer("canvas.cpp"), "#include \"canvas.h\"\n\nvoid Canvas::add()\n{\n    shapes_.push_back(std::make_shared<Shape>());\n}\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl4, TheOwnsRawFixMakesItUniqueAndRemovesTheDeletes) {
    ProjectHarness h;
    const char* header = "#pragma once\n#include <memory>\n\nclass Shape {\n};\n\nclass Canvas {\npublic:\n    Canvas();\n    ~Canvas();\n\n"
                         "private:\n    Shape* shape_ = nullptr;\n};\n";
    const char* source = "#include \"canvas.h\"\n\nCanvas::Canvas()\n{\n    shape_ = new Shape();\n}\n\nCanvas::~Canvas()\n{\n    delete shape_;\n}\n";
    h.useRealCode({ { "canvas.h", header }, { "canvas.cpp", source } });
    h.remember({ "canvas.h", "canvas.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::FieldType;
    r.classId = h.id("Canvas");
    r.memberId = h.member("Canvas", "shape_");
    r.text = "std::unique_ptr<Shape>";
    r.removeDeletes = true;
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_NE(h.buffer("canvas.h").find("    std::unique_ptr<Shape> shape_ = nullptr;\n"), std::string::npos) << h.buffer("canvas.h");
    EXPECT_EQ(h.buffer("canvas.cpp"), "#include \"canvas.h\"\n\nCanvas::Canvas()\n{\n    shape_ = std::make_unique<Shape>();\n}\n\nCanvas::~Canvas()\n{\n}\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl4, MovingAFieldWithNoWayThereAddsTheRelationshipAndReachesThroughIt) {
    ProjectHarness h;
    const char* canvas = "#pragma once\n#include <string>\n\nclass Canvas {\npublic:\n    void save();\n\nprivate:\n    std::string path_;\n};\n";
    const char* canvasCpp = "#include \"canvas.h\"\n\nvoid Canvas::save()\n{\n    path_.clear();\n}\n";
    const char* document = "#pragma once\n\nclass Document {\npublic:\n    void open();\n};\n";
    const char* documentCpp = "#include \"document.h\"\n\nvoid Document::open()\n{\n}\n";
    h.useRealCode({ { "canvas.h", canvas }, { "canvas.cpp", canvasCpp }, { "document.h", document }, { "document.cpp", documentCpp } });
    h.remember({ "canvas.h", "canvas.cpp", "document.h", "document.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::TransferMember;
    r.classId = h.id("Canvas");
    r.memberId = h.member("Canvas", "path_");
    r.nearClassId = h.id("Document");
    r.text = "move";
    std::string error;
    EXPECT_FALSE(h.request(r, &error));
    EXPECT_EQ(error, "no field of Canvas reaches Document: choose a relationship to add");
    r.text2 = "std::unique_ptr<Document> document_";
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("canvas.h"), "#pragma once\n#include <memory>\n#include <string>\n#include \"document.h\"\n\nclass Canvas {\npublic:\n    void save();\n\n"
                                    "private:\n    std::unique_ptr<Document> document_;\n};\n");
    EXPECT_EQ(h.buffer("canvas.cpp"), "#include \"canvas.h\"\n\nvoid Canvas::save()\n{\n    document_->path_.clear();\n}\n");
    EXPECT_EQ(h.buffer("document.h"), "#pragma once\n#include <string>\n\nclass Document {\npublic:\n    void open();\nprivate:\n    std::string path_;\n};\n");
    EXPECT_EQ(h.edits->undoLabel(), "Move path_ to Document");
    h.undoToSameBytes();
}

TEST(ClassEditsCl4, MovingAMethodThroughAnExistingFieldRewritesItsCalls) {
    ProjectHarness h;
    const char* header = "#pragma once\n\nclass Document {\npublic:\n    void open();\n};\n\nclass Canvas {\npublic:\n    void save();\n    void run();\n\n"
                         "private:\n    Document document_;\n};\n";
    const char* source = "#include \"two.h\"\n\nvoid Document::open()\n{\n}\n\nvoid Canvas::save()\n{\n}\n\nvoid Canvas::run()\n{\n    save();\n}\n";
    h.useRealCode({ { "two.h", header }, { "two.cpp", source } });
    h.remember({ "two.h", "two.cpp" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::TransferMember;
    r.classId = h.id("Canvas");
    r.memberId = h.member("Canvas", "save");
    r.nearClassId = h.id("Document");
    r.text = "move";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("two.h"), "#pragma once\n\nclass Document {\npublic:\n    void open();\n    void save();\n};\n\nclass Canvas {\npublic:\n    void run();\n\n"
                                 "private:\n    Document document_;\n};\n");
    EXPECT_EQ(h.buffer("two.cpp"), "#include \"two.h\"\n\nvoid Document::open()\n{\n}\n\nvoid Document::save()\n{\n}\n\nvoid Canvas::run()\n{\n    document_.save();\n}\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl4, PullUpPushDownAndCopy) {
    const char* header = "#pragma once\n\nclass Shape {\npublic:\n    virtual ~Shape();\n};\n\nclass Circle : public Shape {\npublic:\n    double radius() const;\n\n"
                         "protected:\n    double radius_ = 0;\n};\n";
    const char* source = "#include \"geo.h\"\n\nShape::~Shape()\n{\n}\n\ndouble Circle::radius() const\n{\n    return radius_;\n}\n";
    {
        ProjectHarness h;
        h.useRealCode({ { "geo.h", header }, { "geo.cpp", source } });
        h.remember({ "geo.h", "geo.cpp" });
        MemberEditRequest r;
        r.op = MemberEditRequest::Op::TransferMember;
        r.classId = h.id("Circle");
        r.memberId = h.member("Circle", "radius");
        r.nearClassId = h.id("Shape");
        r.text = "pull";
        std::string error;
        ASSERT_TRUE(h.request(r, &error)) << error;
        EXPECT_EQ(h.buffer("geo.h"), "#pragma once\n\nclass Shape {\npublic:\n    virtual ~Shape();\n    double radius() const;\n};\n\n"
                                     "class Circle : public Shape {\n\nprotected:\n    double radius_ = 0;\n};\n");
        EXPECT_EQ(h.buffer("geo.cpp"), "#include \"geo.h\"\n\nShape::~Shape()\n{\n}\n\ndouble Shape::radius() const\n{\n    return radius_;\n}\n");
        EXPECT_EQ(h.edits->undoLabel(), "Pull radius up to Shape");
        h.undoToSameBytes();
        // Pushing down from the class that isn't the base is refused.
        r.text = "push";
        EXPECT_FALSE(h.request(r, &error));
        EXPECT_EQ(error, "Shape doesn't derive from Circle: nothing to push down to");
    }
    {
        ProjectHarness h;
        const char* base = "#pragma once\n\nclass Shape {\npublic:\n    virtual ~Shape();\n\nprotected:\n    int id_ = 0;\n};\n\n"
                           "class Circle : public Shape {\npublic:\n    double radius() const;\n};\n";
        h.useRealCode({ { "geo.h", base }, { "geo.cpp", source } });
        h.remember({ "geo.h", "geo.cpp" });
        MemberEditRequest r;
        r.op = MemberEditRequest::Op::TransferMember;
        r.classId = h.id("Shape");
        r.memberId = h.member("Shape", "id_");
        r.nearClassId = h.id("Circle");
        r.text = "push";
        std::string error;
        ASSERT_TRUE(h.request(r, &error)) << error;
        EXPECT_EQ(h.buffer("geo.h"), "#pragma once\n\nclass Shape {\npublic:\n    virtual ~Shape();\n};\n\n"
                                     "class Circle : public Shape {\npublic:\n    double radius() const;\nprotected:\n    int id_ = 0;\n};\n");
        h.undoToSameBytes();
        r.text = "copy";
        ASSERT_TRUE(h.request(r, &error)) << error;
        EXPECT_NE(h.buffer("geo.h").find("protected:\n    int id_ = 0;\n};\n\nclass Circle"), std::string::npos) << "kept";
        EXPECT_NE(h.buffer("geo.h").find("    double radius() const;\nprotected:\n    int id_ = 0;\n};\n"), std::string::npos) << h.buffer("geo.h");
        EXPECT_EQ(h.edits->undoLabel(), "Copy id_ to Circle");
        h.undoToSameBytes();
    }
}

// --- CL-4 follow-ups ---

TEST(ClassEditsCl4, AMovedMemberBringsWhatItsTypeNeeds) {
    ProjectHarness h;
    const char* canvas = "#pragma once\n#include <memory>\n#include \"shape.h\"\n\nclass Canvas {\nprivate:\n    std::unique_ptr<Shape> owned_;\n    Shape* current_ = nullptr;\n};\n";
    const char* document = "#pragma once\n\nclass Document {\npublic:\n    void open();\n};\n";
    h.useRealCode({ { "shape.h", kShapeH }, { "canvas.h", canvas }, { "document.h", document },
                    { "document.cpp", "#include \"document.h\"\n\nvoid Document::open()\n{\n}\n" } });
    h.remember({ "canvas.h", "document.h" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::TransferMember;
    r.classId = h.id("Canvas");
    r.nearClassId = h.id("Document");
    r.text = "copy";
    std::string error;
    // A pointer: a forward declaration is enough.
    r.memberId = h.member("Canvas", "current_");
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("document.h"), "#pragma once\n\nclass Shape;\n\nclass Document {\npublic:\n    void open();\nprivate:\n    Shape* current_ = nullptr;\n};\n");
    h.undoToSameBytes();
    // Owned: the project header and <memory>.
    r.memberId = h.member("Canvas", "owned_");
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("document.h"), "#pragma once\n#include <memory>\n\n#include \"shape.h\"\n\nclass Document {\npublic:\n    void open();\nprivate:\n"
                                      "    std::unique_ptr<Shape> owned_;\n};\n");
    h.undoToSameBytes();
}

TEST(ClassEditsCl4, ChangeTypeAddsTheStandardHeaderItNeeds) {
    ProjectHarness h;
    const char* header = "#pragma once\n#include <string>\n\nclass Shape {\n};\n\nclass Canvas {\nprivate:\n    Shape shape_;\n};\n";
    h.useRealCode({ { "canvas.h", header } });
    h.remember({ "canvas.h" });
    MemberEditRequest r;
    r.op = MemberEditRequest::Op::FieldType;
    r.classId = h.id("Canvas");
    r.memberId = h.member("Canvas", "shape_");
    r.text = "std::optional<Shape>";
    std::string error;
    ASSERT_TRUE(h.request(r, &error)) << error;
    EXPECT_EQ(h.buffer("canvas.h"), "#pragma once\n#include <optional>\n#include <string>\n\nclass Shape {\n};\n\nclass Canvas {\nprivate:\n    std::optional<Shape> shape_;\n};\n");
    h.undoToSameBytes();
}

// --- CL-5: the class tools ---

namespace {

const char* kToolShapeH = "#pragma once\n\nclass Shape {\npublic:\n    double area() const;\n};\n";
const char* kToolShapeCpp = "#include \"shape.h\"\n\ndouble Shape::area() const\n{\n    return 0.0;\n}\n";
const char* kToolCanvasH = "#pragma once\n\nclass Canvas {\npublic:\n    void draw();\n\nprivate:\n    int count_ = 0;\n};\n";
const char* kToolCanvasCpp = "#include \"canvas.h\"\n\nvoid Canvas::draw()\n{\n    count_ = 1;\n}\n";

// A harness whose class model follows the buffers (as the explorer's classesNow does), classified by the C++ rules.
struct ToolHarness : ProjectHarness {
    std::size_t applied = 0;   // onApplied reports
    std::vector<FileChange> lastApplied;
    ToolHarness() {
        useRealCode({ { "shape.h", kToolShapeH }, { "shape.cpp", kToolShapeCpp }, { "canvas.h", kToolCanvasH }, { "canvas.cpp", kToolCanvasCpp } });
        classify();
        remember({ "shape.h", "shape.cpp", "canvas.h", "canvas.cpp" });
        edits->onApplied.add([this](ClassEdits&, const std::vector<FileChange>& changes) {
            ++applied;
            lastApplied = changes;
            return newui::SyncReturn::Handled;
        });
    }
    void classify() {
        const classmodel::RuleTable rules = classmodel::RuleTable::cppDefaults();
        for (auto& t : classes->types) {
            auto copy = std::make_shared<classmodel::Type>(*t.second);
            for (classmodel::Field& f : copy->fields) {
                f.classification = rules.classify(f);
            }
            t.second = copy;
        }
    }
    ClassesNow now() {
        return [this](const std::vector<std::pair<std::wstring, std::wstring>>& files) {
            std::vector<std::string> paths = real.files();
            for (const auto& f : files) {
                const std::string p = cpptools::ProjectIndex::normalizePath(fs::path(f.first).generic_u8string());
                const std::string text = newui::wideToUtf8(f.second);
                real.updateFile(p, &text);
                paths.push_back(p);
            }
            codeIndex = real.snapshot();
            cpptools::CppClassProvider provider(real);
            classes->types.clear();
            for (classmodel::Type& t : provider.typesOfIndexed(paths)) {
                const std::string typeId = t.id;
                classes->types[typeId] = std::make_shared<classmodel::Type>(std::move(t));
            }
            classify();
            return std::shared_ptr<const ClassSnapshot>(classes);
        };
    }
    ClassToolEdit run(const std::string& operations) {
        json5::document doc;
        EXPECT_FALSE(json5::from_string(operations, doc)) << operations;
        return runClassEdit(*edits, doc, now(), "Claude");
    }
};

}  // namespace

TEST(ClassTools, AListOfShapesAndAVirtualAreaAreOneUndoStepReportedOnce) {
    ToolHarness h;
    const ClassToolEdit done = h.run(R"([{"op":"add_relationship","class":"Canvas","to":"Shape","choice":"has-many-owned"},
                                         {"op":"toggle","class":"Shape","member":"area","flag":"virtual","on":true}])");
    ASSERT_TRUE(done.ok) << done.error;
    EXPECT_EQ(done.done, (std::vector<std::string>{ "Added field shapes_ (has many Shape, owned) to Canvas", "Made Shape::area virtual" }));
    EXPECT_EQ(done.undo, "Claude: Added field shapes_ (has many Shape, owned) to Canvas; Made Shape::area virtual");
    EXPECT_EQ(h.edits->undoLabel(), done.undo);
    EXPECT_EQ(h.edits->lastEditId(), done.id);
    EXPECT_EQ(done.files.size(), 2u);
    EXPECT_EQ(h.buffer("canvas.h"), "#pragma once\n#include <memory>\n#include <vector>\n\n#include \"shape.h\"\n\nclass Canvas {\npublic:\n    void draw();\n\n"
                                    "private:\n    int count_ = 0;\n    std::vector<std::unique_ptr<Shape>> shapes_;\n};\n");
    EXPECT_EQ(h.buffer("shape.h"), "#pragma once\n\nclass Shape {\npublic:\n    virtual double area() const;\n};\n");
    // One report, one change a file.
    EXPECT_EQ(h.applied, 1u);
    EXPECT_EQ(h.lastApplied.size(), 2u);
    // One undo takes back both.
    h.undoToSameBytes();
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(ClassTools, ARefusedOperationChangesNothingAndSaysWhichAndWhy) {
    ToolHarness h;
    const ClassToolEdit done = h.run(R"([{"op":"add_field","class":"Canvas","declaration":"int total_ = 0"},
                                         {"op":"rename","class":"Shape","member":"perimeter","name":"edge"}])");
    EXPECT_FALSE(done.ok);
    EXPECT_EQ(done.error, "operation 2 (rename): Shape has no member perimeter; the operations before it were taken back; nothing was changed");
    for (const auto& entry : h.before) {
        EXPECT_EQ(h.buffer(entry.first), entry.second) << entry.first;
    }
    EXPECT_FALSE(h.edits->canUndo());
    EXPECT_EQ(h.applied, 0u) << "nothing reported";
    // A planner's own refusal is named the same way.
    const ClassToolEdit refused = h.run(R"([{"op":"add_relationship","class":"Canvas","to":"Shape","choice":"inherits"},
                                            {"op":"add_base","class":"Shape","base":"Canvas"}])");
    EXPECT_FALSE(refused.ok);
    EXPECT_EQ(refused.error.rfind("operation 2 (add_base): ", 0), 0u) << refused.error;
    EXPECT_EQ(h.buffer("canvas.h"), h.before["canvas.h"]);
    EXPECT_FALSE(h.edits->canUndo());
}

TEST(ClassTools, AnOperationPlansOnTheOnesBeforeIt) {
    ToolHarness h;
    // The field the first adds is renamed by the second, and its use by the third's method.
    const ClassToolEdit done = h.run(R"([{"op":"add_field","class":"Canvas","declaration":"int total_ = 0"},
                                         {"op":"rename","class":"Canvas","member":"total_","name":"sum_"},
                                         {"op":"rename","class":"Canvas","member":"count_","name":"items_"}])");
    ASSERT_TRUE(done.ok) << done.error;
    EXPECT_EQ(h.buffer("canvas.h"), "#pragma once\n\nclass Canvas {\npublic:\n    void draw();\n\nprivate:\n    int items_ = 0;\n    int sum_ = 0;\n};\n");
    EXPECT_EQ(h.buffer("canvas.cpp"), "#include \"canvas.h\"\n\nvoid Canvas::draw()\n{\n    items_ = 1;\n}\n");
    EXPECT_EQ(done.done.back(), "Renamed Canvas::count_ to items_ (2 files)");
    h.undoToSameBytes();
}

TEST(ClassTools, SetOwnershipWritesWhatTheMenuWrites) {
    ToolHarness h;
    ASSERT_TRUE(h.run(R"([{"op":"add_relationship","class":"Canvas","to":"Shape","choice":"has-many-owned"}])").ok);
    const ClassToolEdit done = h.run(R"([{"op":"set_ownership","class":"Canvas","member":"shapes_","ownership":"shared"}])");
    ASSERT_TRUE(done.ok) << done.error;
    EXPECT_NE(h.buffer("canvas.h").find("    std::vector<std::shared_ptr<Shape>> shapes_;\n"), std::string::npos) << h.buffer("canvas.h");
    EXPECT_EQ(done.done.front(), "Changed Canvas::shapes_ to std::vector<std::shared_ptr<Shape>>");
}

TEST(ClassTools, TheReadToolsGiveTheModel) {
    ToolHarness h;
    ASSERT_TRUE(h.run(R"([{"op":"add_relationship","class":"Canvas","to":"Shape","choice":"has-many-owned"}])").ok);
    const auto text = [](mcp::ResultBuilder& b) { return mcp::toJsonText(b.finish()); };
    {
        mcp::ResultBuilder b;
        findClasses(b, *h.classes, "sha", 10);
        const std::string json = text(b);
        EXPECT_NE(json.find(R"("name":"Shape","kind":"class","at":")"), std::string::npos) << json;
        EXPECT_EQ(json.find("Canvas"), std::string::npos) << json;
    }
    {
        mcp::ResultBuilder b;
        std::string error;
        ASSERT_TRUE(describeClass(b, *h.classes, "Canvas", false, error)) << error;
        const std::string json = text(b);
        EXPECT_NE(json.find(R"("name":"shapes_","type":"std::vector<std::unique_ptr<Shape>>","access":"private","relationship":{"kind":"owns","multiplicity":"many","certainty":"declared","target":"Shape")"),
                  std::string::npos) << json;
        EXPECT_NE(json.find(R"j("name":"draw","signature":"void draw()","access":"public")j"), std::string::npos) << json;
        EXPECT_NE(json.find(R"(canvas.cpp:3")"), std::string::npos) << "draw's definition: " << json;
    }
    {
        mcp::ResultBuilder b;
        std::string error;
        ASSERT_TRUE(describeRelations(b, *h.classes, "Shape", 1, error)) << error;
        const std::string json = text(b);
        EXPECT_NE(json.find(R"({"from":"Canvas","to":"Shape","kind":"owns","multiplicity":"many","certainty":"declared","via":"shapes_","container":"std::vector"})"),
                  std::string::npos) << json;
    }
    mcp::ResultBuilder b;
    std::string error;
    EXPECT_FALSE(describeClass(b, *h.classes, "Nothing", false, error));
    EXPECT_EQ(error, "no class Nothing in the class model (class_find lists them)");
}
