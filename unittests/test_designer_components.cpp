// The Designer's component tray: controllers and models the document's root owns (ownership plan phase 4b).

#include "../extension/NativeEditControls/ComponentTray.h"
#include "../extension/NativeEditControls/DesignerClipboard.h"
#include "../extension/NativeEditControls/DocumentOutline.h"
#include "../extension/NativeEditControls/PropertiesGrid.h"
#include "../extension/NativeEditControls/PropertiesModel.h"
#include "../extension/NativeEditControls/PropertyEditor.h"
#include "../extension/NativeEditControls/Toolbox.h"
#include "../extension/NativeEditControls/ToolboxRegistry.h"
#include "../extension/NativeEditControls/ViewDesignerController.h"
#include "../extension/NativeEditControls/Workspace.h"
#include "designer_test_support.h"

#include <newui/controllers.h>
#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/rootviewproxy.h>
#include <newui/reflection.h>
#include <newui/undostack.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <string>

using namespace CodeToolsVsix;

namespace
{
    struct TrayFixture
    {
        TrayFixture() : root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"), testDesigner{root}, editor(testDesigner.view())
        {
            PropertyEditorRegistry::instance().registerBuiltinEditors();
            root.setBounds(newui::Rect(0, 0, 1400, 700));
        }

        newui::RootViewProxy& surface() { return *editor.workspace()->rootViewProxy(); }
        ComponentTray& tray() { return *editor.workspace()->componentTray(); }
        newui::UndoStack& undo() { return editor.undoStack(); }

        // What a Toolbox double-click on a non-visual entry does.
        template<typename T>
        T* addFromToolbox()
        {
            auto* made = new T();
            Toolbox& toolbox = *editor.workspace()->toolboxPane();
            toolbox.onComponentEntryActivated(toolbox, made);
            return made;
        }

        newui::RootView root;
        TestDesigner testDesigner;
        DesignerView& editor;
    };

    // The drag payload of the Toolbox entry named name.
    std::wstring payloadFor(const std::string& name)
    {
        const auto& categories = ToolboxRegistry::categories();
        for (std::size_t c = 0; c < categories.size(); ++c) {
            for (std::size_t e = 0; e < categories[c].entries.size(); ++e) {
                if (categories[c].entries[e].displayName == name) {
                    return Toolbox::dragPayloadFor(c, e);
                }
            }
        }
        return std::wstring();
    }
}

// A controller from the Toolbox is owned by the document's root, named, shown in the tray and in Properties; undo
// takes it out again and redo puts the same one back.
TEST(DesignerComponents, AToolboxControllerLandsInTheTrayNamedAndSelected)
{
    TrayFixture f;
    auto* controller = f.addFromToolbox<newui::ListController>();

    EXPECT_EQ(controller->owner(), &f.surface());
    EXPECT_EQ(controller->name(), "listController1");
    ASSERT_EQ(f.tray().shown().size(), 1u);
    EXPECT_EQ(f.tray().shown()[0], controller);
    EXPECT_EQ(f.tray().selected(), controller);
    EXPECT_EQ(f.editor.workspace()->propertiesPane()->model().selected(), controller);

    f.undo().undo();
    EXPECT_EQ(controller->owner(), nullptr);
    EXPECT_TRUE(f.tray().shown().empty());
    EXPECT_EQ(f.editor.workspace()->propertiesPane()->model().selected(), f.editor.documentSettings())
        << "nothing selected: the document's own settings";

    f.undo().redo();
    EXPECT_EQ(controller->owner(), &f.surface());
    ASSERT_EQ(f.tray().shown().size(), 1u);
    EXPECT_EQ(f.tray().shown()[0], controller);
}

// Selecting a control on the canvas clears the tray's selection; selecting a chip clears the canvas's.
TEST(DesignerComponents, TheTrayAndTheCanvasShareOneSelection)
{
    TrayFixture f;
    auto* button = new newui::Button();
    f.surface().addChild(button);
    auto* model = f.addFromToolbox<newui::StringListModel>();
    ASSERT_EQ(f.tray().selected(), model);

    f.editor.viewDesignerController().selectExclusive(button);
    EXPECT_EQ(f.tray().selected(), nullptr);
    EXPECT_EQ(f.editor.workspace()->propertiesPane()->model().selected(), button);

    f.editor.selectComponent(model);
    EXPECT_TRUE(f.editor.viewDesignerController().selected().empty());
    EXPECT_EQ(f.editor.workspace()->propertiesPane()->model().selected(), model);
}

// A controller or model dropped on the canvas goes to the tray, not into the view tree.
TEST(DesignerComponents, AModelDroppedOnTheCanvasGoesToTheTray)
{
    TrayFixture f;
    const std::wstring payload = payloadFor("StringListModel");
    ASSERT_FALSE(payload.empty());
    const std::size_t views = f.surface().childViews().size();

    ASSERT_TRUE(f.editor.dropToolboxEntryAt(payload, newui::Point(300, 200)));

    EXPECT_EQ(f.surface().childViews().size(), views);
    ASSERT_EQ(f.tray().shown().size(), 1u);
    EXPECT_NE(dynamic_cast<newui::StringListModel*>(f.tray().shown()[0]), nullptr);
}

// Delete removes the selected tray component as one undoable step.
TEST(DesignerComponents, DeletingATrayComponentIsUndoable)
{
    TrayFixture f;
    auto* model = f.addFromToolbox<newui::StringListModel>();

    ASSERT_TRUE(f.editor.deleteSelection());
    EXPECT_EQ(model->owner(), nullptr);
    EXPECT_TRUE(f.tray().shown().empty());

    f.undo().undo();
    EXPECT_EQ(model->owner(), &f.surface());
    EXPECT_EQ(f.tray().selected(), model);
}

// A component a control still uses isn't deleted: the control would be left pointing at a freed object.
TEST(DesignerComponents, AComponentInUseIsNotDeleted)
{
    TrayFixture f;
    auto* list = new newui::ListView();
    list->setName("list1");
    f.surface().addChild(list);
    auto* model = f.addFromToolbox<newui::StringListModel>();
    list->setModel(model);
    ASSERT_EQ(model->owner(), &f.surface()) << "setModel() uses an owned model";

    EXPECT_FALSE(f.editor.deleteSelection());

    EXPECT_EQ(model->owner(), &f.surface());
    EXPECT_FALSE(f.editor.usesOf(model).empty());
    EXPECT_EQ(list->model(), model);
}

// New frees the old document's tray components.
TEST(DesignerComponents, NewEmptiesTheTray)
{
    TrayFixture f;
    f.addFromToolbox<newui::ListController>();
    f.addFromToolbox<newui::StringListModel>();
    ASSERT_EQ(f.tray().shown().size(), 2u);

    f.editor.workspace()->newButton()->onClick(*f.editor.workspace()->newButton());

    EXPECT_TRUE(f.tray().shown().empty());
    for (newui::Component* owned : f.surface().components()) {
        EXPECT_FALSE(ComponentTray::isTrayComponent(*owned));
    }
}

// Tray components, and a control's use of one, survive save and reload.
TEST(DesignerComponents, TrayComponentsAndTheirUsesSurviveSaveAndReload)
{
    TrayFixture f;
    auto* list = new newui::ListView();
    list->setName("list1");
    f.surface().addChild(list);
    auto* model = f.addFromToolbox<newui::StringListModel>();
    model->addItem("a");
    list->setModel(model);
    f.addFromToolbox<newui::TreeController>();

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "designer_tray_round_trip.newui";
    const std::wstring wpath = path.wstring();
    ASSERT_TRUE(f.editor.save(wpath.c_str(), wpath.size()));

    newui::RootView otherRoot(nullptr, newui::Rect(0, 0, 1400, 700), "designerRoot");
    TestDesigner other{otherRoot};
    ASSERT_TRUE(other.view().load(wpath.c_str(), wpath.size()));
    std::filesystem::remove(path);

    ComponentTray& tray = *other.view().workspace()->componentTray();
    ASSERT_EQ(tray.shown().size(), 2u);
    newui::RootViewProxy& loadedRoot = *other.view().workspace()->rootViewProxy();
    auto* loadedModel = dynamic_cast<newui::StringListModel*>(loadedRoot.findComponent("stringListModel1"));
    ASSERT_NE(loadedModel, nullptr);
    EXPECT_EQ(loadedModel->size(), 1u);
    EXPECT_NE(dynamic_cast<newui::TreeController*>(loadedRoot.findComponent("treeController1")), nullptr);
    ASSERT_EQ(loadedRoot.childViews().size(), 1u);
    auto* loadedList = dynamic_cast<newui::ListView*>(loadedRoot.childViews()[0]);
    ASSERT_NE(loadedList, nullptr);
    EXPECT_EQ(loadedList->model(), loadedModel);
}

namespace
{
    const newui::reflection::Property* propertyNamed(const newui::Component& owner, const std::string& name)
    {
        std::vector<const newui::reflection::Property*> properties;
        newui::reflection::classinfo(typeid(owner))->allProperties(properties);
        for (const newui::reflection::Property* property : properties) {
            if (property->name() == name) {
                return property;
            }
        }
        return nullptr;
    }

    std::vector<std::string> labelsOf(const PropertiesGrid::ComponentCandidates& candidates)
    {
        std::vector<std::string> labels;
        for (const auto& candidate : candidates) {
            labels.push_back(candidate.label);
        }
        return labels;
    }

    newui::ListView* addList(TrayFixture& f)
    {
        auto* list = new newui::ListView();
        list->setName("list1");
        f.surface().addChild(list);
        return list;
    }
}

// A control's controller row offers its own one first, then the tray's controllers of the right type only.
TEST(DesignerComponents, TheControllerPickerOffersTheOwnOneThenTheTraysOfItsType)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    f.addFromToolbox<newui::ListController>();
    f.addFromToolbox<newui::TreeController>();
    f.addFromToolbox<newui::StringListModel>();

    const auto candidates = f.editor.componentCandidatesFor(list, propertyNamed(*list, "controller"));

    EXPECT_EQ(labelsOf(candidates), (std::vector<std::string>{ "(own)", "listController1" }));
    EXPECT_EQ(candidates[0].component, &list->controller());
}

// Picking a tray controller makes the control use it (the tray keeps owning it); undo gives the control back the very
// controller it had, owned by it again.
TEST(DesignerComponents, PickingATrayControllerUsesItAndUndoRestoresTheOwnOne)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    newui::ListController* own = &list->controller();
    auto* shared = f.addFromToolbox<newui::ListController>();
    const auto* property = propertyNamed(*list, "controller");

    f.editor.changeComponent(list, property, shared);
    EXPECT_EQ(&list->controller(), shared);
    EXPECT_EQ(shared->owner(), &f.surface());
    EXPECT_EQ(own->owner(), nullptr) << "kept for undo, not freed";
    EXPECT_EQ(labelsOf(f.editor.componentCandidatesFor(list, property)),
        (std::vector<std::string>{ "listController1", "(new own ListController)" }));

    f.undo().undo();
    EXPECT_EQ(&list->controller(), own);
    EXPECT_EQ(own->owner(), list);
    EXPECT_EQ(shared->owner(), &f.surface());

    f.undo().redo();
    EXPECT_EQ(&list->controller(), shared);
}

// "New own" gives the control a fresh controller of its own; undo puts the tray one back.
TEST(DesignerComponents, PickingNewOwnGivesTheControlAFreshController)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    auto* shared = f.addFromToolbox<newui::ListController>();
    const auto* property = propertyNamed(*list, "controller");
    f.editor.changeComponent(list, property, shared);

    f.editor.changeComponent(list, property, nullptr);
    EXPECT_NE(&list->controller(), shared);
    EXPECT_EQ(list->controller().owner(), list);

    f.undo().undo();
    EXPECT_EQ(&list->controller(), shared);
}

// The model row works the same way: the control's own model (its controller's) is kept while a tray model is used.
TEST(DesignerComponents, PickingATrayModelKeepsTheOwnModelForUndo)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    auto* ownModel = new newui::StringListModel();
    list->setModel(ownModel);
    ASSERT_EQ(ownModel->owner(), &list->controller());
    auto* trayModel = f.addFromToolbox<newui::StringListModel>();
    const auto* property = propertyNamed(*list, "model");
    ASSERT_NE(property, nullptr);
    ASSERT_NE(property->settableComponentClass(), nullptr);

    f.editor.changeComponent(list, property, trayModel);
    EXPECT_EQ(list->model(), trayModel);
    EXPECT_EQ(trayModel->owner(), &f.surface());
    EXPECT_EQ(ownModel->owner(), nullptr);

    f.undo().undo();
    EXPECT_EQ(list->model(), ownModel);
    EXPECT_EQ(ownModel->owner(), &list->controller());
}

// Properties shows the picker as the first row under the controller group, reading "(own)" until a tray one is used.
TEST(DesignerComponents, PropertiesShowsTheComponentRowFirstInTheControllerGroup)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    auto* shared = f.addFromToolbox<newui::ListController>();
    f.editor.viewDesignerController().selectExclusive(list);
    PropertiesModel& model = f.editor.workspace()->propertiesPane()->model();

    std::optional<std::size_t> groupIndex;
    for (std::size_t i = 0; i < model.childCount({}); ++i) {
        PropertiesModel::Node node = model.nodeAt({ i });
        if (node.property != nullptr && node.property->name() == "controller") {
            groupIndex = i;
        }
    }
    ASSERT_TRUE(groupIndex.has_value());
    PropertiesModel::Node picker = model.nodeAt({ *groupIndex, 0 });
    ASSERT_EQ(picker.kind, PropertiesModel::Kind::ComponentPicker);
    EXPECT_EQ(PropertiesModel::componentPickerLabel(picker), "(own)");

    f.editor.changeComponent(list, picker.property, shared);
    EXPECT_EQ(PropertiesModel::componentPickerLabel(model.nodeAt({ *groupIndex, 0 })), "listController1");
}

// A control using a tray controller saves it as a reference and reloads sharing the tray's one.
TEST(DesignerComponents, AControlUsingATrayControllerReloadsSharingIt)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    auto* shared = f.addFromToolbox<newui::ListController>();
    f.editor.changeComponent(list, propertyNamed(*list, "controller"), shared);

    const std::string text = f.editor.documentText();
    EXPECT_NE(text.find("controller: \"@listController1\""), std::string::npos) << text;

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "designer_tray_controller.newui";
    const std::wstring wpath = path.wstring();
    ASSERT_TRUE(f.editor.save(wpath.c_str(), wpath.size()));
    newui::RootView otherRoot(nullptr, newui::Rect(0, 0, 1400, 700), "designerRoot");
    TestDesigner other{otherRoot};
    ASSERT_TRUE(other.view().load(wpath.c_str(), wpath.size()));
    std::filesystem::remove(path);

    newui::RootViewProxy& loadedRoot = *other.view().workspace()->rootViewProxy();
    auto* loadedShared = dynamic_cast<newui::ListController*>(loadedRoot.findComponent("listController1"));
    ASSERT_NE(loadedShared, nullptr);
    auto* loadedList = dynamic_cast<newui::ListView*>(loadedRoot.childViews()[0]);
    ASSERT_NE(loadedList, nullptr);
    EXPECT_EQ(&loadedList->controller(), loadedShared);
    EXPECT_EQ(loadedShared->owner(), &loadedRoot);
}

// With nothing selected Properties shows the document's settings; its title is the mock frame's and is saved.
TEST(DesignerComponents, WithNothingSelectedPropertiesEditsTheDocumentTitle)
{
    TrayFixture f;
    auto* button = new newui::Button();
    f.surface().addChild(button);
    f.editor.viewDesignerController().selectExclusive(button);
    f.editor.viewDesignerController().clearSelection();
    PropertiesModel& model = f.editor.workspace()->propertiesPane()->model();
    ASSERT_EQ(model.selected(), f.editor.documentSettings());
    ASSERT_EQ(model.childCount({}), 1u) << "only the title";
    PropertiesModel::Node title = model.nodeAt({ 0 });
    ASSERT_EQ(title.kind, PropertiesModel::Kind::PropertyLeaf);
    auto editor = PropertyEditorRegistry::instance().createEditor(title.property, title.ownerClass, title.ownerInstance);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("Hello");

    EXPECT_EQ(f.editor.workspace()->frameProxy()->title(), "Hello");
    EXPECT_EQ(newui::Bundle::frameTitleFromText(f.editor.documentText()), "Hello");

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "designer_title.newui";
    const std::wstring wpath = path.wstring();
    ASSERT_TRUE(f.editor.save(wpath.c_str(), wpath.size()));
    newui::RootView otherRoot(nullptr, newui::Rect(0, 0, 1400, 700), "designerRoot");
    TestDesigner other{otherRoot};
    ASSERT_TRUE(other.view().load(wpath.c_str(), wpath.size()));
    std::filesystem::remove(path);
    EXPECT_EQ(other.view().documentSettings()->title(), "Hello");
    EXPECT_EQ(other.view().workspace()->frameProxy()->title(), "Hello");

    // Cleared, the key goes from the file.
    editor->setValueFromString("");
    EXPECT_EQ(f.editor.documentText().find("title"), std::string::npos);
}

// A Source edit swaps the tray along with the views: the edited text's components are the tray's afterwards, the new
// views use them, and undo puts the old ones back. (Real bug: they were left on the scratch root and freed with it.)
TEST(DesignerComponents, ASourceEditSwapsTheTrayAlongWithTheViews)
{
    TrayFixture f;
    newui::ListView* list = addList(f);
    auto* shared = f.addFromToolbox<newui::ListController>();
    auto* model = f.addFromToolbox<newui::StringListModel>();
    model->addItem("1");
    f.editor.changeComponent(shared, propertyNamed(*shared, "model"), model);
    f.editor.changeComponent(list, propertyNamed(*list, "controller"), shared);

    std::string text = f.editor.documentText();
    const std::size_t at = text.find("\"1\"");
    ASSERT_NE(at, std::string::npos) << text;
    text.replace(at, 3, "\"1\", \"2\"");
    std::string error;
    ASSERT_TRUE(f.editor.applyDocumentText(text, &error)) << error;

    ASSERT_EQ(f.tray().shown().size(), 2u);
    auto* newModel = dynamic_cast<newui::StringListModel*>(f.surface().findComponent("stringListModel1"));
    auto* newController = dynamic_cast<newui::ListController*>(f.surface().findComponent("listController1"));
    ASSERT_NE(newModel, nullptr);
    ASSERT_NE(newController, nullptr);
    EXPECT_EQ(newModel->size(), 2u);
    auto* newList = dynamic_cast<newui::ListView*>(f.surface().childViews()[0]);
    ASSERT_NE(newList, nullptr);
    EXPECT_EQ(&newList->controller(), newController);
    EXPECT_EQ(newList->model(), newModel);
    EXPECT_EQ(shared->owner(), nullptr) << "the old ones are kept for undo";

    f.undo().undo();
    EXPECT_EQ(f.surface().findComponent("stringListModel1"), model);
    EXPECT_EQ(&list->controller(), shared);
    EXPECT_EQ(newModel->owner(), nullptr);
}

// The outline lists the tray under a "Components" row after the views, and its selection follows the tray's both ways.
TEST(DesignerComponents, TheOutlineListsTrayComponentsAndSharesTheirSelection)
{
    TrayFixture f;
    DocumentOutline& outline = *f.editor.workspace()->documentOutlinePane();
    DocumentOutlineModel& model = outline.model();
    EXPECT_EQ(model.childCount({}), 1u) << "no Components row while the tray is empty";

    auto* controller = f.addFromToolbox<newui::ListController>();
    auto* stringModel = f.addFromToolbox<newui::StringListModel>();
    ASSERT_EQ(model.childCount({}), 2u);
    ASSERT_EQ(model.childCount({ DocumentOutlineModel::kComponentsRow }), 2u);
    EXPECT_EQ(std::any_cast<std::string>(model.value(std::vector<std::size_t>{ 1 })), "Components");
    EXPECT_EQ(std::any_cast<std::string>(model.value(std::vector<std::size_t>{ 1, 0 })), "listController1 (ListController)");
    EXPECT_EQ(model.componentAt({ 1, 1 }), stringModel);

    // Selecting in the tray selects the row; picking the row selects it in the tray.
    f.editor.selectComponent(controller);
    EXPECT_EQ(outline.treeView()->selectedPaths(), (std::set<std::vector<std::size_t>>{ { 1, 0 } }));
    outline.treeView()->clearSelection();
    outline.treeView()->addToSelection({ 1, 1 });
    EXPECT_EQ(f.editor.selectedComponent(), stringModel);

    // Undoing the add takes its row away.
    f.undo().undo();
    EXPECT_EQ(model.childCount({ DocumentOutlineModel::kComponentsRow }), 1u);
}

namespace
{
    // A ListView using a tray controller, which uses a tray model.
    struct SharedListSetup
    {
        newui::ListView* list = nullptr;
        newui::ListController* controller = nullptr;
        newui::StringListModel* model = nullptr;
    };

    SharedListSetup addSharedList(TrayFixture& f)
    {
        SharedListSetup s;
        s.list = addList(f);
        s.controller = f.addFromToolbox<newui::ListController>();
        s.model = f.addFromToolbox<newui::StringListModel>();
        s.model->addItem("a");
        f.editor.changeComponent(s.controller, propertyNamed(*s.controller, "model"), s.model);
        f.editor.changeComponent(s.list, propertyNamed(*s.list, "controller"), s.controller);
        f.editor.viewDesignerController().setSelection({ s.list });
        return s;
    }

    newui::ListView* lastList(TrayFixture& f)
    {
        return dynamic_cast<newui::ListView*>(f.surface().childViews().back());
    }
}

// A view copied and pasted in the same document keeps using the tray's controller (and through it the model); nothing
// new lands in the tray. (Real gap: the copy wrote the tray controller in full, so the paste made a second one with
// the same name, owned by the pasted view.)
TEST(DesignerComponents, APastedViewKeepsUsingTheTrayControllerOfItsDocument)
{
    TrayFixture f;
    SharedListSetup s = addSharedList(f);

    const std::vector<std::string> texts = f.editor.copyTexts();
    ASSERT_EQ(texts.size(), 3u) << "the view, then the controller and the model it uses";
    EXPECT_TRUE(DesignerClipboard::refersTo(texts[0], "listController1")) << texts[0];
    EXPECT_TRUE(DesignerClipboard::isComponentText(texts[1]));

    ASSERT_TRUE(f.editor.pasteSerializedViews(texts, 10.0f));
    newui::ListView* pasted = lastList(f);
    ASSERT_NE(pasted, s.list);
    EXPECT_EQ(&pasted->controller(), s.controller);
    EXPECT_EQ(pasted->model(), s.model);
    EXPECT_EQ(f.tray().shown().size(), 2u);

    // Duplicate shares them too.
    f.editor.viewDesignerController().setSelection({ s.list });
    ASSERT_TRUE(f.editor.duplicateSelection());
    EXPECT_EQ(&lastList(f)->controller(), s.controller);
    EXPECT_EQ(f.tray().shown().size(), 2u);
}

// Pasted into a document without them, the carried controller and model come along into its tray, still wired to
// each other and to the pasted view, and undo takes them out again.
TEST(DesignerComponents, PastingIntoAnotherDocumentBringsTheTrayComponentsAlong)
{
    std::vector<std::string> texts;
    {
        TrayFixture source;
        addSharedList(source);
        texts = source.editor.copyTexts();
    }
    TrayFixture f;
    ASSERT_TRUE(f.editor.pasteSerializedViews(texts, 0.0f));
    ASSERT_EQ(f.tray().shown().size(), 2u);
    auto* controller = dynamic_cast<newui::ListController*>(f.surface().findComponent("listController1"));
    auto* model = dynamic_cast<newui::StringListModel*>(f.surface().findComponent("stringListModel1"));
    ASSERT_NE(controller, nullptr);
    ASSERT_NE(model, nullptr);
    EXPECT_EQ(model->size(), 1u);
    EXPECT_EQ(controller->model(), model);
    EXPECT_EQ(&lastList(f)->controller(), controller);
    EXPECT_EQ(controller->owner(), &f.surface());

    f.undo().undo();
    EXPECT_TRUE(f.tray().shown().empty());
    EXPECT_TRUE(f.surface().childViews().empty());
    f.undo().redo();
    EXPECT_EQ(f.tray().shown().size(), 2u);
}

// A copied tray chip pastes as a new component with a fresh name, selected; a name the other document already uses for
// another class is not reused.
TEST(DesignerComponents, ACopiedChipPastesAsANewComponent)
{
    TrayFixture f;
    auto* model = f.addFromToolbox<newui::StringListModel>();
    model->addItem("x");
    f.editor.selectComponent(model);
    const std::vector<std::string> texts = f.editor.copyTexts();
    ASSERT_EQ(texts.size(), 1u);

    ASSERT_TRUE(f.editor.pasteSerializedViews(texts, 0.0f));
    ASSERT_EQ(f.tray().shown().size(), 2u);
    newui::Component* copy = f.tray().shown()[1];
    EXPECT_NE(copy, model);
    EXPECT_EQ(copy->name(), "stringListModel2");
    EXPECT_EQ(dynamic_cast<newui::StringListModel*>(copy)->size(), 1u);
    EXPECT_EQ(f.editor.selectedComponent(), copy);

    // Into a document whose listController1-named component is something else, the carried one is renamed.
    std::vector<std::string> listTexts;
    {
        TrayFixture source;
        addSharedList(source);
        listTexts = source.editor.copyTexts();
    }
    TrayFixture other;
    auto* clash = other.addFromToolbox<newui::TreeController>();
    clash->setName("listController1");
    ASSERT_TRUE(other.editor.pasteSerializedViews(listTexts, 0.0f));
    auto* pastedController = dynamic_cast<newui::ListController*>(&lastList(other)->controller());
    ASSERT_NE(pastedController, nullptr);
    EXPECT_NE(pastedController->name(), "listController1");
    EXPECT_EQ(pastedController->owner(), &other.surface());
}

// Double-clicking a chip edits its name in place; the rename is one undo step and shows in the outline, and a bad or
// taken name is refused.
TEST(DesignerComponents, AChipIsRenamedInPlace)
{
    TrayFixture f;
    auto* controller = f.addFromToolbox<newui::ListController>();
    auto* model = f.addFromToolbox<newui::StringListModel>();
    addList(f);

    f.tray().beginRename(controller);
    ASSERT_NE(f.tray().renameField(), nullptr);
    EXPECT_TRUE(f.tray().renameField()->isVisible());
    EXPECT_EQ(f.tray().renameField()->text(), u"listController1");
    f.tray().renameField()->setText(u"peopleController");
    f.tray().commitRename();
    EXPECT_FALSE(f.tray().renameField()->isVisible());
    EXPECT_EQ(controller->name(), "peopleController");
    EXPECT_EQ(std::any_cast<std::string>(f.editor.workspace()->documentOutlinePane()->model().value(std::vector<std::size_t>{ 1, 0 })),
              "peopleController (ListController)");

    f.undo().undo();
    EXPECT_EQ(controller->name(), "listController1");
    f.undo().redo();
    EXPECT_EQ(controller->name(), "peopleController");

    // Escape-style cancel leaves it alone; taken and non-identifier names are refused.
    f.tray().beginRename(model);
    f.tray().renameField()->setText(u"whatever");
    f.tray().cancelRename();
    EXPECT_EQ(model->name(), "stringListModel1");
    EXPECT_FALSE(f.editor.renameComponent(model, "peopleController"));
    EXPECT_FALSE(f.editor.renameComponent(model, "list1")) << "a view's name";
    EXPECT_FALSE(f.editor.renameComponent(model, "2fast"));
    EXPECT_FALSE(f.editor.renameComponent(model, ""));
    EXPECT_EQ(model->name(), "stringListModel1");
}
