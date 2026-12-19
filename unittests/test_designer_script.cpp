// Claude's Designer tools (C-6): DesignerView's script* functions, through the user's own undoable steps.

#include "../extension/NativeEditControls/DesignerEditor.h"
#include "../extension/NativeEditControls/PropertyEditor.h"
#include "../extension/NativeEditControls/ViewDesignerController.h"
#include "../extension/NativeEditControls/Workspace.h"
#include "designer_test_support.h"

#include <newui/controls.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/rootviewproxy.h>
#include <newui/undostack.h>

#include <json5/json5.hpp>
#include <json5/json5_input.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <string>

using namespace CodeToolsVsix;

namespace
{
    struct ScriptFixture
    {
        ScriptFixture() : root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"), testDesigner{root}, editor(testDesigner.view())
        {
            PropertyEditorRegistry::instance().registerBuiltinEditors();
            root.setBounds(newui::Rect(0, 0, 1400, 700));
        }

        newui::RootViewProxy& surface() { return *editor.workspace()->rootViewProxy(); }
        newui::UndoStack& undo() { return editor.undoStack(); }

        // scriptEdit on JSON5 operations text.
        DesignerView::ScriptEditResult edit(const std::string& operations, const std::string& description = "test")
        {
            json5::document doc;
            EXPECT_EQ(json5::from_string(operations, doc), json5::error::none) << operations;
            DesignerView::ScriptEditResult result = editor.scriptEdit(doc, description);
            return result;
        }

        template<typename T>
        T* named(const std::string& address)
        {
            std::string error;
            return dynamic_cast<T*>(editor.scriptComponent(address, error));
        }

        newui::RootView root;
        TestDesigner testDesigner;
        DesignerView& editor;
    };

    constexpr const char* kOkCancel = R"([
        { op: "add", class: "Button", name: "okButton", properties: { text: "OK",
          layoutParams: { anchors: ["Right", "Bottom"], rightMargin: 96, bottomMargin: 12, width: 80, height: 24 } } },
        { op: "add", class: "Button", name: "cancelButton", properties: { text: "Cancel",
          layoutParams: { anchors: ["Right", "Bottom"], rightMargin: 8, bottomMargin: 12, width: 80, height: 24 } } }
    ])";
}

// The exit test's batch: two buttons at the bottom right, one undo step that undo and redo take as a whole.
TEST(DesignerScript, AddingOkAndCancelIsOneUndoStep)
{
    ScriptFixture f;
    const std::size_t depth = f.undo().depth();
    const DesignerView::ScriptEditResult result = f.edit(kOkCancel, "add OK and Cancel");
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.added, (std::vector<std::string>{ "okButton", "cancelButton" }));
    EXPECT_EQ(f.undo().depth(), depth + 1);
    EXPECT_EQ(f.undo().undoDescription(), "Claude: add OK and Cancel");

    auto* ok = f.named<newui::Button>("okButton");
    ASSERT_NE(ok, nullptr);
    EXPECT_EQ(ok->parent(), &f.surface());
    EXPECT_EQ(ok->text(), "OK");
    auto* params = dynamic_cast<newui::AnchorLayoutParams*>(ok->layoutParams());
    ASSERT_NE(params, nullptr);
    EXPECT_EQ(params->anchors(), newui::Anchor::Right | newui::Anchor::Bottom);
    EXPECT_FLOAT_EQ(params->rightMargin(), 96.0f);
    // The given layoutParams replace the new-control defaults: no stray margins, the size asked for.
    EXPECT_FLOAT_EQ(params->leftMargin(), 0.0f);
    EXPECT_FLOAT_EQ(params->topMargin(), 0.0f);
    EXPECT_FLOAT_EQ(ok->bounds().width(), 80.0f);
    EXPECT_FLOAT_EQ(ok->bounds().height(), 24.0f);
    EXPECT_FLOAT_EQ(ok->desiredSize().width, 80.0f);
    EXPECT_NE(result.before, result.after);
    EXPECT_NE(result.after.find("cancelButton"), std::string::npos);

    f.undo().undo();
    EXPECT_EQ(f.named<newui::Button>("okButton"), nullptr);
    EXPECT_EQ(f.named<newui::Button>("cancelButton"), nullptr);
    EXPECT_EQ(f.editor.documentText(), result.before);
    f.undo().redo();
    EXPECT_EQ(f.named<newui::Button>("okButton"), ok) << "redo puts the same objects back";
    EXPECT_NE(f.named<newui::Button>("cancelButton"), nullptr);
}

// One bad operation and none is kept: the answer names it and why.
TEST(DesignerScript, AFailingBatchLeavesTheDocumentUnchanged)
{
    ScriptFixture f;
    const std::string before = f.editor.documentText();
    const std::size_t depth = f.undo().depth();
    const DesignerView::ScriptEditResult result = f.edit(R"([
        { op: "add", class: "Button", name: "okButton" },
        { op: "set", component: "okButton", properties: { textAlignment: "Middle" } }
    ])");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("operation 2 (set)"), std::string::npos) << result.error;
    EXPECT_NE(result.error.find("textAlignment"), std::string::npos) << result.error;
    EXPECT_NE(result.error.find("Center"), std::string::npos) << "the allowed names: " << result.error;
    EXPECT_EQ(f.named<newui::Button>("okButton"), nullptr);
    EXPECT_EQ(f.undo().depth(), depth);
    EXPECT_EQ(f.editor.documentText(), before);
}

TEST(DesignerScript, ValuesAreCheckedAgainstThePropertysType)
{
    ScriptFixture f;
    ASSERT_TRUE(f.edit(R"([{ op: "add", class: "Button", name: "b" }])").ok);
    auto expectError = [&f](const std::string& ops, const std::string& part) {
        const DesignerView::ScriptEditResult result = f.edit(ops);
        EXPECT_FALSE(result.ok) << ops;
        EXPECT_NE(result.error.find(part), std::string::npos) << result.error;
    };
    expectError(R"([{ op: "set", component: "b", properties: { text: 5 } }])", "text needs a string");
    expectError(R"([{ op: "set", component: "b", properties: { visible: "yes" } }])", "visible needs true or false");
    expectError(R"([{ op: "set", component: "b", properties: { colour: "red" } }])", "Button has no property \"colour\"");
    expectError(R"([{ op: "set", component: "b", properties: { layoutParams: { anchors: ["Up"] } } }])", "\"Up\" is not one of");
    expectError(R"([{ op: "set", component: "b", properties: { layoutParams: { anchor: ["Left"] } } }])", "has no property \"anchor\"");
    expectError(R"([{ op: "add", class: "Spaceship" }])", "not in the Toolbox");
    expectError(R"([{ op: "fly" }])", "not one of add, set");
    expectError(R"([{ op: "set", component: "b", properties: { name: "2b" } }])", "isn't a valid C++ name");
}

// A property set is undone back to what it held.
TEST(DesignerScript, SetIsUndoneToTheOldValue)
{
    ScriptFixture f;
    ASSERT_TRUE(f.edit(R"([{ op: "add", class: "Button", name: "b", properties: { text: "One" } }])").ok);
    auto* button = f.named<newui::Button>("b");
    ASSERT_TRUE(f.edit(R"([{ op: "set", component: "b", properties: { text: "Two", name: "renamed" } }])").ok);
    EXPECT_EQ(button->text(), "Two");
    EXPECT_EQ(button->name(), "renamed");
    f.undo().undo();
    EXPECT_EQ(button->text(), "One");
    EXPECT_EQ(button->name(), "b");
}

TEST(DesignerScript, MoveBoundsArrangeSelectAndDelete)
{
    ScriptFixture f;
    ASSERT_TRUE(f.edit(R"([
        { op: "add", class: "SubView", name: "panel", properties: { layout: { type: "AnchorLayout" } } },
        { op: "add", class: "Button", name: "a" },
        { op: "add", class: "Button", name: "c" }
    ])").ok);
    auto* panel = f.named<newui::SubView>("panel");
    auto* a = f.named<newui::Button>("a");
    auto* c = f.named<newui::Button>("c");

    ASSERT_TRUE(f.edit(R"([{ op: "move", component: "a", parent: "panel" }])").ok);
    EXPECT_EQ(a->parent(), panel);
    f.undo().undo();
    EXPECT_EQ(a->parent(), &f.surface());

    ASSERT_TRUE(f.edit(R"([{ op: "move", component: "c", index: 0 }])").ok);
    EXPECT_EQ(f.surface().childViews().front(), c);

    const DesignerView::ScriptEditResult bounds = f.edit(R"([{ op: "bounds", component: "a", x: 200, y: 40, width: 90 }])");
    ASSERT_TRUE(bounds.ok) << bounds.error;
    EXPECT_FLOAT_EQ(a->bounds().left(), 200.0f);
    EXPECT_FLOAT_EQ(a->bounds().width(), 90.0f);

    const DesignerView::ScriptEditResult aligned = f.edit(R"([{ op: "arrange", components: ["c", "a"], kind: "align", option: "left" }])");
    ASSERT_TRUE(aligned.ok) << aligned.error;
    EXPECT_FLOAT_EQ(c->bounds().left(), a->bounds().left()) << "aligned to the last named";
    EXPECT_FALSE(f.edit(R"([{ op: "arrange", components: ["c", "a"], kind: "align", option: "sideways" }])").ok);

    ASSERT_TRUE(f.edit(R"([{ op: "select", components: ["a", "c"] }])").ok);
    EXPECT_EQ(f.editor.viewDesignerController().selected().size(), 2u);

    ASSERT_TRUE(f.edit(R"([{ op: "delete", components: ["c"] }])").ok);
    EXPECT_EQ(f.named<newui::Button>("c"), nullptr);
    f.undo().undo();
    EXPECT_EQ(f.named<newui::Button>("c"), c);
}

// A tray component is added from the Toolbox like the user's, and a component-valued property refers to it.
TEST(DesignerScript, TrayComponentsAndComponentReferences)
{
    ScriptFixture f;
    const DesignerView::ScriptEditResult result = f.edit(R"([
        { op: "add", class: "StringListModel", name: "items" },
        { op: "add", class: "ListView", name: "list" },
        { op: "add", class: "ListController", name: "listCtl", properties: { model: "@items" } }
    ])");
    ASSERT_TRUE(result.ok) << result.error;
    auto* controller = f.named<newui::ListController>("listCtl");
    ASSERT_NE(controller, nullptr);
    EXPECT_EQ(controller->owner(), &f.surface());
    EXPECT_EQ(controller->model(), f.named<newui::Component>("items"));
    f.undo().undo();
    EXPECT_EQ(f.named<newui::Component>("listCtl"), nullptr);
}

// A name used twice is ambiguous; a path from the top picks one.
TEST(DesignerScript, AnAmbiguousNameIsAddressedByItsPath)
{
    ScriptFixture f;
    ASSERT_TRUE(f.edit(R"([
        { op: "add", class: "SubView", name: "left", properties: { layout: { type: "AnchorLayout" } } },
        { op: "add", class: "SubView", name: "right", properties: { layout: { type: "AnchorLayout" } } },
        { op: "add", class: "Label", parent: "left", name: "caption" },
        { op: "add", class: "Label", parent: "right", name: "caption2" }
    ])").ok);
    f.named<newui::Label>("caption2")->setName("caption");   // as a hand-written file can have it

    std::string error;
    EXPECT_EQ(f.editor.scriptComponent("caption", error), nullptr);
    EXPECT_NE(error.find("left/caption, right/caption"), std::string::npos) << error;
    auto* right = f.named<newui::Label>("right/caption");
    ASSERT_NE(right, nullptr);
    EXPECT_EQ(right->parent(), f.named<newui::SubView>("right"));
    EXPECT_EQ(f.editor.scriptAddress(*right), "right/caption");
    EXPECT_EQ(f.named<newui::SubView>("root"), &f.surface());
    EXPECT_EQ(f.named<newui::Label>("left/#0"), f.named<newui::Label>("left/caption"));
}

TEST(DesignerScript, StateListsTheTreeAndClassesDescribeAClass)
{
    ScriptFixture f;
    ASSERT_TRUE(f.edit(kOkCancel).ok);
    ASSERT_TRUE(f.edit(R"([{ op: "select", components: ["okButton"] }])").ok);
    std::string json;
    std::string error;
    ASSERT_TRUE(f.editor.scriptState({}, json, error)) << error;
    json5::document state;
    ASSERT_EQ(json5::from_string(json, state), json5::error::none) << json;
    EXPECT_NE(json.find(R"({"name":"okButton","class":"Button","parent":"root")"), std::string::npos) << json;
    EXPECT_NE(json.find(R"("text":"OK")"), std::string::npos) << json;
    EXPECT_NE(json.find(R"("selection":["okButton"])"), std::string::npos) << json;

    DesignerView::ScriptOptions one;
    one.component = "cancelButton";
    ASSERT_TRUE(f.editor.scriptState(one, json, error)) << error;
    EXPECT_EQ(json.find("okButton\",\"class"), std::string::npos) << "only that subtree: " << json;

    DesignerView::ScriptOptions tight;
    tight.maxChars = 10;
    ASSERT_TRUE(f.editor.scriptState(tight, json, error)) << error;
    EXPECT_NE(json.find("\"cut\""), std::string::npos) << json;

    ASSERT_TRUE(f.editor.scriptClasses("", json, error)) << error;
    EXPECT_NE(json.find(R"("class":"Button")"), std::string::npos) << json;
    EXPECT_NE(json.find("AnchorLayoutParams"), std::string::npos);
    ASSERT_TRUE(f.editor.scriptClasses("AnchorLayoutParams", json, error)) << error;
    EXPECT_NE(json.find(R"("name":"anchors")"), std::string::npos) << json;
    EXPECT_NE(json.find(R"("Bottom")"), std::string::npos) << json;
    ASSERT_TRUE(f.editor.scriptClasses("Button", json, error)) << error;
    EXPECT_NE(json.find(R"("onClick")"), std::string::npos) << json;
    EXPECT_FALSE(f.editor.scriptClasses("Nope", json, error));
}

// The Designer as a text document: what the IDE's turn tracking and "Undo this turn" use.
TEST(DesignerScript, DocumentTextRoundTripsThroughOneUndoStep)
{
    // A heap root, as a document tab has: the host goes first, then the root (with the designer).
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 1200, 700), "hostRoot");
    auto owned = std::make_unique<DesignerEditor>(root);
    DesignerEditor& host = *owned;
    DesignerView& designer = *host.designer();
    json5::document ops;
    ASSERT_EQ(json5::from_string(kOkCancel, ops), json5::error::none);
    std::wstring empty;
    ASSERT_TRUE(host.documentText(empty));
    ASSERT_TRUE(designer.scriptEdit(ops, "add").ok);
    std::wstring withButtons;
    ASSERT_TRUE(host.documentText(withButtons));
    EXPECT_NE(withButtons, empty);

    const std::size_t depth = designer.undoStack().depth();
    ASSERT_TRUE(host.replaceDocumentText(0, withButtons.size(), empty));
    EXPECT_EQ(designer.undoStack().depth(), depth + 1);
    std::wstring now;
    host.documentText(now);
    EXPECT_EQ(now, empty);
    std::string error;
    EXPECT_EQ(designer.scriptComponent("okButton", error), nullptr);
    designer.undoStack().undo();
    host.documentText(now);
    EXPECT_EQ(now, withButtons);
    EXPECT_FALSE(host.replaceDocumentText(now.size() + 1, 0, L"x"));
    owned.reset();
    root->destroy();
    delete root;
}

TEST(DesignerScript, SelectionTextIsTheSelectedSubtree)
{
    ScriptFixture f;
    EXPECT_TRUE(f.editor.selectionText().empty());
    ASSERT_TRUE(f.edit(kOkCancel).ok);
    ASSERT_TRUE(f.edit(R"([{ op: "select", components: ["okButton"] }])").ok);
    const std::string text = f.editor.selectionText();
    EXPECT_NE(text.find("okButton"), std::string::npos) << text;
    EXPECT_EQ(text.find("cancelButton"), std::string::npos) << text;
}
