// The C++ class model provider over real headers (docs/class-view-plan.md §8, CL-0): every row of §4's rule table, a
// raw pointer the class deletes, templates, a nested class, forward-declared targets, a macro-made member, a newui
// component owned through createOwned, and an incremental update after one buffer changes.

#include <cpptools/classprovider.h>
#include <cpptools/parser.h>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>

namespace fs = std::filesystem;
using namespace cpptools;
using classmodel::Certainty;
using classmodel::Multiplicity;
using classmodel::RelationKind;

namespace {

const char* kShapes = R"(#pragma once
#include <array>
#include <deque>
#include <flat_map>
#include <flat_set>
#include <forward_list>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gsl { template <class T> using owner = T; }

namespace geo {

class Shape {
public:
    virtual ~Shape() = default;
    virtual double area() const = 0;
};

class Circle : public Shape {
public:
    double area() const override;
    static int count();
private:
    double r_ = 1.0;
};

class Palette;   // defined in palette.h
class Nowhere;   // never defined

#define DECLARE_PROPERTY(type, name) type name##_ {};

class Canvas {
public:
    Canvas();
    ~Canvas();
    void draw() const;
    DECLARE_PROPERTY(int, zoom)
#if 1
    int debugFlags_ = 0;
#endif

    struct Cell { Shape* shape = nullptr; };

private:
    Circle byValue_;
    std::optional<Circle> maybe_;
    std::unique_ptr<Shape> owned_;
    std::shared_ptr<Shape> shared_;
    std::weak_ptr<Shape> weak_;
    gsl::owner<Shape*> gslOwned_ = nullptr;
    Shape* deleted_ = nullptr;
    Shape* raw_ = nullptr;
    Shape& ref_;
    const Shape& constRef_;
    std::span<Shape> span_;
    std::reference_wrapper<Shape> wrapped_;
    std::vector<std::unique_ptr<Shape>> vector_;
    std::list<Circle> list_;
    std::deque<Shape*> deque_;
    std::array<Circle, 3> array_;
    std::set<Shape*> set_;
    std::map<std::string, std::unique_ptr<Shape>> map_;
    std::unordered_map<int, Shape*> unorderedMap_;
    std::unordered_set<Shape*> unorderedSet_;
    std::multiset<Shape*> multiset_;
    std::unordered_multiset<Shape*> unorderedMultiset_;
    std::forward_list<Circle> forwardList_;
    std::flat_set<Shape*> flatSet_;
    std::multimap<int, std::unique_ptr<Shape>> multimap_;
    std::unordered_multimap<int, Shape*> unorderedMultimap_;
    std::flat_map<int, Circle> flatMap_;
    Palette* palette_ = nullptr;
    Nowhere* nowhere_ = nullptr;
    std::string name_ = "canvas";
    std::vector<Cell> cells_;
    static int instances_;
};

template <typename T>
class Holder {
public:
    const T& get() const { return value_; }
    template <typename U> void visit(U& u) const {}
    T value_;
    std::vector<T> values_;
    Shape* shape_ = nullptr;
};

} // namespace geo
)";

const char* kCanvasCpp = R"(#include "shapes.h"
namespace geo {
int Canvas::instances_ = 0;
Canvas::Canvas() : ref_(*raw_), constRef_(*raw_), wrapped_(*raw_) {}
Canvas::~Canvas() { delete deleted_; }
void Canvas::draw() const {}
double Circle::area() const { return r_; }
} // namespace geo
)";

const char* kPalette = R"(#pragma once
namespace geo {
class Palette {
public:
    int colors_ = 0;
};
} // namespace geo
)";

const char* kPaletteEdited = R"(#pragma once
namespace geo {
class Shape;
class Palette {
public:
    int colors_ = 0;
    Shape* favourite_ = nullptr;
};
} // namespace geo
)";

// A stand-in for newui with the shapes the project rules look for. Like the real one, it is outside the project's roots
// (a folder reached with -I), so the index has no records of its classes: only what libclang says when a project
// file uses them.
const char* kNewuiComponent = R"(#pragma once
namespace newui {
class Component {
public:
    template <typename T, typename... A> T* createOwned(A&&...) { return new T(); }
    void addComponent(Component* child);
};
class View : public Component {};
template <typename S, typename... A> class Delegate {};
}
)";
const char* kNewuiButton = R"(#pragma once
#include <newui/component.h>
namespace newui {
class Control : public View {};
class Button : public Control {};
}
)";
const char* kNewui = "#pragma once\n#include <newui/component.h>\n#include <newui/button.h>\n";

// As the IDE's own headers do: Button only forward-declared in the header, its definition seen by the .cpp.
const char* kToolbar = R"(#pragma once
#include <newui/component.h>
namespace newui { class Button; }
class Toolbar : public newui::View {
public:
    Toolbar();
private:
    newui::Button* run_ = nullptr;
    newui::Button* borrowed_ = nullptr;
};
)";
const char* kToolbarCpp = R"(#include "toolbar.h"
#include <newui/button.h>
Toolbar::Toolbar() { run_ = createOwned<newui::Button>(); }
)";

const char* kForm = R"(#pragma once
#include <newui/newui.h>

// A project class that is a component only through a framework base.
class Form : public newui::View {
public:
    Form() : ok_(createOwned<newui::Button>()) {
        cancel_ = createOwned<newui::Button>();
        extra_ = new newui::Button();
        addComponent(extra_);
    }
    newui::Delegate<Form> onClose;
private:
    newui::Button* ok_ = nullptr;
    newui::Button* cancel_ = nullptr;
    newui::Button* extra_ = nullptr;
    newui::Button* borrowed_ = nullptr;
};

// Derives from the framework through a project class.
class SubForm : public Form {};

class MainWindow : public newui::View {
public:
    MainWindow() {
        form_ = createOwned<Form>();
        sub_ = createOwned<SubForm>();
    }
private:
    Form* form_ = nullptr;
    SubForm* sub_ = nullptr;
    Form* shown_ = nullptr;
};
)";

class ClassProviderTest : public ::testing::Test {
protected:
    void SetUp() override {
        static int counter = 0;
        dir_ = fs::temp_directory_path() / ("cpptools_classprovider_" + std::to_string(++counter) + "_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir_);
        framework_ = fs::path(dir_.string() + "_framework");
        fs::create_directories(framework_ / "newui");
        std::ofstream(framework_ / "newui" / "newui.h", std::ios::binary | std::ios::trunc) << kNewui;
        std::ofstream(framework_ / "newui" / "component.h", std::ios::binary | std::ios::trunc) << kNewuiComponent;
        std::ofstream(framework_ / "newui" / "button.h", std::ios::binary | std::ios::trunc) << kNewuiButton;
        write("toolbar.h", kToolbar);
        write("toolbar.cpp", kToolbarCpp);
        write("shapes.h", kShapes);
        write("canvas.cpp", kCanvasCpp);
        write("palette.h", kPalette);
        write("form.h", kForm);
        configure(index_);
        files_ = { path("shapes.h"), path("canvas.cpp"), path("palette.h"), path("form.h"), path("toolbar.h"),
                   path("toolbar.cpp") };
    }
    void configure(ProjectIndex& index) {
        index.setRoots({ dir_.string() });
        const std::string include = "-I" + dir_.string();
        const std::string framework = "-I" + framework_.string();
        index.setFlagsProvider([include, framework](const std::string&) {
            std::vector<std::string> args = defaultCompileArgs();
            for (std::string& arg : args) {
                if (arg == "-std=c++17") {
                    arg = "-std=c++23";   // std::span, std::flat_map, std::flat_set
                }
            }
            args.push_back(include);
            args.push_back(framework);
            return args;
        });
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
        fs::remove_all(framework_, ec);
    }
    void write(const std::string& name, const std::string& text) {
        std::ofstream(dir_ / name, std::ios::binary | std::ios::trunc) << text;
    }
    std::string path(const std::string& name) const { return ProjectIndex::normalizePath((dir_ / name).string()); }

    const classmodel::Type& type(const classmodel::Model& model, const std::string& qualifiedName) {
        for (const classmodel::Type* t : model.findByName(qualifiedName)) {
            if (t->qualifiedName == qualifiedName) {
                return *t;
            }
        }
        static classmodel::Type none;
        ADD_FAILURE() << "no type " << qualifiedName;
        return none;
    }
    static const classmodel::Field* field(const classmodel::Type& t, const std::string& name) {
        for (const classmodel::Field& f : t.fields) {
            if (f.name == name) {
                return &f;
            }
        }
        return nullptr;
    }
    static const classmodel::Method* method(const classmodel::Type& t, const std::string& name) {
        for (const classmodel::Method& m : t.methods) {
            if (m.name == name) {
                return &m;
            }
        }
        return nullptr;
    }
    static std::map<std::string, classmodel::Relation> byMember(const classmodel::Model& model, const std::string& id) {
        std::map<std::string, classmodel::Relation> out;
        for (const classmodel::Relation& r : model.relations(id)) {
            out[r.viaMember] = r;
        }
        return out;
    }

    fs::path dir_;
    fs::path framework_;   // outside the roots
    ProjectIndex index_;
    std::vector<std::string> files_;
};

void expectRelation(const std::map<std::string, classmodel::Relation>& relations, const std::string& member,
                    RelationKind kind, Multiplicity multiplicity, Certainty certainty, const std::string& toId,
                    const std::string& badge = std::string()) {
    auto it = relations.find(member);
    ASSERT_NE(it, relations.end()) << member << " has no relation";
    EXPECT_EQ(it->second.kind, kind) << member;
    EXPECT_EQ(it->second.multiplicity, multiplicity) << member;
    EXPECT_EQ(it->second.certainty, certainty) << member;
    EXPECT_EQ(it->second.toId, toId) << member;
    EXPECT_EQ(it->second.badge, badge) << member;
}

} // namespace

TEST_F(ClassProviderTest, EveryRowOfTheRuleTableFromRealMembers) {
    index_.indexFiles(files_, {}, 2);
    CppClassProvider provider(index_);
    classmodel::Model model;
    model.update(provider, files_);

    const classmodel::Type& canvas = type(model, "geo::Canvas");
    const std::string shape = type(model, "geo::Shape").id;
    const std::string circle = type(model, "geo::Circle").id;
    ASSERT_FALSE(shape.empty());
    const auto relations = byMember(model, canvas.id);

    expectRelation(relations, "byValue_", RelationKind::Composes, Multiplicity::One, Certainty::Declared, circle);
    expectRelation(relations, "maybe_", RelationKind::Composes, Multiplicity::Optional, Certainty::Declared, circle);
    expectRelation(relations, "owned_", RelationKind::Composes, Multiplicity::One, Certainty::Declared, shape);
    expectRelation(relations, "shared_", RelationKind::Shares, Multiplicity::One, Certainty::Declared, shape);
    expectRelation(relations, "weak_", RelationKind::Weak, Multiplicity::One, Certainty::Declared, shape);
    expectRelation(relations, "gslOwned_", RelationKind::Composes, Multiplicity::Optional, Certainty::Declared, shape);
    expectRelation(relations, "deleted_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, shape,
                   "owns (raw)?");
    expectRelation(relations, "raw_", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Inferred, shape);
    expectRelation(relations, "ref_", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred, shape);
    expectRelation(relations, "constRef_", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred, shape);
    expectRelation(relations, "span_", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred, shape);
    expectRelation(relations, "wrapped_", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred, shape);
    expectRelation(relations, "vector_", RelationKind::Composes, Multiplicity::Many, Certainty::Declared, shape);
    expectRelation(relations, "list_", RelationKind::Composes, Multiplicity::Many, Certainty::Declared, circle);
    expectRelation(relations, "deque_", RelationKind::RefersTo, Multiplicity::Many, Certainty::Inferred, shape);
    expectRelation(relations, "array_", RelationKind::Composes, Multiplicity::Many, Certainty::Declared, circle);
    expectRelation(relations, "set_", RelationKind::RefersTo, Multiplicity::Many, Certainty::Inferred, shape);
    expectRelation(relations, "map_", RelationKind::Composes, Multiplicity::Keyed, Certainty::Declared, shape);
    expectRelation(relations, "unorderedMap_", RelationKind::RefersTo, Multiplicity::Keyed, Certainty::Inferred, shape);
    expectRelation(relations, "unorderedSet_", RelationKind::RefersTo, Multiplicity::Many, Certainty::Inferred, shape);
    expectRelation(relations, "multiset_", RelationKind::RefersTo, Multiplicity::Many, Certainty::Inferred, shape);
    expectRelation(relations, "unorderedMultiset_", RelationKind::RefersTo, Multiplicity::Many, Certainty::Inferred, shape);
    expectRelation(relations, "forwardList_", RelationKind::Composes, Multiplicity::Many, Certainty::Declared, circle);
    expectRelation(relations, "flatSet_", RelationKind::RefersTo, Multiplicity::Many, Certainty::Inferred, shape);
    expectRelation(relations, "multimap_", RelationKind::Composes, Multiplicity::Keyed, Certainty::Declared, shape);
    expectRelation(relations, "unorderedMultimap_", RelationKind::RefersTo, Multiplicity::Keyed, Certainty::Inferred, shape);
    expectRelation(relations, "flatMap_", RelationKind::Composes, Multiplicity::Keyed, Certainty::Declared, circle);
    EXPECT_EQ(relations.at("vector_").container, "std::vector");
    EXPECT_EQ(relations.count("name_"), 0u) << "std::string leads to no class of ours";
    EXPECT_EQ(relations.count("instances_"), 0u) << "a static member makes no relation";

    const classmodel::Field* vector = field(canvas, "vector_");
    ASSERT_NE(vector, nullptr);
    EXPECT_EQ(vector->type.spelling, "std::vector<std::unique_ptr<Shape>>");
    EXPECT_EQ(vector->type.wrappers, (std::vector<std::string>{ "std::vector", "std::unique_ptr" }));
    EXPECT_EQ(vector->type.targetId, shape);
}

TEST_F(ClassProviderTest, ForwardDeclaredTargetsNestedClassesAndTemplates) {
    index_.indexFiles(files_, {}, 2);
    CppClassProvider provider(index_);
    classmodel::Model model;
    model.update(provider, files_);
    const classmodel::Type& canvas = type(model, "geo::Canvas");
    const auto relations = byMember(model, canvas.id);

    // Declared only ahead of use here, defined in another header: the same id as its definition.
    expectRelation(relations, "palette_", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Inferred,
                   type(model, "geo::Palette").id);
    // Never defined: still a relation, to a class the model doesn't hold.
    ASSERT_EQ(relations.count("nowhere_"), 1u);
    EXPECT_EQ(model.find(relations.at("nowhere_").toId), nullptr);

    const classmodel::Type& cell = type(model, "geo::Canvas::Cell");
    expectRelation(relations, "cells_", RelationKind::Composes, Multiplicity::Many, Certainty::Declared, cell.id);
    expectRelation(byMember(model, cell.id), "shape", RelationKind::RefersTo, Multiplicity::Optional,
                   Certainty::Inferred, type(model, "geo::Shape").id);

    const classmodel::Type& holder = type(model, "geo::Holder");
    EXPECT_EQ(holder.templateParams, (std::vector<std::string>{ "T" }));
    const auto held = byMember(model, holder.id);
    EXPECT_EQ(held.count("value_"), 0u) << "typed by a template parameter: no target";
    EXPECT_EQ(held.count("values_"), 0u);
    EXPECT_EQ(held.count("shape_"), 1u);
    ASSERT_NE(field(holder, "value_"), nullptr);
    EXPECT_EQ(field(holder, "value_")->type.kind, classmodel::TypeRef::Kind::TemplateParameter);
    // A member template knows its own parameters (CL-3d); an ordinary method of a class template has none.
    const classmodel::Method* visit = nullptr;
    const classmodel::Method* get = nullptr;
    for (const classmodel::Method& m : holder.methods) {
        visit = m.name == "visit" ? &m : visit;
        get = m.name == "get" ? &m : get;
    }
    ASSERT_NE(visit, nullptr);
    ASSERT_NE(get, nullptr);
    EXPECT_EQ(visit->templateParams, (std::vector<std::string>{ "U" }));
    EXPECT_TRUE(get->templateParams.empty());
    EXPECT_TRUE(get->definition.has_value()) << "a body in a class template is a definition";
    EXPECT_TRUE(visit->definition.has_value());
    EXPECT_NE(get->returns.spelling.find('T'), std::string::npos) << get->returns.spelling;

    const classmodel::Type& circle = type(model, "geo::Circle");
    EXPECT_EQ(circle.baseIds, (std::vector<std::string>{ type(model, "geo::Shape").id }));
    EXPECT_EQ(relations.count("byValue_"), 1u);
}

TEST_F(ClassProviderTest, MembersCarryTheirFlagsOriginsInitializersAndDefinitions) {
    index_.indexFiles(files_, {}, 2);
    CppClassProvider provider(index_);
    classmodel::Model model;
    model.update(provider, files_);
    const classmodel::Type& canvas = type(model, "geo::Canvas");

    ASSERT_NE(field(canvas, "zoom_"), nullptr);
    EXPECT_EQ(field(canvas, "zoom_")->origin, classmodel::Origin::Macro);
    ASSERT_NE(field(canvas, "debugFlags_"), nullptr);
    EXPECT_EQ(field(canvas, "debugFlags_")->origin, classmodel::Origin::Conditional);
    EXPECT_EQ(field(canvas, "raw_")->origin, classmodel::Origin::Source) << "the #pragma once file has no guard to count";
    EXPECT_EQ(field(canvas, "name_")->initializer, std::optional<std::string>("= \"canvas\""));
    EXPECT_EQ(field(canvas, "raw_")->initializer, std::optional<std::string>("= nullptr"));
    EXPECT_FALSE(field(canvas, "ref_")->initializer.has_value());
    EXPECT_TRUE(field(canvas, "instances_")->isStatic);
    EXPECT_EQ(field(canvas, "byValue_")->access, classmodel::Access::Private);
    EXPECT_EQ(field(canvas, "debugFlags_")->access, classmodel::Access::Public);
    EXPECT_EQ(canvas.fields.front().name, "zoom_") << "declaration order";

    const classmodel::Method* draw = method(canvas, "draw");
    ASSERT_NE(draw, nullptr);
    EXPECT_TRUE(draw->isConst);
    ASSERT_TRUE(draw->definition.has_value());
    EXPECT_NE(draw->definition->file.find("canvas.cpp"), std::string::npos);
    EXPECT_NE(draw->decl.file.find("shapes.h"), std::string::npos);

    const classmodel::Type& shape = type(model, "geo::Shape");
    const classmodel::Method* pure = method(shape, "area");
    ASSERT_NE(pure, nullptr);
    EXPECT_TRUE(pure->isVirtual);
    EXPECT_TRUE(pure->isPure);
    const classmodel::Method* destructor = method(shape, "~Shape");
    ASSERT_NE(destructor, nullptr);
    EXPECT_TRUE(destructor->definition.has_value()) << "= default defines it";
    const classmodel::Type& circle = type(model, "geo::Circle");
    const classmodel::Method* area = method(circle, "area");
    ASSERT_NE(area, nullptr);
    EXPECT_TRUE(area->isOverride);
    EXPECT_FALSE(area->isPure);
    const classmodel::Method* count = method(circle, "count");
    ASSERT_NE(count, nullptr);
    EXPECT_TRUE(count->isStatic);
    EXPECT_FALSE(count->definition.has_value()) << "declared, never defined";
    EXPECT_EQ(field(circle, "r_")->initializer, std::optional<std::string>("= 1.0"));
}

TEST_F(ClassProviderTest, NewuiComponentsTheClassCreatesAsOwnerAreComposedAndDelegatesAreEvents) {
    index_.indexFiles(files_, {}, 2);
    CppClassProvider provider(index_);
    classmodel::Model model;
    model.update(provider, files_);
    const classmodel::Type& form = type(model, "Form");
    const auto relations = byMember(model, form.id);
    EXPECT_TRUE(model.findByName("newui::").empty()) << "the framework is not in the model";
    const std::string button = "c:@N@newui@S@Button";   // a framework class: a target the model doesn't hold

    expectRelation(relations, "ok_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, button);
    expectRelation(relations, "cancel_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, button);
    expectRelation(relations, "extra_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, button);
    expectRelation(relations, "borrowed_", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Unknown, button,
                   "ownership unknown");
    EXPECT_EQ(relations.count("onClose"), 0u);
    ASSERT_NE(field(form, "onClose"), nullptr);
    EXPECT_EQ(model.classify(*field(form, "onClose")).role, classmodel::Classification::Role::Event);
    EXPECT_EQ(form.outsideBases, (std::vector<std::string>{ "newui::View", "newui::Component" }));
    EXPECT_EQ(field(form, "ok_")->type.arguments.at(0).bases,
              (std::vector<std::string>{ "newui::Control", "newui::View", "newui::Component" }));

    // Project classes that are components through a framework base, directly or through another project class.
    const classmodel::Type& window = type(model, "MainWindow");
    const auto held = byMember(model, window.id);
    expectRelation(held, "form_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, form.id);
    expectRelation(held, "sub_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred,
                   type(model, "SubForm").id);
    expectRelation(held, "shown_", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Unknown, form.id,
                   "ownership unknown");
    EXPECT_EQ(byMember(model, type(model, "geo::Canvas").id).count("name_"), 0u)
        << "other classes outside the project still lead to no relation";

    // A framework class the header only forward-declares: its chain comes from the .cpp that includes it.
    const auto toolbar = byMember(model, type(model, "Toolbar").id);
    expectRelation(toolbar, "run_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, button);
    expectRelation(toolbar, "borrowed_", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Unknown, button,
                   "ownership unknown");
}

TEST_F(ClassProviderTest, AnEditedBufferUpdatesOnlyItsClass) {
    index_.indexFiles(files_, {}, 2);
    std::map<std::string, std::string> buffers;
    CppClassProvider provider(index_, [&buffers](const std::string& file, std::string& text) {
        auto it = buffers.find(ProjectIndex::normalizePath(file));
        if (it == buffers.end()) {
            return false;
        }
        text = it->second;
        return true;
    });
    classmodel::Model model;
    model.update(provider, files_);
    const std::string palette = type(model, "geo::Palette").id;
    std::vector<std::vector<std::string>> fired;
    model.onChanged.connect([&fired](const std::vector<std::string>& ids) { fired.push_back(ids); });

    buffers[path("palette.h")] = kPaletteEdited;   // typed, not saved
    model.update(provider, { path("palette.h") });
    ASSERT_EQ(fired.size(), 1u);
    EXPECT_EQ(fired[0], (std::vector<std::string>{ palette }));
    const classmodel::Type& edited = type(model, "geo::Palette");
    ASSERT_EQ(edited.fields.size(), 2u);
    expectRelation(byMember(model, palette), "favourite_", RelationKind::RefersTo, Multiplicity::Optional,
                   Certainty::Inferred, type(model, "geo::Shape").id);

    buffers.clear();   // the edit undone: back to the file
    model.update(provider, { path("palette.h") });
    ASSERT_EQ(fired.size(), 2u);
    EXPECT_EQ(type(model, "geo::Palette").fields.size(), 1u);
}

TEST_F(ClassProviderTest, TheCacheKeepsEverythingTheModelReads) {
    index_.indexFiles(files_, {}, 2);
    const std::string cache = (dir_ / "index.cache").string();
    ASSERT_TRUE(index_.save(cache));
    ProjectIndex reloaded;
    ASSERT_TRUE(reloaded.load(cache));
    configure(reloaded);   // the same flags, so every file is fresh and nothing is parsed again

    CppClassProvider a(index_);
    CppClassProvider b(reloaded);
    classmodel::Model parsed;
    classmodel::Model cached;
    parsed.update(a, files_);
    const IndexProgress again = reloaded.indexFiles(files_, {}, 1);
    EXPECT_EQ(again.parsed, 0u) << "the cache was used";
    cached.update(b, files_);
    ASSERT_EQ(parsed.size(), cached.size());
    for (const classmodel::Type* t : parsed.findByName("")) {
        const classmodel::Type* other = cached.find(t->id);
        ASSERT_NE(other, nullptr) << t->qualifiedName;
        EXPECT_TRUE(*t == *other) << t->qualifiedName;
    }
}

// A class gaining or losing newui::Component as a base changes what fields of its type in other files are, without
// those files being parsed again: the rules read bases from the class's own record.
TEST_F(ClassProviderTest, ABaseChangeInOneHeaderReclassifiesFieldsElsewhere) {
    const char* plain = "#pragma once\n#include <newui/newui.h>\nclass Panel {};\n";
    const char* component = "#pragma once\n#include <newui/newui.h>\nclass Panel : public newui::View {};\n";
    write("panel.h", plain);
    write("window.h", "#pragma once\nclass Panel;\nclass Window {\n    Panel* panel_ = nullptr;\n};\n");
    const std::vector<std::string> files{ path("panel.h"), path("window.h") };
    index_.indexFiles(files, {}, 2);
    std::map<std::string, std::string> buffers;
    CppClassProvider provider(index_, [&buffers](const std::string& file, std::string& text) {
        auto it = buffers.find(ProjectIndex::normalizePath(file));
        if (it == buffers.end()) {
            return false;
        }
        text = it->second;
        return true;
    });
    classmodel::Model model;
    model.update(provider, files);
    const std::string window = type(model, "Window").id;
    const std::string panel = type(model, "Panel").id;
    expectRelation(byMember(model, window), "panel_", RelationKind::RefersTo, Multiplicity::Optional,
                   Certainty::Inferred, panel);

    std::vector<std::vector<std::string>> fired;
    model.onChanged.connect([&fired](const std::vector<std::string>& ids) { fired.push_back(ids); });

    buffers[path("panel.h")] = component;
    model.update(provider, { path("panel.h") });   // only panel.h is parsed again
    ASSERT_EQ(fired.size(), 1u);
    EXPECT_EQ(fired[0], (std::vector<std::string>{ panel, window }));
    expectRelation(byMember(model, window), "panel_", RelationKind::RefersTo, Multiplicity::Optional,
                   Certainty::Unknown, panel, "ownership unknown");

    buffers[path("panel.h")] = plain;   // and back
    model.update(provider, { path("panel.h") });
    ASSERT_EQ(fired.size(), 2u);
    EXPECT_EQ(fired[1], (std::vector<std::string>{ panel, window }));
    expectRelation(byMember(model, window), "panel_", RelationKind::RefersTo, Multiplicity::Optional,
                   Certainty::Inferred, panel);
}

// The IDE's real layout: the framework sits inside the open folder (3rdparty/newui) but isn't indexed; the explorer
// leaves such folders out of the project by name, so the framework's classes are still outside ones.
TEST_F(ClassProviderTest, AFrameworkInsideTheFolderButLeftOutIsOutside) {
    const fs::path vendored = dir_ / "3rdparty";
    fs::create_directories(vendored);
    fs::copy(framework_ / "newui", vendored / "newui", fs::copy_options::recursive);
    ProjectIndex index;
    index.setRoots({ dir_.string() }, [](const std::string& name) { return name == "3rdparty"; });
    const std::string include = "-I" + vendored.string();
    index.setFlagsProvider([include](const std::string&) {
        std::vector<std::string> args = defaultCompileArgs();
        args.push_back(include);
        return args;
    });
    const std::vector<std::string> files{ path("form.h"), path("toolbar.h"), path("toolbar.cpp") };
    index.indexFiles(files, {}, 2);
    CppClassProvider provider(index);
    classmodel::Model model;
    model.update(provider, files);
    const std::string button = "c:@N@newui@S@Button";
    const auto relations = byMember(model, type(model, "Form").id);
    expectRelation(relations, "ok_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, button);
    expectRelation(relations, "borrowed_", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Unknown, button,
                   "ownership unknown");
    const auto toolbar = byMember(model, type(model, "Toolbar").id);
    expectRelation(toolbar, "run_", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, button);

    // Without leaving it out, the framework would count as the project: classes with no record, no component.
    ProjectIndex whole;
    whole.setRoots({ dir_.string() });
    whole.setFlagsProvider([include](const std::string&) {
        std::vector<std::string> args = defaultCompileArgs();
        args.push_back(include);
        return args;
    });
    whole.indexFiles(files, {}, 2);
    CppClassProvider wholeProvider(whole);
    classmodel::Model wholeModel;
    wholeModel.update(wholeProvider, files);
    const auto plain = byMember(wholeModel, type(wholeModel, "Form").id);
    ASSERT_EQ(plain.count("ok_"), 1u);
    EXPECT_EQ(plain.at("ok_").kind, RelationKind::RefersTo) << "what the IDE showed before the explorer left 3rdparty out";
}
