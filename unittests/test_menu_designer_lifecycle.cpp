#include "../extension/NativeEditControls/MenuDesigner.h"
#include "../extension/NativeEditControls/PropertiesGrid.h"
#include "../extension/NativeEditControls/PropertyEditor.h"
#include "../extension/NativeEditControls/SelectionOverlay.h"
#include "../extension/NativeEditControls/ViewDesignerController.h"
#include "../extension/NativeEditControls/Workspace.h"
#include "designer_test_support.h"

#include <newui/controls.h>
#include <newui/menus.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/rootviewproxy.h>
#include <newui/undostack.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace CodeToolsVsix;

namespace
{
    // The RootView's real mouse dispatch, which the window's messages reach.
    class DispatchingRootView : public newui::RootView
    {
    public:
        using newui::RootView::RootView;
        using newui::RootView::mouseDown;
        using newui::RootView::mouseMove;
        using newui::RootView::mouseUp;
    };

    // A designer with a MenuBar on its surface: File (Open, Recent > a.txt, -, Exit) and Edit.
    struct MenuFixture
    {
        MenuFixture() : root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"), testDesigner{root}, editor(testDesigner.view())
        {
            PropertyEditorRegistry::instance().registerBuiltinEditors();
            root.setBounds(newui::Rect(0, 0, 1400, 700));
            bar = addBar(10.0f);
            file = new newui::MenuItem("&File");
            open = file->addChild(new newui::MenuItem("Open"));
            recent = file->addChild(new newui::MenuItem("Recent"));
            recent->addChild(new newui::MenuItem("a.txt"));
            file->addChild(newui::MenuItem::Separator());
            file->addChild(new newui::MenuItem("Exit"));
            bar->addMenu(file);
            edit = new newui::MenuItem("Edit");
            bar->addMenu(edit);
            bar->updateLayout();
        }

        newui::MenuBar* addBar(float top)
        {
            auto* added = new newui::MenuBar();
            added->setBounds(newui::Rect(10, top, 400, 28));
            editor.workspace()->rootViewProxy()->addChild(added);
            return added;
        }

        MenuDesigner& designer() { return *editor.menuDesigner(); }

        // Leaves a "Type Here" edit open at the end of File with text typed in.
        void openAnEdit()
        {
            editor.viewDesignerController().selectExclusive(bar);
            designer().select(file);
            designer().beginEdit(file, file->children().size());
            ASSERT_TRUE(designer().isEditing());
            designer().editField()->setText(u"Unsaved");
        }

        newui::Point centerOf(newui::SubView* view)
        {
            const newui::Rect r = SelectionOverlay::boundsInRootView(view);
            return newui::Point(r.left() + r.size().width * 0.5f, r.top() + r.size().height * 0.5f);
        }

        DispatchingRootView root;
        TestDesigner testDesigner;
        DesignerView& editor;
        newui::MenuBar* bar = nullptr;
        newui::MenuItem* file = nullptr;
        newui::MenuItem* open = nullptr;
        newui::MenuItem* recent = nullptr;
        newui::MenuItem* edit = nullptr;
    };

    std::vector<std::string> menuTexts(const newui::MenuBar& bar)
    {
        std::vector<std::string> texts;
        for (const newui::MenuItem* item : bar.menus()) {
            texts.push_back(item->text());
        }
        return texts;
    }

    newui::MenuBar* onlyBar(DesignerView& editor)
    {
        for (newui::SubView* child : editor.workspace()->rootViewProxy()->childViews()) {
            if (auto* bar = dynamic_cast<newui::MenuBar*>(child)) {
                return bar;
            }
        }
        return nullptr;
    }

    // Field by field, children included.
    void expectSameItems(const newui::MenuItem& expected, const newui::MenuItem& actual)
    {
        ASSERT_EQ(expected.children().size(), actual.children().size()) << expected.text();
        for (std::size_t i = 0; i < expected.children().size(); ++i) {
            const newui::MenuItem& e = *expected.children()[i];
            const newui::MenuItem& a = *actual.children()[i];
            EXPECT_EQ(e.text(), a.text());
            EXPECT_EQ(e.name(), a.name());
            EXPECT_EQ(e.isSeparator(), a.isSeparator()) << e.name();
            EXPECT_EQ(e.isChecked(), a.isChecked()) << e.name();
            EXPECT_EQ(e.radioGroup(), a.radioGroup()) << e.name();
            EXPECT_EQ(e.shortcutText(), a.shortcutText()) << e.name();
            expectSameItems(e, a);
        }
    }
}

// Dragging a bar menu rebuilds the bar's buttons while the press that started it is still being handled:
// the root's own handlers run before it picks the view under the mouse, so the freed button never hears of it.
TEST(MenuDesignerLifecycle, DraggingABarMenuThroughTheRootMovesItAndRebuildsTheButtons)
{
    MenuFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    ASSERT_EQ(f.bar->childViews().size(), 2u);
    newui::SubView* fileButton = f.bar->childViews()[0];
    newui::SubView* editButton = f.bar->childViews()[1];
    const newui::Point from = f.centerOf(editButton);
    const newui::Rect fileRect = SelectionOverlay::boundsInRootView(fileButton);
    const newui::Point to(fileRect.left() + 3.0f, fileRect.top() + fileRect.size().height * 0.5f);

    f.root.mouseDown(from, newui::mbmLeftButton, 0);
    ASSERT_TRUE(f.designer().isDragging()) << "the press on a bar button arms a menu drag";
    f.root.mouseMove(to, newui::mbmLeftButton, 0);
    f.root.mouseUp(to, newui::mbmLeftButton, 0);

    EXPECT_EQ(menuTexts(*f.bar), (std::vector<std::string>{ "Edit", "&File" }));
    EXPECT_EQ(f.bar->childViews().size(), 2u);
    EXPECT_EQ(f.root.capturedSubView(), nullptr);
    EXPECT_FALSE(f.designer().isDragging());
    f.editor.undo();
    EXPECT_EQ(menuTexts(*f.bar), (std::vector<std::string>{ "&File", "Edit" }));
}

// A grid edit of a menu's text, undone while another bar is open, relabels the bar the item is in.
TEST(MenuDesignerLifecycle, AnUndoneGridEditRelabelsTheItemsOwnBar)
{
    MenuFixture f;
    newui::MenuBar* other = f.addBar(60.0f);
    other->addMenu(new newui::MenuItem("View"));
    f.editor.viewDesignerController().selectExclusive(other);
    ASSERT_EQ(f.designer().menuBar(), other);

    f.file->setText("Fichier");
    PropertiesGrid* grid = f.editor.workspace()->propertiesPane();
    grid->onAfterCommit(*grid, f.file);   // what the grid fires after the edit's undo runs

    ASSERT_EQ(f.bar->childViews().size(), 2u);
    EXPECT_EQ(f.bar->childViews()[0]->name(), "Fichier");
    EXPECT_EQ(other->childViews()[0]->name(), "View");
    EXPECT_EQ(menuBarOf(f.recent->children()[0]), f.bar);
    EXPECT_EQ(menuBarOf(nullptr), nullptr);
}

// Deleting the bar drops an open "Type Here" edit rather than committing it into the bar on its way out.
TEST(MenuDesignerLifecycle, DeletingTheBarDropsAnOpenEdit)
{
    MenuFixture f;
    f.openAnEdit();
    const std::size_t items = f.file->children().size();

    ASSERT_TRUE(f.editor.deleteSelection());

    EXPECT_FALSE(f.designer().isEditing());
    EXPECT_EQ(f.editor.undoStack().depth(), 1u);
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Delete Control");
    EXPECT_EQ(f.file->children().size(), items);
    f.editor.undo();
    EXPECT_EQ(f.file->children().size(), items);
}

// Applying Source text swaps the tree: an open edit in the old one is dropped, not committed.
TEST(MenuDesignerLifecycle, ASourceSwapDropsAnOpenEdit)
{
    MenuFixture f;
    f.openAnEdit();
    const std::size_t items = f.file->children().size();

    std::string error;
    ASSERT_TRUE(f.editor.applyDocumentText(f.editor.documentText(), &error)) << error;

    EXPECT_FALSE(f.designer().isEditing());
    EXPECT_EQ(f.editor.undoStack().depth(), 1u);
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Edit Source");
    EXPECT_EQ(f.file->children().size(), items);
}

// New frees the old document's names (a new "Open" is open1 again) and keeps the designer's own.
TEST(MenuDesignerLifecycle, NewFreesTheOldDocumentsNames)
{
    MenuFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);   // names the items: open1, ...
    ASSERT_EQ(f.open->name(), "open1");
    f.designer().beginEdit(f.file, f.file->children().size());

    f.editor.workspace()->newButton()->onClick(*f.editor.workspace()->newButton());

    EXPECT_FALSE(f.designer().isEditing());
    EXPECT_FALSE(f.root.nameManager().isTaken("open1"));
    EXPECT_EQ(uniqueMenuItemName(f.root.nameManager(), "Open", false), "open1");
    EXPECT_TRUE(f.root.nameManager().isTaken("menuDesigner"));
    EXPECT_TRUE(f.root.nameManager().isTaken("designerView"));
}

// A menu saves and loads back field for field.
TEST(MenuDesignerLifecycle, AMenuSurvivesSaveAndReload)
{
    MenuFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);   // names the items
    f.open->setShortcutText("Ctrl+O");
    f.open->setChecked(true);
    f.edit->addChild(new newui::MenuItem("Left"))->setRadioGroup(2);
    f.edit->addChild(new newui::MenuItem("Right"))->setRadioGroup(2);
    f.designer().refresh();
    f.editor.viewDesignerController().clearSelection();

    const std::string text = f.editor.documentText();
    EXPECT_EQ(text.find("4294967295"), std::string::npos);

    const std::filesystem::path path = std::filesystem::temp_directory_path() / "menu_designer_round_trip.newui";
    const std::wstring wpath = path.wstring();
    ASSERT_TRUE(f.editor.save(wpath.c_str(), wpath.size()));

    newui::RootView otherRoot(nullptr, newui::Rect(0, 0, 1400, 700), "designerRoot");
    TestDesigner other{otherRoot};
    ASSERT_TRUE(other.view().load(wpath.c_str(), wpath.size()));
    std::filesystem::remove(path);

    newui::MenuBar* loaded = onlyBar(other.view());
    ASSERT_NE(loaded, nullptr);
    expectSameItems(f.bar->root(), loaded->root());
    EXPECT_EQ(loaded->childViews().size(), 2u) << "a loaded bar has its buttons";
}

// Files saved before signed ints were written as signed have radioGroup: 4294967295; that is -1.
TEST(MenuDesignerLifecycle, AnOldFilesRadioGroupOf4294967295ReadsAsNone)
{
    MenuFixture f;
    f.editor.viewDesignerController().clearSelection();
    std::string text = f.editor.documentText();
    for (const char* caption : { "text: \"Open\"", "text: \"Edit\"" }) {
        const std::size_t at = text.find(caption);
        ASSERT_NE(at, std::string::npos) << caption;
        text.insert(at, "radioGroup: 4294967295, ");
    }

    newui::RootView otherRoot(nullptr, newui::Rect(0, 0, 1400, 700), "designerRoot");
    TestDesigner other{otherRoot};
    std::string error;
    ASSERT_TRUE(other.view().applyDocumentText(text, &error)) << error;

    newui::MenuBar* loaded = onlyBar(other.view());
    ASSERT_NE(loaded, nullptr);
    expectSameItems(f.bar->root(), loaded->root());
    EXPECT_EQ(loaded->menus()[1]->radioGroup(), -1);
    EXPECT_EQ(loaded->menus()[0]->children()[0]->radioGroup(), -1);
    EXPECT_EQ(other.view().documentText().find("4294967295"), std::string::npos);
}

namespace
{
    void collectItems(const newui::MenuItem& parent, std::vector<const newui::MenuItem*>& items)
    {
        for (const newui::MenuItem* item : parent.children()) {
            items.push_back(item);
            collectItems(*item, items);
        }
    }

    std::string readText(const std::filesystem::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }
}

// A real file older newui wrote (a frozen copy of Resources/new2.newui): every 4294967295 reads as -1, and a re-save
// no longer writes it.
TEST(MenuDesignerLifecycle, ARealOldFileReadsAsNoRadioGroupAndResavesClean)
{
    const std::filesystem::path fixture = std::filesystem::path(EXPLORER_TEST_FIXTURES).parent_path()
        / "designer" / "old-radiogroup-menus.newui";
    const std::string original = readText(fixture);
    ASSERT_NE(original.find("radioGroup: 4294967295"), std::string::npos) << fixture.string();

    PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::RootView root(nullptr, newui::Rect(0, 0, 1400, 700), "designerRoot");
    TestDesigner designer{root};
    const std::wstring wfixture = fixture.wstring();
    ASSERT_TRUE(designer.view().load(wfixture.c_str(), wfixture.size()));

    newui::MenuBar* bar = onlyBar(designer.view());
    ASSERT_NE(bar, nullptr);
    std::vector<const newui::MenuItem*> items;
    collectItems(bar->root(), items);
    ASSERT_EQ(items.size(), 3u);
    for (const newui::MenuItem* item : items) {
        EXPECT_EQ(item->radioGroup(), -1) << item->text();
    }

    const std::filesystem::path resaved = std::filesystem::temp_directory_path() / "menu_designer_old_file_resaved.newui";
    const std::wstring wresaved = resaved.wstring();
    ASSERT_TRUE(designer.view().save(wresaved.c_str(), wresaved.size()));
    const std::string text = readText(resaved);
    std::filesystem::remove(resaved);
    EXPECT_EQ(text.find("4294967295"), std::string::npos);
    EXPECT_NE(text.find("MenuBar"), std::string::npos) << "the menu was saved";
}
