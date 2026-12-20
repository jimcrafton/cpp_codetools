// Member edits through the language back end (docs/class-view-plan.md §5.1, §5.2, CL-3b): a view's request planned by
// the C++ back end into one class edit, applied to the buffers and undone to the same bytes, and the checks that read
// the code through classmodel::CodeIndex (here a fake one) and the class model.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>

#include <classmodel/codeindex.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include "../3rdparty/newui/unittests/testowner.h"
#include "../extension/NativeEditControls/ClassEdits.h"
#include "../extension/NativeEditControls/CppClassEditBackend.h"
#include "../extension/NativeEditControls/DocumentTabs.h"
#include "../extension/NativeEditControls/ExplorerClasses.h"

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
        text_ = changed;
        markDirty();
        return true;
    }
    std::wstring text_;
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
    std::shared_ptr<FakeIndex> index = std::make_shared<FakeIndex>();
    std::shared_ptr<ClassSnapshot> classes = std::make_shared<ClassSnapshot>();

    Harness() {
        fs::create_directories(dir);
        std::ofstream(dir / "geo.h", std::ios::binary) << kHeader;
        std::ofstream(dir / "geo.cpp", std::ios::binary) << kSource;
        index->geo = (dir / "geo.cpp").generic_u8string();
        index->user = (dir / "user.cpp").generic_u8string();
        index->circle = (dir / "circle.cpp").generic_u8string();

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
        edits->addBackend(std::make_unique<CppClassEditBackend>());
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
        edits->onTabDone.add([this](ClassEdits&, const std::wstring& path) {
            if (const auto open = tabs->find(path)) {
                tabs->close(*open);
            }
            return newui::SyncReturn::Handled;
        });
        edits->onContextWanted.add([this](ClassEdits&, std::shared_ptr<const classmodel::CodeIndex>& i,
                                          std::shared_ptr<const ClassSnapshot>& c) {
            i = index;
            c = classes;
            return newui::SyncReturn::Handled;
        });
    }
    ~Harness() {
        tabs->closeAll();
        root.destroy();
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
    bool request(MemberEditRequest r, std::string* error = nullptr) {
        std::string why;
        const bool ok = edits->request(r, why);
        if (error != nullptr) {
            *error = why;
        }
        return ok;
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
