#include "../extension/NativeEditControls/DetachedItemKeeper.h"
#include "../extension/NativeEditControls/MenuDesigner.h"
#include "../extension/NativeEditControls/PropertyEditor.h"
#include "../extension/NativeEditControls/ViewDesignerController.h"
#include "../extension/NativeEditControls/Workspace.h"
#include "designer_test_support.h"

#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/rootviewproxy.h>
#include <newui/subview.h>
#include <newui/undostack.h>

#include <gtest/gtest.h>

#include <memory>

using namespace CodeToolsVsix;

namespace
{
    // Sets freed when item is freed. The connection outlives nothing it shouldn't: the flag is the test's.
    newui::ScopedConnection watchFreed(newui::Component& item, bool& freed)
    {
        return newui::ScopedConnection(item.onFreeing().add([&freed](newui::Component&) {
            freed = true;
            return newui::SyncReturn::Handled;
        }));
    }

    newui::UndoableAction noOp()
    {
        newui::UndoableAction action;
        action.description = "Nothing";
        action.doIt = [] {};
        action.undoIt = [] {};
        return action;
    }

    // A designer with three controls a, b, c on its surface, in that order.
    struct UndoFixture : ::testing::Test
    {
        newui::RootView root{nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"};
        TestDesigner testDesigner{root};
        DesignerView& editor = testDesigner.view();
        newui::RootViewProxy* surface = nullptr;
        newui::SubView* a = nullptr;
        newui::SubView* b = nullptr;
        newui::SubView* c = nullptr;

        void SetUp() override
        {
            root.setBounds(newui::Rect(0, 0, 1400, 700));
            surface = editor.workspace()->rootViewProxy();
            a = add("a");
            b = add("b");
            c = add("c");
        }

        newui::SubView* add(const std::string& name)
        {
            auto* view = new newui::SubView();
            view->setName(name);
            view->setVisible(true);
            view->setBounds(newui::Rect(10, 10, 40, 20));
            surface->addChild(view);
            return view;
        }
    };
}

TEST(DetachedItemKeeper, EntriesNamingOneItemShareOneKeeper)
{
    auto* view = new newui::SubView();
    std::shared_ptr<DetachedItemKeeper> first = DetachedItemKeeper::of(view);
    std::shared_ptr<DetachedItemKeeper> second = DetachedItemKeeper::of(view);
    EXPECT_EQ(first, second);
    bool freed = false;
    newui::ScopedConnection watch = watchFreed(*view, freed);

    first.reset();
    EXPECT_FALSE(freed) << "another entry still names it";
    second.reset();
    EXPECT_TRUE(freed) << "the last one frees a detached item";
}

TEST(DetachedItemKeeper, AnAttachedItemIsLeftAlone)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "keeperRoot");
    auto* parent = new newui::SubView();
    root.addChild(parent);
    auto* view = new newui::SubView();
    parent->addChild(view);
    bool freed = false;
    newui::ScopedConnection watch = watchFreed(*view, freed);

    DetachedItemKeeper::of(view).reset();

    EXPECT_FALSE(freed);
    EXPECT_EQ(view->parent(), parent);
    root.destroy();
}

TEST(DetachedItemKeeper, AnItemFreedElsewhereIsForgotten)
{
    auto* view = new newui::SubView();
    std::shared_ptr<DetachedItemKeeper> keeper = DetachedItemKeeper::of(view);

    view->free();

    EXPECT_EQ(keeper->item(), nullptr);
    keeper.reset();   // must not free it a second time
}

TEST_F(UndoFixture, UndoingADeletePutsTheControlBackWhereItWas)
{
    editor.viewDesignerController().selectExclusive(b);
    ASSERT_TRUE(editor.deleteSelection());
    ASSERT_EQ(surface->childViews(), (std::vector<newui::SubView*>{a, c}));

    editor.undo();

    EXPECT_EQ(surface->childViews(), (std::vector<newui::SubView*>{a, b, c}));
}

TEST_F(UndoFixture, UndoingADeleteOfSeveralKeepsTheirOrder)
{
    editor.viewDesignerController().setSelection({c, a});
    ASSERT_TRUE(editor.deleteSelection());
    ASSERT_EQ(surface->childViews(), (std::vector<newui::SubView*>{b}));

    editor.undo();

    EXPECT_EQ(surface->childViews(), (std::vector<newui::SubView*>{a, b, c}));
}

TEST_F(UndoFixture, ADeletedControlIsFreedWhenItsStepIsCleared)
{
    bool freed = false;
    newui::ScopedConnection watch = watchFreed(*b, freed);
    editor.viewDesignerController().selectExclusive(b);
    ASSERT_TRUE(editor.deleteSelection());
    EXPECT_FALSE(freed) << "undo still needs it";

    editor.undoStack().clear();

    EXPECT_TRUE(freed);
}

TEST_F(UndoFixture, AControlPutBackByUndoIsNotFreedWhenRedoIsDropped)
{
    bool freed = false;
    newui::ScopedConnection watch = watchFreed(*b, freed);
    editor.viewDesignerController().selectExclusive(b);
    ASSERT_TRUE(editor.deleteSelection());
    editor.undo();

    editor.undoStack().push(noOp());   // drops the Delete from the redo stack

    EXPECT_FALSE(freed);
    EXPECT_EQ(b->parent(), surface);
}

TEST_F(UndoFixture, ADeletedControlIsFreedWithTheDesigner)
{
    bool freed = false;
    newui::ScopedConnection watch = watchFreed(*b, freed);
    editor.viewDesignerController().selectExclusive(b);
    ASSERT_TRUE(editor.deleteSelection());

    testDesigner.release()->free();

    EXPECT_TRUE(freed);
}

TEST_F(UndoFixture, RedoingADeleteDropsTheControlFromTheSelection)
{
    editor.viewDesignerController().selectExclusive(b);
    ASSERT_TRUE(editor.deleteSelection());
    editor.undo();
    editor.viewDesignerController().setSelection({a, b});

    editor.redo();

    EXPECT_EQ(editor.viewDesignerController().selected(), std::vector<newui::SubView*>{a});
}

TEST_F(UndoFixture, AMenuItemTakenOutByUndoIsFreedWhenRedoIsDropped)
{
    PropertyEditorRegistry::instance().registerBuiltinEditors();
    auto* bar = new newui::MenuBar();
    bar->setBounds(newui::Rect(10, 40, 400, 28));
    surface->addChild(bar);
    editor.viewDesignerController().selectExclusive(bar);
    MenuDesigner& menus = *editor.menuDesigner();
    ASSERT_EQ(menus.menuBar(), bar);
    newui::MenuItem* file = menus.insertItem(&bar->root(), 0, "File");
    ASSERT_NE(file, nullptr);
    bool freed = false;
    newui::ScopedConnection watch = watchFreed(*file, freed);

    editor.undo();
    ASSERT_EQ(file->parent(), nullptr);
    EXPECT_FALSE(freed) << "redo still needs it";

    editor.undoStack().push(noOp());

    EXPECT_TRUE(freed);
}
