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
            i = codeIndex;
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
