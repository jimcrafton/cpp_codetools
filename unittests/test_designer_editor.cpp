#include "../extension/NativeEditControls/ControllerRef.h"
#include "../extension/NativeEditControls/DesignerClipboard.h"
#include "../extension/NativeEditControls/TextEncoding.h"
#include "designer_test_support.h"
#include "../3rdparty/newui/unittests/testowner.h"
#include "../extension/NativeEditControls/DesignerEditor.h"

#include <newui/bundle.h>
#include <newui/utils.h>
#include <paths/paths.h>

#include <mutex>
#include <newui/clipboardmgr.h>
#include <newui/dragndrop.h>
#include <newui/win32/dragndrop_com.h>
#include <newui/controls.h>
#include <newui/frame.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/mouse_constants.h>
#include <newui/reflection.h>
#include <newui/rootview.h>
#include <newui/rootviewproxy.h>
#include <newui/subview.h>
#include <newui/uicolormanager.h>
#include <newui/controls.h>

#include <gtest/gtest.h>

#include <any>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>
#include <iterator>
#include <memory>
#include <string>

namespace
{
    // DesignerEditor::load()/save() resolve an arbitrary absolute path
    // directly (Bundle::loadRootViewFromFile()/writeRootViewToFile()) - a
    // plain temp directory, no "\Resources\" shape required.
    class DesignerEditorFileFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            char tempPathBuf[MAX_PATH]{};
            ::GetTempPathA(MAX_PATH, tempPathBuf);
            dir_ = std::string(tempPathBuf) + "DesignerEditorTest";
            ::CreateDirectoryA(dir_.c_str(), nullptr);
            path_ = dir_ + "\\DesignerEditorProbe.newui";
        }

        void TearDown() override
        {
            ::DeleteFileA(path_.c_str());
            ::RemoveDirectoryA(dir_.c_str());
        }

        std::wstring filePath() const
        {
            return std::wstring(path_.begin(), path_.end());
        }

        void writeFile(const std::string& contents)
        {
            std::ofstream file(path_, std::ios::binary);
            file << contents;
        }

        std::string dir_;
        std::string path_;
    };
}

TEST_F(DesignerEditorFileFixture, ConstructionSetsDesignTimeOnlyOnTheDesignSurfaceNotTheHostingChrome)
{
    // isDesignTime() no longer propagates from an owning RootView (view.cpp) -
    // a View reports only its own explicitly-set flag. root/Workspace itself
    // are just this editor's hosting chrome, never marked design-time;
    // Workspace's own constructor marks exactly frameProxy_/rootViewProxy_
    // (the actual design surface) instead - see its own comment for why.
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    EXPECT_FALSE(view.isDesignTime());
    ASSERT_NE(editor.workspace(), nullptr);
    EXPECT_FALSE(editor.workspace()->isDesignTime());
    EXPECT_FALSE(editor.workspace()->toolboxPane()->isDesignTime());
    EXPECT_FALSE(editor.workspace()->propertiesPane()->isDesignTime());

    ASSERT_NE(editor.workspace()->frameProxy(), nullptr);
    EXPECT_TRUE(editor.workspace()->frameProxy()->isDesignTime());
    ASSERT_NE(editor.workspace()->rootViewProxy(), nullptr);
    EXPECT_TRUE(editor.workspace()->rootViewProxy()->isDesignTime());
}

TEST_F(DesignerEditorFileFixture, TheDesignerFollowsAThemeChange)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerThemeRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);

    const auto rgb = [](newui::View& v) { return v.style().backgroundFill().color().toBLRgba32().value & 0xFFFFFFu; };
    const std::uint32_t toolboxBefore = rgb(*editor.workspace()->toolboxPane());

    newui::UIColorManager::setColorOverride(newui::UIColorRole::WindowBackground, newui::Color(0x112233u, false));
    newui::UIColorManager::setColorOverride(newui::UIColorRole::ControlBackground, newui::Color(0x445566u, false));
    newui::UIColorManager::setColorOverride(newui::UIColorRole::HighlightBackground, newui::Color(0x778899u, false));
    CodeToolsVsix::ThemeEvents::instance().onChanged(CodeToolsVsix::ThemeEvents::instance());

    EXPECT_EQ(rgb(view), 0x112233u);
    EXPECT_EQ(rgb(*editor.workspace()), 0x112233u);
    EXPECT_EQ(rgb(*editor.workspace()->toolboxPane()), 0x445566u);
    EXPECT_NE(rgb(*editor.workspace()->toolboxPane()), toolboxBefore);
    EXPECT_EQ(rgb(*editor.workspace()->propertiesPane()), 0x445566u);
    EXPECT_EQ(rgb(*editor.workspace()->statusBar()), 0x778899u);

    for (auto role : { newui::UIColorRole::WindowBackground, newui::UIColorRole::ControlBackground, newui::UIColorRole::HighlightBackground }) {
        newui::UIColorManager::setColorOverride(role, std::nullopt);
    }
}

// Reproduces testharness.cpp's real construction sequence, which is not
// what any existing Workspace/DesignerEditor test exercises: those all
// either call Workspace::setBounds() directly (bypassing a parent's own
// FlexLayout arrange entirely) or construct DesignerEditor onto an empty
// RootView no one has resized. testharness.cpp instead (1) gives root its
// own FlexLayout and a first child (MenuBar, weight 0) *before* the
// DesignerEditor exists, then (2) constructs DesignerEditor(&root), whose
// setupUI() replaces that layout and adds Workspace as weight-1 second
// child, then (3) resizes an already-shown window. A real bug report says
// the Workspace pane shows only a tiny sliver of content after that, and
// that a later resize changes nothing - this test isolates exactly that
// sequence without needing a live window at all.
TEST_F(DesignerEditorFileFixture, WorkspaceGetsRealBoundsWhenAddedAlongsideAPreexistingSiblingThenResized)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "harnessRoot");

    auto rootLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
    rootLayout->setSpacing(0.0f);
    rootLayout->setPadding(0.0f);
    root.setLayout(std::move(rootLayout));

    auto* menuBarStandIn = new newui::SubView();
    menuBarStandIn->setName("menuBarStandIn");
    menuBarStandIn->setVisible(true);
    menuBarStandIn->setDesiredSize(newui::Size(0.0f, 24.0f));
    menuBarStandIn->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
    root.addChild(menuBarStandIn);

    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);

    root.setBounds(newui::Rect(0, 0, 1000, 700));

    EXPECT_GT(editor.workspace()->bounds().size().width, 900.0f);
    EXPECT_GT(editor.workspace()->bounds().size().height, 600.0f);

    // >0.0f alone isn't a strong enough check here - a real bug (fixed in
    // newui's own Splitter::clampSplitPosition(), see its own comment)
    // silently collapsed every Workspace pane split to minPaneSize()
    // (40px) instead of its real configured value. frameProxy_'s height
    // here tracks "middle"'s own splitPosition, which Workspace.cpp never
    // overrides - Splitter's own real default (200.0f) - so 150.0f is a
    // threshold comfortably between the old broken 40px floor and that
    // real, correct value, not an exact-match assertion on an unconfigured
    // default that could legitimately change later. frameProxy_'s width
    // tracks centerAndRight's own explicit 560.0f split, several hundred
    // pixels clear of the same 40px floor.
    ASSERT_NE(editor.workspace()->frameProxy(), nullptr);
    EXPECT_GT(editor.workspace()->frameProxy()->bounds().size().width, 150.0f);
    EXPECT_GT(editor.workspace()->frameProxy()->bounds().size().height, 150.0f);
}

TEST_F(DesignerEditorFileFixture, ClickInsideTheDesignSurfaceSelectsTheHitChild)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    // Forces a real Splitter/FlexLayout arrange pass, same as
    // WorkspaceGetsRealBoundsWhenAddedAlongsideAPreexistingSiblingThenResized
    // above - without this the whole tree stays at its tiny 10x10
    // construction-time bounds and nothing has a real on-screen position.
    // Wide enough that canvasWell() ends up wider than frameProxy_'s own
    // fixed kDefaultCanvasWidth (640) once Toolbox (220)/Properties (300)/
    // dividers are reserved - a narrower window leaves frameProxy_
    // centered-and-overflowing past canvasWell's own edges (a real,
    // reported bug: handleMouseDownForSelection() used to gate only on
    // surfaceBounds, frameProxy_/rootViewProxy_'s own - possibly
    // overflowing - bounds, letting a click on the Properties/Toolbox
    // chrome still resolve to a design-surface child underneath it), which
    // would make a click near the surface's own top-left corner (as below)
    // fall outside the real, visible canvas - not what this test means to
    // exercise.
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* control = new newui::SubView();
    control->setName("probeControl");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 40, 20));
    surface->addChild(control);

    ASSERT_NE(editor.selectionOverlay(), nullptr);
    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);

    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    newui::Point insideControl(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 15.0f);
    root.onMouseDown(root, insideControl, newui::mbmLeftButton, newui::kmUndefined);

    EXPECT_EQ(editor.viewDesignerController().primary(), control);

    // A subsequent click on empty design-surface space (past the control's
    // own 40x20 bounds, still inside the surface itself) clears it again.
    newui::Point emptyCanvas(surfaceBounds.left() + 300.0f, surfaceBounds.top() + 300.0f);
    root.onMouseDown(root, emptyCanvas, newui::mbmLeftButton, newui::kmUndefined);

    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);
}

TEST_F(DesignerEditorFileFixture, CtrlClickAddsASecondControlToTheSelection)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    // See ClickInsideTheDesignSurfaceSelectsTheHitChild's own comment for
    // why this needs to be wide enough that canvasWell() isn't narrower
    // than frameProxy_'s fixed size.
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* first = new newui::SubView();
    first->setName("first");
    first->setVisible(true);
    first->setBounds(newui::Rect(10, 10, 40, 20));
    surface->addChild(first);

    auto* second = new newui::SubView();
    second->setName("second");
    second->setVisible(true);
    second->setBounds(newui::Rect(10, 40, 40, 20));
    surface->addChild(second);

    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    root.onMouseDown(root, newui::Point(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 15.0f),
        newui::mbmLeftButton, newui::kmUndefined);
    root.onMouseDown(root, newui::Point(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 45.0f),
        newui::mbmLeftButton, newui::kmCtrl);

    ASSERT_EQ(editor.viewDesignerController().selected().size(), 2u);
    EXPECT_TRUE(editor.viewDesignerController().isSelected(first));
    EXPECT_TRUE(editor.viewDesignerController().isSelected(second));
    EXPECT_EQ(editor.viewDesignerController().primary(), second);
}

TEST_F(DesignerEditorFileFixture, ClickOutsideTheDesignSurfaceLeavesSelectionUntouched)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    // See ClickInsideTheDesignSurfaceSelectsTheHitChild's own comment for
    // why this needs to be wide enough that canvasWell() isn't narrower
    // than frameProxy_'s fixed size.
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);
    auto* control = new newui::SubView();
    control->setName("probeControl");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 40, 20));
    surface->addChild(control);

    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    root.onMouseDown(root, newui::Point(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 15.0f),
        newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), control);

    // A click on the Toolbox pane (well to the left of the design surface,
    // still inside the pane) doesn't touch the existing selection.
    root.onMouseDown(root, newui::Point(5.0f, 5.0f), newui::mbmLeftButton, newui::kmUndefined);
    EXPECT_EQ(editor.viewDesignerController().primary(), control);
}

TEST_F(DesignerEditorFileFixture, ClickInFrameProxysOverflowPastCanvasWellIsIgnored)
{
    // Real, reported bug: in a window narrow enough that canvasWell() ends
    // up narrower than frameProxy_'s own fixed kDefaultCanvasWidth (640),
    // frameProxy_ (centered inside canvasWell) overflows past canvasWell's
    // own edges on screen - handleMouseDownForSelection() used to gate
    // only on surfaceBounds (frameProxy_/rootViewProxy_'s own, possibly-
    // overflowing bounds), so a click that landed on the Properties pane
    // (or one of its own expand arrows) but happened to fall within that
    // overflow could still get misread as a click on the design surface,
    // silently changing the canvas selection out from under whatever was
    // actually clicked. Deliberately narrow (not the 1400-wide window the
    // other click tests above use) specifically to reproduce that overflow.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1000, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);
    auto* control = new newui::SubView();
    control->setName("probeControl");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 40, 20));
    surface->addChild(control);

    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    newui::Rect canvasWellBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(editor.workspace()->canvasWell());
    // Confirms this test setup actually reproduces the overflow condition -
    // otherwise the assertion below would trivially pass for the wrong
    // reason (nothing to do with the bug at all).
    ASSERT_LT(canvasWellBounds.size().width, CodeToolsVsix::Workspace::defaultCanvasWidth());

    newui::Point nearControl(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 15.0f);
    ASSERT_FALSE(canvasWellBounds.contains(nearControl))
        << "expected this point to fall in frameProxy_'s overflow past canvasWell's own edge";

    root.onMouseDown(root, nearControl, newui::mbmLeftButton, newui::kmUndefined);
    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);
}

// ---------------------------------------------------------------------------
// Move - drag-to-reposition/-reorder/-recell, routed through
// LayoutEditingPolicy::policyFor() (LayoutEditingPolicy.h). Real
// onMouseDown/onMouseMove/onMouseUp Delegate calls, same convention the
// Selection tests above already use - not a synthetic bypass of anything
// (see [[feedback_no_synthetic_input_unit_tests]]'s own carve-out).
// ---------------------------------------------------------------------------

TEST_F(DesignerEditorFileFixture, DraggingAFreeCanvasControlMovesItAndPushesOneUndoStep)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* control = new newui::SubView();
    control->setName("probeControl");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 40, 20));
    surface->addChild(control);

    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    newui::Point startPt(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 15.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), control);

    newui::Point draggedPt = startPt + newui::Point(50.0f, 30.0f);
    root.onMouseMove(root, draggedPt, newui::mbmLeftButton, 0);
    EXPECT_EQ(control->bounds(), newui::Rect(60.0f, 40.0f, 40.0f, 20.0f));

    root.onMouseUp(root, draggedPt, newui::mbmLeftButton, 0);

    EXPECT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();
    EXPECT_EQ(control->bounds(), newui::Rect(10.0f, 10.0f, 40.0f, 20.0f));
}

TEST_F(DesignerEditorFileFixture, DraggingAFlexLayoutChildReordersItAndPushesOneUndoStep)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* row = new newui::SubView();
    row->setName("row");
    row->setVisible(true);
    row->setBounds(newui::Rect(10, 10, 300, 20));
    row->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Horizontal));
    surface->addChild(row);

    auto* a = new newui::SubView();
    a->setName("a");
    a->setVisible(true);
    a->setDesiredSize(newui::Size(100.0f, 20.0f));
    auto* b = new newui::SubView();
    b->setName("b");
    b->setVisible(true);
    b->setDesiredSize(newui::Size(100.0f, 20.0f));
    auto* c = new newui::SubView();
    c->setName("c");
    c->setVisible(true);
    c->setDesiredSize(newui::Size(100.0f, 20.0f));
    row->addChild(a);
    row->addChild(b);
    row->addChild(c);
    // a: [0,100), b: [100,200), c: [200,300) within row's own local space, after FlexLayout arranges them.

    newui::Rect rowBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(row);
    newui::Point startPt(rowBounds.left() + 50.0f, rowBounds.top() + 10.0f);  // inside a
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), a);

    // a's hypothetical center (200) lands past b's own center (150), before c's (250).
    newui::Point draggedPt = startPt + newui::Point(150.0f, 0.0f);
    root.onMouseMove(root, draggedPt, newui::mbmLeftButton, 0);

    ASSERT_EQ(row->childViews()[0], b);
    ASSERT_EQ(row->childViews()[1], a);
    ASSERT_EQ(row->childViews()[2], c);

    root.onMouseUp(root, draggedPt, newui::mbmLeftButton, 0);

    EXPECT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();
    EXPECT_EQ(row->childViews()[0], a);
    EXPECT_EQ(row->childViews()[1], b);
    EXPECT_EQ(row->childViews()[2], c);
}

TEST_F(DesignerEditorFileFixture, ClickWithoutDraggingPushesNoUndoStep)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);
    auto* control = new newui::SubView();
    control->setName("probeControl");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 40, 20));
    surface->addChild(control);

    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    newui::Point pt(surfaceBounds.left() + 20.0f, surfaceBounds.top() + 15.0f);
    root.onMouseDown(root, pt, newui::mbmLeftButton, newui::kmUndefined);
    root.onMouseMove(root, pt, newui::mbmLeftButton, 0);  // zero movement - never crosses the drag threshold
    root.onMouseUp(root, pt, newui::mbmLeftButton, 0);

    EXPECT_FALSE(editor.undoStack().canUndo());
    EXPECT_EQ(control->bounds(), newui::Rect(10.0f, 10.0f, 40.0f, 20.0f));
}

TEST_F(DesignerEditorFileFixture, ACardLayoutChildCannotBeDraggedAtAll)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* stack = new newui::SubView();
    stack->setName("stack");
    stack->setVisible(true);
    stack->setBounds(newui::Rect(10, 10, 100, 50));
    stack->setLayout(std::make_unique<newui::CardLayout>());
    surface->addChild(stack);

    auto* page = new newui::SubView();
    page->setName("page");
    page->setVisible(true);
    stack->addChild(page);
    // CardLayout::arrange() fills the container completely - page's own bounds are stack's own
    // client size, at stack's *local* origin (0,0), not stack's own parent-local position.
    newui::Rect expectedPageBounds(0.0f, 0.0f, stack->bounds().size().width, stack->bounds().size().height);
    ASSERT_EQ(page->bounds(), expectedPageBounds);

    newui::Rect pageBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(page);
    newui::Point startPt(pageBounds.left() + 10.0f, pageBounds.top() + 10.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), page);

    newui::Point draggedPt = startPt + newui::Point(50.0f, 0.0f);
    root.onMouseMove(root, draggedPt, newui::mbmLeftButton, 0);
    root.onMouseUp(root, draggedPt, newui::mbmLeftButton, 0);

    EXPECT_EQ(page->bounds(), expectedPageBounds);
    EXPECT_FALSE(editor.undoStack().canUndo());
}

TEST_F(DesignerEditorFileFixture, DraggingAFreeCanvasControlIntoAnotherContainerReparentsItAndPushesOneUndoStep)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* containerA = new newui::SubView();
    containerA->setName("containerA");
    containerA->setVisible(true);
    containerA->setBounds(newui::Rect(10, 10, 100, 100));
    containerA->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(containerA);

    auto* containerB = new newui::SubView();
    containerB->setName("containerB");
    containerB->setVisible(true);
    containerB->setBounds(newui::Rect(200, 10, 100, 100));
    containerB->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(containerB);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 30, 20));  // containerA-local
    containerA->addChild(control);

    newui::Rect controlRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(control);
    newui::Point startPt(controlRootBounds.left() + 5.0f, controlRootBounds.top() + 5.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), control);

    newui::Rect containerBRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(containerB);
    newui::Point dropPt(containerBRootBounds.left() + 20.0f, containerBRootBounds.top() + 20.0f);
    root.onMouseMove(root, dropPt, newui::mbmLeftButton, 0);
    root.onMouseUp(root, dropPt, newui::mbmLeftButton, 0);

    EXPECT_TRUE(containerA->childViews().empty());
    ASSERT_EQ(containerB->childViews().size(), 1u);
    EXPECT_EQ(containerB->childViews()[0], control);
    EXPECT_EQ(control->parent(), containerB);

    // Regression coverage for a real, reported bug: reparenting changes the tree's real
    // structure (unlike an ordinary same-parent Move), but the commit originally never called
    // viewDesignerModel_.refresh() - Document Outline kept showing the pre-reparent shape,
    // including a stale empty row for containerA that emptied PropertiesGrid when clicked.
    // {0} addresses root() itself in this model's own path convention - containerA is
    // root()'s child 0, so its own children live at {0, 0}; containerB's at {0, 1}.
    EXPECT_EQ(editor.viewDesignerModel().childCount({0, 0}), 0u);
    EXPECT_EQ(editor.viewDesignerModel().childCount({0, 1}), 1u);

    EXPECT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();

    EXPECT_TRUE(containerB->childViews().empty());
    ASSERT_EQ(containerA->childViews().size(), 1u);
    EXPECT_EQ(containerA->childViews()[0], control);
    EXPECT_EQ(control->parent(), containerA);
    EXPECT_EQ(control->bounds(), newui::Rect(10.0f, 10.0f, 30.0f, 20.0f));

    EXPECT_EQ(editor.viewDesignerModel().childCount({0, 0}), 1u);
    EXPECT_EQ(editor.viewDesignerModel().childCount({0, 1}), 0u);
}

TEST_F(DesignerEditorFileFixture, DraggingAFlexLayoutChildOutOfItsRowReparentsItIntoAnotherContainer)
{
    // Regression test for a real, reported bug: cross-container reparenting first shipped
    // gated to FreePosition-sourced entries only, leaving a FlexLayout-row child (the only
    // real container in most actual test documents, e.g. examples/overlay1.cpp's own
    // buttonRow/sliderRow) able to reorder within its row but never reparent out of it at all.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* row = new newui::SubView();
    row->setName("row");
    row->setVisible(true);
    row->setBounds(newui::Rect(10, 10, 200, 30));
    row->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Horizontal));
    surface->addChild(row);

    auto* a = new newui::SubView();
    a->setName("a");
    a->setVisible(true);
    a->setDesiredSize(newui::Size(80.0f, 30.0f));
    row->addChild(a);

    auto* target = new newui::SubView();
    target->setName("target");
    target->setVisible(true);
    target->setBounds(newui::Rect(300, 10, 100, 100));
    target->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(target);

    newui::Rect aRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(a);
    newui::Point startPt(aRootBounds.left() + 5.0f, aRootBounds.top() + 5.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), a);

    newui::Rect targetRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(target);
    newui::Point dropPt(targetRootBounds.left() + 20.0f, targetRootBounds.top() + 20.0f);
    root.onMouseMove(root, dropPt, newui::mbmLeftButton, 0);
    root.onMouseUp(root, dropPt, newui::mbmLeftButton, 0);

    EXPECT_TRUE(row->childViews().empty());
    ASSERT_EQ(target->childViews().size(), 1u);
    EXPECT_EQ(target->childViews()[0], a);
    EXPECT_EQ(a->parent(), target);

    EXPECT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();

    EXPECT_TRUE(target->childViews().empty());
    ASSERT_EQ(row->childViews().size(), 1u);
    EXPECT_EQ(row->childViews()[0], a);
    EXPECT_EQ(a->parent(), row);
}

TEST_F(DesignerEditorFileFixture, DraggingAFlexLayoutChildIntoAVerticalFlexLayoutTargetLandsAtTheDropPointNotAStaleSourceIndex)
{
    // Regression test for a real, reported bug: buildReparentAction() used to read the dragged
    // view's own bounds() to figure out "where is it right now" - correct for a FreePosition
    // source (whose bounds() really do track the cursor), but wrong for a LinearReorder source
    // (whose bounds() are managed by the *source* row's own FlexLayout the whole time, never the
    // cursor) - the control landed wherever the source row's own layout last put it (e.g. the
    // 3rd slot), not at the real drop point.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* row = new newui::SubView();
    row->setName("row");
    row->setVisible(true);
    row->setBounds(newui::Rect(10, 10, 200, 30));
    row->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Horizontal));
    surface->addChild(row);

    auto* a = new newui::SubView();
    a->setName("a");
    a->setVisible(true);
    a->setDesiredSize(newui::Size(80.0f, 30.0f));
    row->addChild(a);

    auto* target = new newui::SubView();
    target->setName("target");
    target->setVisible(true);
    target->setBounds(newui::Rect(300, 10, 100, 200));
    target->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    surface->addChild(target);

    auto* t0 = new newui::SubView();
    t0->setName("t0");
    t0->setVisible(true);
    t0->setDesiredSize(newui::Size(100.0f, 50.0f));
    target->addChild(t0);

    auto* t1 = new newui::SubView();
    t1->setName("t1");
    t1->setVisible(true);
    t1->setDesiredSize(newui::Size(100.0f, 50.0f));
    target->addChild(t1);

    newui::Rect aRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(a);
    newui::Point startPt(aRootBounds.left() + 5.0f, aRootBounds.top() + 5.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), a);

    // Drop near target's own top edge - above t0's own center - so a should land at index 0.
    newui::Rect targetRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(target);
    newui::Point dropPt(targetRootBounds.left() + 10.0f, targetRootBounds.top() + 5.0f);
    root.onMouseMove(root, dropPt, newui::mbmLeftButton, 0);
    root.onMouseUp(root, dropPt, newui::mbmLeftButton, 0);

    ASSERT_EQ(target->childViews().size(), 3u);
    EXPECT_EQ(target->childViews()[0], a);
    EXPECT_EQ(target->childViews()[1], t0);
    EXPECT_EQ(target->childViews()[2], t1);
}

TEST_F(DesignerEditorFileFixture, DraggingATopLevelControlIntoASiblingContainerReparentsIntoIt)
{
    // Regression test for a real, reported bug: once a control's own parent is rootViewProxy()
    // itself, it becomes rootViewProxy()'s own frontmost child - an ordinary hit-test always
    // re-hit the dragged control itself first (a FreePosition drag's cursor is always inside its
    // own live-tracked bounds), never reaching a sibling container at all, and the old "only
    // hit-test once outside the current parent's own bounds" gate could never fire either, since
    // every sibling sits *within* rootViewProxy()'s own bounds.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 30, 20));  // surface-local
    surface->addChild(control);

    auto* target = new newui::SubView();
    target->setName("target");
    target->setVisible(true);
    target->setBounds(newui::Rect(200, 10, 100, 100));  // well clear of control
    target->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(target);

    newui::Rect controlRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(control);
    newui::Point startPt(controlRootBounds.left() + 5.0f, controlRootBounds.top() + 5.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), control);

    newui::Rect targetRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(target);
    newui::Point dropPt(targetRootBounds.left() + 20.0f, targetRootBounds.top() + 20.0f);
    root.onMouseMove(root, dropPt, newui::mbmLeftButton, 0);
    root.onMouseUp(root, dropPt, newui::mbmLeftButton, 0);

    ASSERT_EQ(target->childViews().size(), 1u);
    EXPECT_EQ(target->childViews()[0], control);
    EXPECT_EQ(control->parent(), target);
    ASSERT_EQ(surface->childViews().size(), 1u);
    EXPECT_EQ(surface->childViews()[0], target);

    editor.undoStack().undo();

    EXPECT_TRUE(target->childViews().empty());
    EXPECT_EQ(control->parent(), surface);
}

TEST_F(DesignerEditorFileFixture, DraggingOutsideAnyContainerFallsBackToRootViewProxyAsTheReparentTarget)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* container = new newui::SubView();
    container->setName("container");
    container->setVisible(true);
    container->setBounds(newui::Rect(10, 10, 60, 60));
    container->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(container);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(5, 5, 20, 20));  // container-local
    container->addChild(control);

    newui::Rect controlRootBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(control);
    newui::Point startPt(controlRootBounds.left() + 5.0f, controlRootBounds.top() + 5.0f);
    root.onMouseDown(root, startPt, newui::mbmLeftButton, newui::kmUndefined);
    ASSERT_EQ(editor.viewDesignerController().primary(), control);

    // Well clear of container's own 60x60 bounds, still inside the surface itself.
    newui::Rect surfaceBounds = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    newui::Point dropPt(surfaceBounds.left() + 300.0f, surfaceBounds.top() + 300.0f);
    root.onMouseMove(root, dropPt, newui::mbmLeftButton, 0);
    root.onMouseUp(root, dropPt, newui::mbmLeftButton, 0);

    EXPECT_TRUE(container->childViews().empty());
    EXPECT_EQ(control->parent(), surface);

    editor.undoStack().undo();

    EXPECT_EQ(control->parent(), container);
    EXPECT_EQ(control->bounds(), newui::Rect(5.0f, 5.0f, 20.0f, 20.0f));
}

TEST(DesignerEditor, OutlineReparentRequestedMovesTheDraggedViewAndIsUndoAware)
{
    // Document Outline's own drag gesture only detects/reports (DocumentOutline::
    // onDropRequested) - DesignerEditor::handleOutlineDropRequested() is what actually
    // performs the real, undo-aware View::setParent() mutation. Fire the delegate directly, same
    // "real public Delegate calls are an approved exception" convention the canvas' own
    // root.onMouseDown()/onMouseMove()/onMouseUp() drag tests already use.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 30, 20));
    surface->addChild(control);

    auto* target = new newui::SubView();
    target->setName("target");
    target->setVisible(true);
    target->setBounds(newui::Rect(200, 10, 100, 100));
    target->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(target);

    CodeToolsVsix::DocumentOutline* outline = editor.workspace()->documentOutlinePane();
    ASSERT_NE(outline, nullptr);
    outline->onDropRequested(*outline, control, target, CodeToolsVsix::DocumentOutlineDropDisposition::Into);

    ASSERT_EQ(target->childViews().size(), 1u);
    EXPECT_EQ(target->childViews()[0], control);
    EXPECT_EQ(control->parent(), target);
    EXPECT_TRUE(surface->childViews().size() == 1u && surface->childViews()[0] == target);

    ASSERT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();

    EXPECT_TRUE(target->childViews().empty());
    EXPECT_EQ(control->parent(), surface);
}

TEST(DesignerEditor, OutlineReparentRequestedIgnoresADropOntoTheDraggedViewsOwnCurrentParent)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 30, 20));
    surface->addChild(control);

    CodeToolsVsix::DocumentOutline* outline = editor.workspace()->documentOutlinePane();
    ASSERT_NE(outline, nullptr);
    outline->onDropRequested(*outline, control, surface, CodeToolsVsix::DocumentOutlineDropDisposition::Into);

    EXPECT_FALSE(editor.undoStack().canUndo());
    EXPECT_EQ(control->parent(), surface);
}

TEST(DesignerEditor, OutlineDropRequestedReordersWithinTheSameParent)
{
    // Same-parent Before/After is a pure reorder, not a reparent - a, b, c share container as
    // their real parent throughout; dropping a After b must land the list as [b, a, c] and be
    // undo-aware, with no parent change at all.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* container = new newui::SubView();
    container->setName("container");
    container->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    surface->addChild(container);

    auto* a = new newui::SubView();
    a->setName("a");
    container->addChild(a);
    auto* b = new newui::SubView();
    b->setName("b");
    container->addChild(b);
    auto* c = new newui::SubView();
    c->setName("c");
    container->addChild(c);

    CodeToolsVsix::DocumentOutline* outline = editor.workspace()->documentOutlinePane();
    ASSERT_NE(outline, nullptr);
    outline->onDropRequested(*outline, a, b, CodeToolsVsix::DocumentOutlineDropDisposition::After);

    ASSERT_EQ(container->childViews().size(), 3u);
    EXPECT_EQ(container->childViews()[0], b);
    EXPECT_EQ(container->childViews()[1], a);
    EXPECT_EQ(container->childViews()[2], c);
    EXPECT_EQ(a->parent(), container);

    ASSERT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();

    ASSERT_EQ(container->childViews().size(), 3u);
    EXPECT_EQ(container->childViews()[0], a);
    EXPECT_EQ(container->childViews()[1], b);
    EXPECT_EQ(container->childViews()[2], c);
}

TEST(DesignerEditor, OutlineDropRequestedBeforeASiblingLandsAtThatSiblingsRealIndex)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* container = new newui::SubView();
    container->setName("container");
    container->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    surface->addChild(container);

    auto* a = new newui::SubView();
    a->setName("a");
    container->addChild(a);
    auto* b = new newui::SubView();
    b->setName("b");
    container->addChild(b);
    auto* c = new newui::SubView();
    c->setName("c");
    container->addChild(c);

    CodeToolsVsix::DocumentOutline* outline = editor.workspace()->documentOutlinePane();
    ASSERT_NE(outline, nullptr);
    // c dropped Before a - moves to the very front.
    outline->onDropRequested(*outline, c, a, CodeToolsVsix::DocumentOutlineDropDisposition::Before);

    ASSERT_EQ(container->childViews().size(), 3u);
    EXPECT_EQ(container->childViews()[0], c);
    EXPECT_EQ(container->childViews()[1], a);
    EXPECT_EQ(container->childViews()[2], b);
}

TEST(DesignerEditor, OutlineDropRequestedIntoOwnParentMovesToTheEndAndIsUndoAware)
{
    // Dropping directly on the parent's own row is now a real gesture (Into, referenceRow ==
    // the dragged view's current parent) rather than a silent no-op - it means "move to the end
    // of this same list", exercised here with a already at the front.
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* container = new newui::SubView();
    container->setName("container");
    container->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    surface->addChild(container);

    auto* a = new newui::SubView();
    a->setName("a");
    container->addChild(a);
    auto* b = new newui::SubView();
    b->setName("b");
    container->addChild(b);

    CodeToolsVsix::DocumentOutline* outline = editor.workspace()->documentOutlinePane();
    ASSERT_NE(outline, nullptr);
    outline->onDropRequested(*outline, a, container, CodeToolsVsix::DocumentOutlineDropDisposition::Into);

    ASSERT_EQ(container->childViews().size(), 2u);
    EXPECT_EQ(container->childViews()[0], b);
    EXPECT_EQ(container->childViews()[1], a);

    ASSERT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();

    ASSERT_EQ(container->childViews().size(), 2u);
    EXPECT_EQ(container->childViews()[0], a);
    EXPECT_EQ(container->childViews()[1], b);
}

TEST(DesignerEditor, OutlineDropRequestedBeforeASiblingInADifferentContainerReparentsAtThatIndex)
{
    // Position-precise cross-container insert - dropping Before a specific row in a *different*
    // container reparents into that row's own real parent, landing exactly at its index, not
    // just appended at the end (the pre-existing Into behavior).
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* source = new newui::SubView();
    source->setName("source");
    source->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(source);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(5, 5, 20, 20));
    source->addChild(control);

    auto* target = new newui::SubView();
    target->setName("target");
    target->setBounds(newui::Rect(200, 10, 100, 100));
    target->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    surface->addChild(target);

    auto* x = new newui::SubView();
    x->setName("x");
    target->addChild(x);
    auto* y = new newui::SubView();
    y->setName("y");
    target->addChild(y);

    CodeToolsVsix::DocumentOutline* outline = editor.workspace()->documentOutlinePane();
    ASSERT_NE(outline, nullptr);
    // control dropped Before y (inside target, a different container than source).
    outline->onDropRequested(*outline, control, y, CodeToolsVsix::DocumentOutlineDropDisposition::Before);

    EXPECT_EQ(control->parent(), target);
    ASSERT_EQ(target->childViews().size(), 3u);
    EXPECT_EQ(target->childViews()[0], x);
    EXPECT_EQ(target->childViews()[1], control);
    EXPECT_EQ(target->childViews()[2], y);
    EXPECT_TRUE(source->childViews().empty());

    ASSERT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();

    EXPECT_EQ(control->parent(), source);
    ASSERT_EQ(source->childViews().size(), 1u);
    EXPECT_EQ(source->childViews()[0], control);
    ASSERT_EQ(target->childViews().size(), 2u);
    EXPECT_EQ(target->childViews()[0], x);
    EXPECT_EQ(target->childViews()[1], y);
}

TEST_F(DesignerEditorFileFixture, LoadFailsForAMissingFile)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring path = filePath();
    EXPECT_FALSE(editor.load(path.c_str(), path.size()));
}

TEST_F(DesignerEditorFileFixture, LoadPopulatesTheRootViewFromARealFrameShapedFile)
{
    writeFile(R"({
        type: "Frame",
        title: "Probe Title",
        rootView: {
            type: "RootView",
            childViews: [
                { type: "SubView", name: "probeChild" },
            ],
        },
    })");

    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    // view hosts only the designer, which holds the Workspace chrome - the loaded document's own tree lives under
    // workspace()->rootViewProxy().
    ASSERT_EQ(view.childViews().size(), 1u);
    EXPECT_EQ(view.childViews()[0], &editor);
    ASSERT_EQ(editor.childViews().size(), 1u);
    EXPECT_EQ(editor.childViews()[0], editor.workspace());

    ASSERT_NE(editor.workspace()->rootViewProxy(), nullptr);
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0]->name(), "probeChild");
    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews()[0]->isDesignTime());
}

TEST_F(DesignerEditorFileFixture, LoadingASecondFileCompletelyReplacesTheFirstDocument)
{
    writeFile(R"({
        type: "Frame",
        title: "First Title",
        rootView: {
            type: "RootView",
            childViews: [
                { type: "SubView", name: "firstA" },
                { type: "SubView", name: "firstB" },
                { type: "SubView", name: "firstC" },
            ],
        },
    })");

    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 3u);
    editor.viewDesignerController().selectExclusive(editor.workspace()->rootViewProxy()->childViews()[2]);

    // Second file: fewer children, no title.
    writeFile(R"({
        type: "Frame",
        rootView: {
            type: "RootView",
            childViews: [
                { type: "SubView", name: "secondOnly" },
            ],
        },
    })");
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0]->name(), "secondOnly");
    EXPECT_EQ(editor.workspace()->frameProxy()->title(), "");
    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);
}

TEST_F(DesignerEditorFileFixture, LoadSizesTheFrameProxyAroundTheFilesRootViewClientSize)
{
    writeFile(R"({
        type: "Frame",
        title: "Sized",
        bounds: { type: "Rect", pos: { type: "Point", x: 0, y: 0 }, size: { type: "Size", width: 380, height: 612 } },
        rootView: {
            type: "RootView", visible: true,
            bounds: { type: "Rect", pos: { type: "Point", x: 0, y: 0 }, size: { type: "Size", width: 380, height: 574 } },
        },
    })");

    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    // Client area (below the mock title bar) matches the file's rootView; the frame adds the bar.
    EXPECT_FLOAT_EQ(editor.workspace()->frameProxy()->bounds().width(), 380.0f);
    EXPECT_FLOAT_EQ(editor.workspace()->frameProxy()->bounds().height(), 574.0f + newui::FrameProxy::kTitleBarHeight);
    EXPECT_FLOAT_EQ(editor.workspace()->rootViewProxy()->bounds().width(), 380.0f);
    EXPECT_FLOAT_EQ(editor.workspace()->rootViewProxy()->bounds().height(), 574.0f);

    // New goes back to the default blank-document size.
    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());
    EXPECT_FLOAT_EQ(editor.workspace()->frameProxy()->bounds().width(), CodeToolsVsix::Workspace::defaultCanvasWidth());
    EXPECT_FLOAT_EQ(editor.workspace()->frameProxy()->bounds().height(), CodeToolsVsix::Workspace::kDefaultCanvasHeight);
}

TEST_F(DesignerEditorFileFixture, LoadingAnUnreadableFileLeavesTheOpenDocumentUntouched)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    editor.workspace()->rootViewProxy()->addChild(new newui::SubView());

    writeFile("{ this is not valid json5 ");
    std::wstring path = filePath();
    EXPECT_FALSE(editor.load(path.c_str(), path.size()));

    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
}

// --- View fragments: a file whose root is one View (Bundle::loadView()/writeView() shape) rather
// than a Frame with a rootView. The designer opens it as the surface's single top-level view and
// saves it back the same way.

namespace
{
    const char* const kFragmentText = R"({
        type: "SubView",
        name: "panel",
        visible: true,
        desiredSize: { type: "Size", width: 200, height: 100 },
        desiredSizeOverride: true,
        childViews: [
            { type: "SubView", name: "inner" },
        ],
    })";

    std::string readWholeFile(const std::string& path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
}

TEST_F(DesignerEditorFileFixture, LoadingAViewFragmentOpensItAsTheSingleTopLevelView)
{
    writeFile(kFragmentText);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    EXPECT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Fragment);
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_EQ(surface->childViews().size(), 1u);
    newui::SubView* panel = surface->childViews()[0];
    EXPECT_EQ(panel->name(), "panel");
    EXPECT_TRUE(panel->isDesignTime());
    ASSERT_EQ(panel->childViews().size(), 1u);
    EXPECT_EQ(panel->childViews()[0]->name(), "inner");

    // The canvas is sized to the fragment (which has no saved bounds - only a desiredSize) plus a
    // 24px margin all round, so effects drawn outside its bounds (its drop shadow) aren't clipped.
    EXPECT_FLOAT_EQ(panel->bounds().left(), 24.0f);
    EXPECT_FLOAT_EQ(panel->bounds().top(), 24.0f);
    EXPECT_FLOAT_EQ(panel->bounds().size().width, 200.0f);
    EXPECT_FLOAT_EQ(editor.workspace()->frameProxy()->bounds().width(), 200.0f + 48.0f);
    EXPECT_FLOAT_EQ(editor.workspace()->frameProxy()->bounds().height(), 100.0f + 48.0f + newui::FrameProxy::kTitleBarHeight);
    EXPECT_EQ(editor.workspace()->frameProxy()->title(), "panel");
}

TEST_F(DesignerEditorFileFixture, SavingAFragmentWritesItBackAsAFragmentNotAFrame)
{
    writeFile(kFragmentText);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_TRUE(editor.save(path.c_str(), path.size()));
    ::DeleteFileA((path_ + ".bak").c_str());

    const std::string saved = readWholeFile(path_);
    EXPECT_EQ(saved.find("rootView"), std::string::npos) << "a fragment must stay a fragment";
    EXPECT_NE(saved.find("panel"), std::string::npos);
    EXPECT_NE(saved.find("inner"), std::string::npos);

    // The design-time canvas margin is not saved: the file's position is (0,0), size unchanged, and the
    // open document is left exactly where it was.
    newui::SubView* onDisk = CodeToolsVsix::DesignerClipboard::create(saved);
    ASSERT_NE(onDisk, nullptr);
    EXPECT_FLOAT_EQ(onDisk->bounds().left(), 0.0f);
    EXPECT_FLOAT_EQ(onDisk->bounds().top(), 0.0f);
    EXPECT_FLOAT_EQ(onDisk->bounds().size().width, 200.0f);
    onDisk->destroy();
    delete onDisk;
    EXPECT_FLOAT_EQ(editor.workspace()->rootViewProxy()->childViews()[0]->bounds().left(), 24.0f);

    // And it opens again the same way.
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    EXPECT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Fragment);
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0]->name(), "panel");
}

TEST_F(DesignerEditorFileFixture, AFragmentThatNoLongerHasExactlyOneTopLevelViewIsSavedAsAFrame)
{
    writeFile(kFragmentText);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    editor.workspace()->rootViewProxy()->addChild(new newui::SubView());   // a second top-level view

    ASSERT_TRUE(editor.save(path.c_str(), path.size()));
    ::DeleteFileA((path_ + ".bak").c_str());

    const std::string saved = readWholeFile(path_);
    EXPECT_NE(saved.find("rootView"), std::string::npos);
    EXPECT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Frame);

    // Nothing of the old fragment's own top-level keys leaked into the Frame document.
    newui::Frame reloaded;
    ASSERT_TRUE(newui::Bundle::instance().loadFrameFromFile(reloaded, path_));
    EXPECT_EQ(reloaded.rootView().childViews().size(), 2u);
}

TEST_F(DesignerEditorFileFixture, SourceTextOfAFragmentIsTheFragmentAndCannotBecomeAFrame)
{
    writeFile(kFragmentText);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    const std::string text = editor.documentText();
    EXPECT_EQ(text.find("rootView"), std::string::npos);

    std::string error;
    ASSERT_TRUE(editor.applyDocumentText(text, &error)) << error;
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0]->name(), "panel");

    EXPECT_FALSE(editor.applyDocumentText(R"({ type: "Frame", rootView: { type: "RootView" } })", &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);   // unchanged
}

TEST_F(DesignerEditorFileFixture, NewAndLoadingAFrameAfterAFragmentGoBackToTheFrameShape)
{
    writeFile(kFragmentText);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Fragment);

    writeFile(R"({ type: "Frame", rootView: { type: "RootView", childViews: [ { type: "SubView", name: "c" } ] } })");
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    EXPECT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Frame);

    writeFile(kFragmentText);
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Fragment);
    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());
    EXPECT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Frame);
    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews().empty());
}

TEST_F(DesignerEditorFileFixture, ADocumentWithNeitherARootViewNorARootTypeStillFailsToLoad)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    editor.workspace()->rootViewProxy()->addChild(new newui::SubView());
    std::wstring path = filePath();

    writeFile(R"({ title: "no root anywhere" })");
    EXPECT_FALSE(editor.load(path.c_str(), path.size()));
    writeFile(R"({ type: "NoSuchViewClass" })");
    EXPECT_FALSE(editor.load(path.c_str(), path.size()));

    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);   // still the old document
}

// The real overlay resources this feature was written for (copied next to the test exe).
TEST_F(DesignerEditorFileFixture, TheFindBarAndGoToLineResourcesOpenAsFragments)
{
    const char* const files[] = { "findbar", "gotoline" };
    const char* const requiredNames[][2] = { { "findbar", "findInput" }, { "gotobox", "gotoInput" } };
    for (int i = 0; i < 2; ++i) {
        const std::filesystem::path resource = std::filesystem::path(newui::Bundle::instance().resourcesDir()) / (std::string(files[i]) + ".newui");
        if (!std::filesystem::exists(resource)) {
            GTEST_SKIP() << resource.string() << " was not copied next to the test binary";
        }
        newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
        TestDesigner testDesigner(view);
        CodeToolsVsix::DesignerView& editor = testDesigner.view();
        const std::wstring path = resource.wstring();
        ASSERT_TRUE(editor.load(path.c_str(), path.size())) << files[i];
        EXPECT_EQ(editor.documentShape(), CodeToolsVsix::DocumentShape::Fragment) << files[i];
        newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
        ASSERT_EQ(surface->childViews().size(), 1u) << files[i];
        EXPECT_EQ(surface->childViews()[0]->name(), requiredNames[i][0]);
        EXPECT_NE(surface->findView(requiredNames[i][1]), nullptr) << requiredNames[i][1];
    }
}

// Real pixels: findbar.newui's `elevation` has to be read into its style and painted as a drop shadow
// *outside* the view's own bounds - visible whenever the parent leaves room around it.
TEST_F(DesignerEditorFileFixture, TheFindBarsElevationPaintsARealDropShadowOutsideItsBounds)
{
    const std::filesystem::path resource = std::filesystem::path(newui::Bundle::instance().resourcesDir()) / "findbar.newui";
    if (!std::filesystem::exists(resource)) {
        GTEST_SKIP() << resource.string() << " was not copied next to the test binary";
    }
    const std::string text = readWholeFile(resource.string());

    auto shadowAlphaRightOfTheBar = [&text](bool keepElevation, float& elevationRead) {
        newui::SubView* bar = CodeToolsVsix::DesignerClipboard::create(text);
        EXPECT_NE(bar, nullptr);
        if (bar == nullptr) {
            return 0u;
        }
        elevationRead = bar->style().elevation();
        if (!keepElevation) {
            bar->style().setElevation(0.0f);
        }
        newui::SubView host;
        host.setBounds(newui::Rect(0, 0, 500, 220));
        bar->setBounds(newui::Rect(24, 24, 420, 118));
        host.addChild(bar);

        BLImage image(500, 220, BL_FORMAT_PRGB32);
        {
            BLContext ctx(image);
            ctx.clear_all();
            host.paintChildren(ctx);
            ctx.end();
        }
        BLImageData data{};
        EXPECT_EQ(image.get_data(&data), BL_SUCCESS);
        // 6 px right of the bar's right edge (444), mid-height: only a shadow can have painted there.
        const auto* row = static_cast<const std::uint8_t*>(data.pixel_data) + (24 + 60) * data.stride;
        const std::uint32_t alpha = reinterpret_cast<const std::uint32_t*>(row)[444 + 6] >> 24;
        host.removeChild(bar);
        bar->destroy();
        delete bar;
        return alpha;
    };

    float elevation = 0.0f;
    EXPECT_GT(shadowAlphaRightOfTheBar(true, elevation), 0u) << "elevation " << elevation << " painted no shadow";
    EXPECT_FLOAT_EQ(elevation, 32.0f);
    float ignored = 0.0f;
    EXPECT_EQ(shadowAlphaRightOfTheBar(false, ignored), 0u) << "the control (elevation 0) must paint nothing there";
}

TEST_F(DesignerEditorFileFixture, LoadAdoptsThePathAndLeavesTheDocumentCleanThenNewResetsBoth)
{
    writeFile(R"({ type: "Frame", rootView: { type: "RootView", childViews: [ { type: "SubView", name: "c" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    EXPECT_EQ(editor.document().filePath(), path_);
    EXPECT_FALSE(editor.isDirty());

    editor.markDirty();
    EXPECT_TRUE(editor.isDirty());
    EXPECT_TRUE(editor.document().isModified());

    // Dirty, so New prompts - answer Discard (the default prompt is a blocking message box).
    editor.documentController().setUnsavedChangesHandler([](newui::Document&) {
        return newui::UnsavedChangesChoice::Discard;
    });
    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());
    EXPECT_FALSE(editor.document().hasFilePath());
    EXPECT_FALSE(editor.isDirty());
}

TEST_F(DesignerEditorFileFixture, NewOverAModifiedDocumentKeepsItWhenTheUserCancels)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    int prompts = 0;
    editor.documentController().setUnsavedChangesHandler([&](newui::Document&) {
        ++prompts;
        return newui::UnsavedChangesChoice::Cancel;
    });
    editor.workspace()->rootViewProxy()->addChild(new newui::SubView());
    editor.markDirty();

    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());

    EXPECT_EQ(prompts, 1);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_TRUE(editor.isDirty());
}

TEST_F(DesignerEditorFileFixture, NewOverAModifiedDocumentClearsItWhenTheUserDiscards)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    editor.documentController().setUnsavedChangesHandler([](newui::Document&) {
        return newui::UnsavedChangesChoice::Discard;
    });
    editor.workspace()->rootViewProxy()->addChild(new newui::SubView());
    editor.markDirty();

    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());

    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews().empty());
    EXPECT_FALSE(editor.isDirty());
    EXPECT_FALSE(editor.document().hasFilePath());
}

TEST_F(DesignerEditorFileFixture, NewOverAModifiedDocumentSavesFirstWhenTheUserChoosesSave)
{
    writeFile(R"({ type: "Frame", rootView: { type: "RootView" } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    editor.workspace()->rootViewProxy()->addChild(new newui::SubView());
    editor.markDirty();
    editor.documentController().setUnsavedChangesHandler([](newui::Document&) {
        return newui::UnsavedChangesChoice::Save;
    });

    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());

    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews().empty());
    newui::Frame reloaded;
    ASSERT_TRUE(newui::Bundle::instance().loadFrameFromFile(reloaded, path_));
    EXPECT_EQ(reloaded.rootView().childViews().size(), 1u);  // the child added before New was saved
}

TEST_F(DesignerEditorFileFixture, FirstSaveOverAnExistingFileKeepsTheOriginalAsABakCopy)
{
    const std::string original = R"(// hand-written header comment
{ type: "Frame", rootView: { type: "RootView" } })";
    writeFile(original);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_TRUE(editor.save(path.c_str(), path.size()));

    std::ifstream bak(path_ + ".bak", std::ios::binary);
    ASSERT_TRUE(bak.is_open());
    std::string bakText((std::istreambuf_iterator<char>(bak)), std::istreambuf_iterator<char>());
    bak.close();
    EXPECT_EQ(bakText, original);
    ::DeleteFileA((path_ + ".bak").c_str());
}

TEST_F(DesignerEditorFileFixture, SaveFailsWhenTheContainingDirectoryDoesNotExist)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    std::wstring badPath = L"C:\\SomewhereThatDoesNotExist12345\\DesignerEditorProbe.newui";
    EXPECT_FALSE(editor.save(badPath.c_str(), badPath.size()));
}

TEST_F(DesignerEditorFileFixture, SavePreservesTitleAndBoundsWhileReplacingRootView)
{
    // Seed a real Frame-shaped file, same as the load test above.
    writeFile(R"({
        title: "Original Title",
        bounds: { type: "Rect", pos: { type: "Point", x: 1, y: 2 }, size: { type: "Size", width: 300, height: 200 } },
        rootView: {
            type: "RootView",
            childViews: [
                { type: "SubView", name: "oldChild" },
            ],
        },
    })");

    // The file opened, its tree then edited (the title is the designer's own, read on load).
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    while (!surface->childViews().empty()) {
        newui::SubView* old = surface->childViews().front();
        surface->removeChild(old);
        old->free();
    }
    newui::SubView* newChild = new newui::SubView();
    newChild->setName("editedChild");
    surface->addChild(newChild);

    ASSERT_TRUE(editor.save(path.c_str(), path.size()));

    newui::Frame reloaded;
    ASSERT_TRUE(newui::Bundle::instance().loadFrameFromFile(reloaded, path_));

    EXPECT_EQ(reloaded.getTitle(), "Original Title");
    EXPECT_EQ(reloaded.getBounds(), newui::Rect(1, 2, 300, 200));
    ASSERT_EQ(reloaded.rootView().childViews().size(), 1u);
    EXPECT_EQ(reloaded.rootView().childViews()[0]->name(), "editedChild");
}

// The controller is a component of the root view like any other: an entry of its "components" whose class the
// Designer doesn't have (a newui::ComponentProxy keeps it). Its header is found from its class.
namespace {
    std::string readAll(const std::string& path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    // Answers the Designer's "where is this class" with header, as the IDE does from its index.
    void answerClassHeader(CodeToolsVsix::DesignerView& editor, const std::string& header)
    {
        editor.onFindClassHeader.add([header](CodeToolsVsix::DesignerView&, const std::string&, const std::string&,
                                              std::string& out) {
            out = header;
            return newui::SyncReturn::Handled;
        });
    }

    const char* kWithController = R"({ title: "T", rootView: { type: "RootView",
        components: [ { type: "SaveDialogController", name: "saveDialogController" } ] } })";

    std::size_t occurrences(const std::string& text, const std::string& what)
    {
        std::size_t n = 0;
        for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) {
            ++n;
        }
        return n;
    }
}

TEST_F(DesignerEditorFileFixture, TheControllerIsTheRootsComponentOfTheApplicationsClass)
{
    writeFile(kWithController);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    EXPECT_FALSE(editor.controllerRef()) << "a blank document has none";

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    const std::optional<CodeToolsVsix::ControllerRef> controller = editor.controllerRef();
    ASSERT_TRUE(controller);
    EXPECT_EQ(controller->className, "SaveDialogController");
    EXPECT_EQ(controller->name, "saveDialogController");
    EXPECT_EQ(controller->header, "SaveDialogController.h") << "no index here: <class>.h beside the document";
    EXPECT_EQ(controller->descriptorPrefix(), "saveDialogController@SaveDialogController.");
    EXPECT_EQ(editor.workspace()->componentTray()->shown().size(), 1u) << "it shows in the tray";

    writeFile(R"({ title: "Other", rootView: { type: "RootView" } })");
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    EXPECT_FALSE(editor.controllerRef());
}

// Which component is the controller: the one recorded delegates name; else a RootController; else the application's
// own class when it is the only one; else none, and a problem names the candidates.
namespace {
    std::string loadedControllerName(CodeToolsVsix::DesignerView& editor, const std::wstring& path)
    {
        EXPECT_TRUE(editor.load(path.c_str(), path.size()));
        const std::optional<CodeToolsVsix::ControllerRef> controller = editor.controllerRef();
        return controller ? controller->name : std::string();
    }
}

TEST_F(DesignerEditorFileFixture, TheControllerIsTheComponentTheDelegatesName)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView",
        components: [ { type: "TodoModel", name: "todoModel" }, { type: "FormController", name: "formController" } ],
        childViews: [ { type: "Button", name: "ok", delegates: { onClick: ["formController@FormController.onOk"] } } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    EXPECT_EQ(loadedControllerName(testDesigner.view(), filePath()), "formController")
        << "the model listed first is not the controller";
}

TEST_F(DesignerEditorFileFixture, WithNoDelegatesARootControllerIsTheController)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView",
        components: [ { type: "TodoModel", name: "todoModel" }, { type: "RootController", name: "rootController" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    EXPECT_EQ(loadedControllerName(testDesigner.view(), filePath()), "rootController");
}

TEST_F(DesignerEditorFileFixture, TheOnlyComponentOfAnApplicationClassIsTheController)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView",
        components: [ { type: "FormController", name: "formController" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    EXPECT_EQ(loadedControllerName(testDesigner.view(), filePath()), "formController");
}

TEST_F(DesignerEditorFileFixture, TwoThatCouldEachBeTheControllerAreAProblemNotAGuess)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView",
        components: [ { type: "TodoModel", name: "todoModel" }, { type: "FormController", name: "formController" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    EXPECT_EQ(loadedControllerName(editor, filePath()), "");
    ASSERT_EQ(editor.controllerIssues().size(), 1u);
    const std::string& message = editor.controllerIssues()[0].message;
    EXPECT_NE(message.find("todoModel (TodoModel)"), std::string::npos) << message;
    EXPECT_NE(message.find("formController (FormController)"), std::string::npos) << message;

    // Two delegates naming two different components: still no guess.
    writeFile(R"({ title: "T", rootView: { type: "RootView",
        components: [ { type: "AController", name: "a" }, { type: "BController", name: "b" } ],
        childViews: [ { type: "Button", name: "x", delegates: { onClick: ["a@AController.onX", "b@BController.onX"] } } ] } })");
    EXPECT_EQ(loadedControllerName(editor, filePath()), "");
    EXPECT_EQ(editor.controllerIssues().size(), 1u);

    writeFile(kWithController);
    EXPECT_EQ(loadedControllerName(editor, filePath()), "saveDialogController");
    EXPECT_TRUE(editor.controllerIssues().empty()) << "the problem goes once it is clear";
}

// A file from before the controller was a component converts when it opens: one undoable step that adds the component,
// renames "this@" descriptors to it and drops the old key, leaving the rest of the file as it was.
TEST_F(DesignerEditorFileFixture, AnOldFormatFileIsConvertedAsOneUndoableStep)
{
    const std::string old =
        "{\n"
        "    // the dialog\n"
        "    title: \"T\",\n"
        "    controller: { class: \"SaveDialogController\", header: \"dialogs/SaveDialogController.h\" },\n"
        "    rootView: { type: \"RootView\",\n"
        "      childViews: [\n"
        "        { type: \"Button\", name: \"saveButton\",\n"
        "          delegates: { onClick: [\"this@SaveDialogController.onSaveButtonClick\"] } },\n"
        "    ] },\n"
        "}\n";
    writeFile(old);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    const std::optional<CodeToolsVsix::ControllerRef> controller = editor.controllerRef();
    ASSERT_TRUE(controller);
    EXPECT_EQ(controller->className, "SaveDialogController");
    EXPECT_EQ(controller->name, "saveDialogController");
    EXPECT_EQ(controller->header, "dialogs/SaveDialogController.h") << "the old key's header is kept";
    EXPECT_TRUE(editor.isDirty()) << "converted, not yet saved";
    EXPECT_EQ(editor.delegateStatusMessage(), "Converted from the old controller format; undo to keep it as it was");
    EXPECT_TRUE(editor.undoStack().canUndo());

    std::string text = editor.documentText();
    EXPECT_EQ(occurrences(text, "controller:"), 0u) << text;
    EXPECT_EQ(occurrences(text, "this@"), 0u) << text;
    EXPECT_EQ(occurrences(text, "\"saveDialogController@SaveDialogController.onSaveButtonClick\""), 1u) << text;
    EXPECT_EQ(occurrences(text, "type: \"SaveDialogController\""), 1u) << text;
    EXPECT_EQ(occurrences(text, "// the dialog"), 1u) << "comments stay" << text;

    editor.undoStack().undo();
    EXPECT_FALSE(editor.controllerRef());
    EXPECT_FALSE(editor.undoStack().canUndo()) << "it was the only step";
    text = editor.documentText();
    EXPECT_EQ(occurrences(text, "controller: { class: \"SaveDialogController\""), 1u) << text;
    EXPECT_EQ(occurrences(text, "\"this@SaveDialogController.onSaveButtonClick\""), 1u) << text;

    editor.undoStack().redo();
    ASSERT_TRUE(editor.save(path.c_str(), path.size()));
    const std::string saved = readAll(path_);
    EXPECT_EQ(occurrences(saved, "controller:"), 0u) << saved;
    EXPECT_EQ(occurrences(saved, "name: \"saveDialogController\""), 1u) << saved;
    EXPECT_EQ(occurrences(saved, "// the dialog"), 1u) << "Save keeps the comments" << saved;
}

// The old key comes out byte for byte: its line, nothing else.
TEST(LegacyControllerKey, RemovingTheKeyLeavesTheRestOfTheFileAsItWas)
{
    const std::string before =
        "{\r\n  title: \"T\", // keep\r\n  controller: { class: \"C\", header: \"C.h\" },\r\n  rootView: { type: \"RootView\" },\r\n}\r\n";
    CodeToolsVsix::LegacyControllerKey key;
    ASSERT_TRUE(CodeToolsVsix::readLegacyControllerKey(before, key));
    EXPECT_EQ(key.className, "C");
    EXPECT_EQ(key.header, "C.h");
    EXPECT_EQ(CodeToolsVsix::withoutLegacyControllerKey(before),
              "{\r\n  title: \"T\", // keep\r\n  rootView: { type: \"RootView\" },\r\n}\r\n");

    const std::string inline_ = "{ title: \"T\", controller: { class: \"C\" }, rootView: {} }";
    EXPECT_EQ(CodeToolsVsix::withoutLegacyControllerKey(inline_), "{ title: \"T\", rootView: {} }");

    const std::string none = "{ title: \"T\", rootView: {} }";
    EXPECT_FALSE(CodeToolsVsix::readLegacyControllerKey(none, key));
    EXPECT_EQ(CodeToolsVsix::withoutLegacyControllerKey(none), none);
}

TEST_F(DesignerEditorFileFixture, SaveWritesTheControllerBackAsTheComponentItIs)
{
    writeFile(kWithController);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    newui::SubView* child = new newui::SubView();
    child->setName("edited");
    editor.workspace()->rootViewProxy()->addChild(child);
    ASSERT_TRUE(editor.save(path.c_str(), path.size()));

    const std::string saved = readAll(path_);
    EXPECT_EQ(occurrences(saved, "type: \"SaveDialogController\""), 1u) << saved;
    EXPECT_EQ(occurrences(saved, "name: \"saveDialogController\""), 1u) << saved;
    EXPECT_EQ(occurrences(saved, "ComponentProxy"), 0u) << saved;
    EXPECT_EQ(occurrences(saved, "controller:"), 0u) << "no key of its own" << saved;
}

TEST_F(DesignerEditorFileFixture, TheHostSaysWhereTheControllersClassIs)
{
    writeFile(kWithController);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::string asked;
    std::string askedFor;
    editor.onFindClassHeader.add([&asked, &askedFor](CodeToolsVsix::DesignerView&, const std::string& documentPath,
                                                     const std::string& className, std::string& header) {
        asked = className;
        askedFor = documentPath;
        header = "include/app/SaveDialogController.h";
        return newui::SyncReturn::Handled;
    });
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_TRUE(editor.controllerRef());
    EXPECT_EQ(editor.controllerRef()->header, "include/app/SaveDialogController.h");
    EXPECT_EQ(asked, "SaveDialogController");
    EXPECT_EQ(askedFor, newui::wideToUtf8(path)) << "the document, so the host can prefer a header near it";
}

TEST_F(DesignerEditorFileFixture, CreatingAControllerAddsItsComponentAsAnUndoableStep)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView" } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    const std::string header = dir_ + "\\MyOwnController.hpp";
    ::DeleteFileA(header.c_str());

    ASSERT_EQ(editor.createController("MyOwnController", "MyOwnController.hpp"), CodeToolsVsix::CreateControllerStatus::Created);
    const std::optional<CodeToolsVsix::ControllerRef> controller = editor.controllerRef();
    ASSERT_TRUE(controller);
    EXPECT_EQ(controller->className, "MyOwnController");
    EXPECT_EQ(controller->name, "myOwnController");
    EXPECT_EQ(controller->header, "MyOwnController.hpp") << "the header it was created in";
    const std::string text = editor.documentText();
    EXPECT_EQ(occurrences(text, "type: \"MyOwnController\""), 1u) << text;
    EXPECT_NE(readAll(header).find("MyOwnController() = default;"), std::string::npos) << "what the loader makes it with";

    ASSERT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();
    EXPECT_FALSE(editor.controllerRef());
    editor.undoStack().redo();
    EXPECT_TRUE(editor.controllerRef());
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, AControllerWrittenInSourceIsTheControllerAndDeletingItRemovesIt)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::string error;
    ASSERT_TRUE(editor.applyDocumentText(kWithController, &error)) << error;
    ASSERT_TRUE(editor.controllerRef());
    EXPECT_EQ(editor.controllerRef()->className, "SaveDialogController");

    ASSERT_TRUE(editor.applyDocumentText(R"({ rootView: { type: "RootView" } })", &error)) << error;
    EXPECT_FALSE(editor.controllerRef());
    editor.undoStack().undo();
    EXPECT_TRUE(editor.controllerRef()) << "a Source edit is undone like any other";
}

// Recorded delegate bindings (a control's "delegates" block) are checked against the controller's
// header on every load. No run loop exists in unit tests, so the check runs inline.
namespace {
    // A controller that compiles on its own (a stand-in newui with the same Delegate::add shape).
    const char* kBindingHeader =
        "namespace newui {\n"
        "enum class SyncReturn { Handled, Ignored };\n"
        "template<typename S, typename... A> struct Delegate {\n"
        "    template<typename T> void add(T* i, SyncReturn (T::*m)(S&, A...)) {}\n"
        "};\n"
        "struct Control { Delegate<Control> onClick; };\n"
        "struct Button : Control {};\n"
        "class Component { protected: virtual bool internal_init() { return true; } };\n"
        "class RootController : public Component {};\n"
        "}\n"
        "class SaveDialogController : public newui::RootController {\n"
        "protected:\n"
        "    bool internal_init() override {\n"
        "        if (!newui::Component::internal_init()) { return false; }\n"
        "        saveButton_->onClick.add(this, &SaveDialogController::onSaveButtonClick);\n"
        "        return true;\n"
        "    }\n"
        "private:\n"
        "    newui::SyncReturn onSaveButtonClick(newui::Control& sender) { return newui::SyncReturn::Handled; }\n"
        "    newui::Button* saveButton_ = nullptr;\n"
        "};\n";

    const char* kBoundDocument = R"({
        title: "T",
        rootView: { type: "RootView",
          components: [ { type: "SaveDialogController", name: "saveDialogController" } ],
          childViews: [
            { type: "Button", name: "saveButton",
              delegates: { onClick: ["saveDialogController@SaveDialogController.onSaveButtonClick"] } },
        ] },
    })";
}

TEST_F(DesignerEditorFileFixture, LoadChecksTheRecordedBindingsAgainstTheControllersHeader)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << kBindingHeader; }
    writeFile(kBoundDocument);

    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    int fired = 0;
    editor.onBindingsVerified.add([&fired](CodeToolsVsix::DesignerView&) { ++fired; return newui::SyncReturn::Handled; });

    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_EQ(editor.bindingChecks().size(), 1u);
    const CodeToolsVsix::VerifiedBinding& check = editor.bindingChecks()[0];
    EXPECT_EQ(check.viewName, "saveButton");
    EXPECT_EQ(check.delegate, "onClick");
    EXPECT_EQ(check.descriptor, "saveDialogController@SaveDialogController.onSaveButtonClick");
    EXPECT_EQ(check.check.status, cpptools::BindingStatus::Ok) << check.check.detail;
    EXPECT_GE(fired, 1);
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, ADeletedHandlerIsFoundWhenTheBindingsAreRecheckedAgainstTheEditedHeader)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_EQ(editor.bindingChecks().at(0).check.status, cpptools::BindingStatus::Ok);

    // The handler is renamed in code.
    std::string edited = kBindingHeader;
    const std::size_t at = edited.find("onSaveButtonClick(newui::Control& sender)");
    ASSERT_NE(at, std::string::npos);
    edited.replace(at, std::string("onSaveButtonClick").size(), "onRenamedHandler");
    { std::ofstream(header, std::ios::binary | std::ios::trunc) << edited; }

    editor.verifyControllerBindings();
    ASSERT_EQ(editor.bindingChecks().size(), 1u);
    EXPECT_EQ(editor.bindingChecks()[0].check.status, cpptools::BindingStatus::MethodMissing)
        << editor.bindingChecks()[0].check.detail;   // the descriptor still names the old method
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, AnErrorInTheControllersHeaderShowsInTheStatusBarWithoutTouchingTheBindings)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << "#include <bojangle>\n" << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_FALSE(editor.controllerIssues().empty());
    EXPECT_NE(editor.controllerIssues()[0].message.find("bojangle"), std::string::npos)
        << editor.controllerIssues()[0].message;
    EXPECT_EQ(editor.controllerIssues()[0].location.line, 1u);

    newui::Label* label = editor.workspace()->issuesLabel();
    ASSERT_NE(label, nullptr);
    EXPECT_TRUE(label->isVisible());
    EXPECT_EQ(label->text(), std::to_string(editor.controllerIssues().size()) +
                                 (editor.controllerIssues().size() == 1 ? " problem" : " problems"));
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, TheProblemsItemSitsInsideTheStatusBarAtItsRightEndOnceItAppears)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << "#include <bojangle>\n" << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    view.setBounds(newui::Rect(0, 0, 1000, 700));
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.controllerIssues().empty());

    const newui::Rect bar = editor.workspace()->statusBar()->bounds();
    const newui::Rect item = editor.workspace()->issuesLabel()->bounds();
    EXPECT_GT(item.width(), 0.0f);
    EXPECT_GT(item.height(), 0.0f);
    EXPECT_LE(item.right(), bar.width()) << "item " << item.left() << ".." << item.right() << " bar " << bar.width();
    EXPECT_GT(item.left(), bar.width() * 0.5f) << "should be at the right end, not the left";
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, OpeningAProblemHandsTheHeadersPathAndPositionToTheHost)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << "#include <bojangle>\n" << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.controllerIssues().empty());

    std::wstring openedPath;
    std::size_t openedLine = 0;
    std::size_t openedColumn = 0;
    answerOpenLocation(editor, [&](const std::wstring& p, std::size_t line, std::size_t column) {
        openedPath = p;
        openedLine = line;
        openedColumn = column;
        return true;
    });
    editor.openIssue(0);

    EXPECT_EQ(std::filesystem::path(openedPath).filename().wstring(), L"SaveDialogController.h");
    EXPECT_EQ(std::filesystem::path(openedPath).parent_path(), std::filesystem::path(path).parent_path());
    EXPECT_EQ(openedLine, 1u);
    EXPECT_EQ(openedColumn, 10u);   // the '<' of <bojangle>
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, TheHostGetsAUtf16ColumnWhenMultiByteCharactersComeBeforeTheProblem)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    // The comment's e-acute is two UTF-8 bytes but one UTF-16 unit, so clang's byte column is one too big.
    { std::ofstream(header, std::ios::binary) << "/*\xC3\xA9*/ #include <bojangle>\n" << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.controllerIssues().empty());
    const cpptools::Diagnostic& issue = editor.controllerIssues()[0];
    ASSERT_EQ(issue.location.line, 1u);

    std::size_t openedColumn = 0;
    answerOpenLocation(editor, [&](const std::wstring&, std::size_t, std::size_t column) {
        openedColumn = column;
        return true;
    });
    editor.openIssue(0);

    EXPECT_EQ(openedColumn + 1, issue.location.column);
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, WithNoHostToOpenItOpeningAProblemSaysWhereItIs)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << "#include <bojangle>\n" << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.controllerIssues().empty());

    editor.openIssue(0);
    EXPECT_NE(editor.delegateStatusMessage().find("SaveDialogController.h:1:10"), std::string::npos)
        << editor.delegateStatusMessage();

    answerOpenLocation(editor, [](const std::wstring&, std::size_t, std::size_t) { return false; });
    editor.openIssue(0);   // a host that can't open it falls back the same way
    EXPECT_NE(editor.delegateStatusMessage().find("SaveDialogController.h:1:10"), std::string::npos);

    editor.openIssue(99);  // out of range changes nothing
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, FixingTheHeaderClearsTheStatusBarItem)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << "#include <bojangle>\n" << kBindingHeader; }
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.controllerIssues().empty());

    { std::ofstream(header, std::ios::binary | std::ios::trunc) << kBindingHeader; }
    editor.verifyControllerBindings();
    EXPECT_TRUE(editor.controllerIssues().empty());
    EXPECT_FALSE(editor.workspace()->issuesLabel()->isVisible());
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, AControllerWhoseHeaderIsMissingCannotBeVerified)
{
    writeFile(kBoundDocument);   // no SaveDialogController.h beside it
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_EQ(editor.bindingChecks().size(), 1u);
    EXPECT_EQ(editor.bindingChecks()[0].check.status, cpptools::BindingStatus::CannotVerify);
    EXPECT_NE(editor.bindingChecks()[0].check.detail.find("SaveDialogController.h"), std::string::npos);
}

namespace
{
    // The paths paths::CheckedPath asks the filesystem about while it lives.
    class HeaderTouches
    {
    public:
        HeaderTouches()
        {
            std::lock_guard<std::mutex> lock(mutex());
            seen().clear();
            previous_ = paths::setTouchObserver(&record);
        }
        ~HeaderTouches() { paths::setTouchObserver(previous_); }

        // Touched paths that are not on a drive letter (\\server, \\?\UNC, ...).
        std::vector<std::wstring> remote() const
        {
            std::lock_guard<std::mutex> lock(mutex());
            std::vector<std::wstring> out;
            for (const std::wstring& p : seen()) {
                if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') {
                    out.push_back(p);
                }
            }
            return out;
        }

    private:
        static std::mutex& mutex() { static std::mutex m; return m; }
        static std::vector<std::wstring>& seen() { static std::vector<std::wstring> v; return v; }
        static void record(const std::wstring& path)
        {
            std::lock_guard<std::mutex> lock(mutex());
            seen().push_back(path);
        }

        paths::TouchObserver previous_ = nullptr;
    };
}

// A controller header on a share is never read, written or opened: reading it would send the user's sign-in to that
// host. The Designer says so as a problem, and wiring and creating refuse.
TEST_F(DesignerEditorFileFixture, AControllerHeaderOnAShareIsNeverTouched)
{
    HeaderTouches touches;
    writeFile(R"({
        title: "T",
        rootView: { type: "RootView",
          components: [ { type: "SaveDialogController", name: "saveDialogController" } ],
          childViews: [
            { type: "Button", name: "saveButton",
              delegates: { onClick: ["saveDialogController@SaveDialogController.onSaveButtonClick"] } },
        ] },
    })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    answerClassHeader(editor, "\\\\127.0.0.1\\x\\c.h");   // where the host says the class is
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    ASSERT_EQ(editor.controllerIssues().size(), 1u);
    EXPECT_NE(editor.controllerIssues()[0].message.find("the controller header is not on this computer"), std::string::npos)
        << editor.controllerIssues()[0].message;
    EXPECT_TRUE(editor.workspace()->issuesLabel()->isVisible());
    ASSERT_EQ(editor.bindingChecks().size(), 1u);
    EXPECT_EQ(editor.bindingChecks()[0].check.status, cpptools::BindingStatus::CannotVerify);
    EXPECT_NE(editor.bindingChecks()[0].check.detail.find("not on this computer"), std::string::npos)
        << editor.bindingChecks()[0].check.detail;

    newui::Button* button = nullptr;
    for (newui::SubView* child : editor.workspace()->rootViewProxy()->childViews()) {
        button = dynamic_cast<newui::Button*>(child);
    }
    ASSERT_NE(button, nullptr);
    EXPECT_TRUE(editor.reusableHandlers(*button, "onClick").empty());
    CodeToolsVsix::WireResult wired;
    bool called = false;
    editor.wireDelegate(*button, "onClick", "onOther", [&](CodeToolsVsix::WireResult r) { wired = std::move(r); called = true; });
    ASSERT_TRUE(called);
    EXPECT_EQ(wired.status, CodeToolsVsix::WireStatus::HeaderNotLocal);
    EXPECT_EQ(editor.createController("OtherController", "\\\\127.0.0.1\\x\\d.h"), CodeToolsVsix::CreateControllerStatus::NotLocal);
    EXPECT_FALSE(CodeToolsVsix::checkNewController(std::filesystem::path(path), "OtherController", "\\\\127.0.0.1\\x\\d.h").ok);

    EXPECT_TRUE(touches.remote().empty()) << newui::wideToUtf8(touches.remote().front());
}

TEST_F(DesignerEditorFileFixture, WithoutAControllerThereIsNothingToCheck)
{
    writeFile(R"({ rootView: { type: "RootView", childViews: [
        { type: "Button", name: "saveButton", delegates: { onClick: ["saveDialogController@SaveDialogController.onSaveButtonClick"] } } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    EXPECT_TRUE(editor.bindingChecks().empty());
}

TEST_F(DesignerEditorFileFixture, ARecordedBindingSurvivesLoadAndSave)
{
    writeFile(kBoundDocument);
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_TRUE(editor.save(path.c_str(), path.size()));

    // This is what used to be lost on every designer save: the binding, kept through load and save.
    const std::string saved = readAll(path_);
    EXPECT_NE(saved.find("saveDialogController@SaveDialogController.onSaveButtonClick"), std::string::npos) << saved;
    EXPECT_NE(saved.find("type: \"SaveDialogController\""), std::string::npos) << "and the controller" << saved;
}

namespace {
    // Like kBindingHeader above but with nothing wired yet.
    const char* kBindingHeaderNoWiring =
        "namespace newui {\n"
        "enum class SyncReturn { Handled, Ignored };\n"
        "template<typename S, typename... A> struct Delegate {\n"
        "    template<typename T> void add(T* i, SyncReturn (T::*m)(S&, A...)) {}\n"
        "};\n"
        "struct Control { Delegate<Control> onClick; };\n"
        "struct Button : Control {};\n"
        "class Component { protected: virtual bool internal_init() { return true; } };\n"
        "class RootController : public Component {};\n"
        "}\n"
        "class SaveDialogController : public newui::RootController {\n"
        "public:\n"
        "    using RootController::RootController;\n"
        "};\n";
}

// The whole "wire this event" loop through the editor: adopt/create the controller, wire, save, reload in
// a fresh editor and have the recorded binding still verify against the (edited) header.
TEST_F(DesignerEditorFileFixture, WiringAnEventThroughTheEditorSurvivesSaveAndReload)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << kBindingHeaderNoWiring; }
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");

    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.controllerRef());

    // Step 0: the header is already there and defines the class, so it is adopted, not rewritten.
    ASSERT_EQ(editor.createController("SaveDialogController", "SaveDialogController.h"),
              CodeToolsVsix::CreateControllerStatus::Adopted);
    ASSERT_TRUE(editor.controllerRef());

    newui::Button* button = nullptr;
    for (newui::SubView* child : editor.workspace()->rootViewProxy()->childViews()) {
        button = dynamic_cast<newui::Button*>(child);
    }
    ASSERT_NE(button, nullptr);

    CodeToolsVsix::WireResult wired;
    bool called = false;
    editor.wireDelegate(*button, "onClick", "", [&](CodeToolsVsix::WireResult r) { wired = std::move(r); called = true; });
    ASSERT_TRUE(called);
    ASSERT_EQ(wired.status, CodeToolsVsix::WireStatus::Ok);
    EXPECT_EQ(wired.descriptor, "saveDialogController@SaveDialogController.onSaveButtonClick");
    EXPECT_TRUE(editor.document().isModified());
    ASSERT_EQ(editor.bindingChecks().size(), 1u);
    EXPECT_EQ(editor.bindingChecks()[0].check.status, cpptools::BindingStatus::Ok) << editor.bindingChecks()[0].check.detail;

    ASSERT_TRUE(editor.save(path.c_str(), path.size()));

    // A fresh editor reads the mapping and the controller reference back, and it still verifies.
    newui::RootView view2(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot2");
    TestDesigner testReopened(view2);
    CodeToolsVsix::DesignerView& reopened = testReopened.view();
    ASSERT_TRUE(reopened.load(path.c_str(), path.size()));
    ASSERT_TRUE(reopened.controllerRef());
    EXPECT_EQ(reopened.controllerRef()->className, "SaveDialogController");
    ASSERT_EQ(reopened.bindingChecks().size(), 1u);
    EXPECT_EQ(reopened.bindingChecks()[0].descriptor, "saveDialogController@SaveDialogController.onSaveButtonClick");
    EXPECT_EQ(reopened.bindingChecks()[0].check.status, cpptools::BindingStatus::Ok) << reopened.bindingChecks()[0].check.detail;
    ::DeleteFileA(header.c_str());
}

namespace {
    // kBindingHeaderNoWiring plus a model, for wiring a tray component's event.
    const char* kBindingHeaderWithModel =
        "namespace newui {\n"
        "enum class SyncReturn { Handled, Ignored };\n"
        "template<typename S, typename... A> struct Delegate {\n"
        "    template<typename T> void add(T* i, SyncReturn (T::*m)(S&, A...)) {}\n"
        "};\n"
        "struct Model { Delegate<Model> onChanged; };\n"
        "struct StringListModel : Model {};\n"
        "class Component { protected: virtual bool internal_init() { return true; } };\n"
        "class RootController : public Component {};\n"
        "}\n"
        "class SaveDialogController : public newui::RootController {\n"
        "public:\n"
        "    using RootController::RootController;\n"
        "};\n";
}

// A tray model's event wires like a control's: the controller gets a field named after it (RootController binds it to
// the root's component of that name) and the .add() line; the binding is recorded on the model, saved, read back and
// verified. (Real gap: every Delegates-row action only accepted a SubView, so clicking one on a tray chip did nothing.)
TEST_F(DesignerEditorFileFixture, WiringATrayModelsEventSurvivesSaveAndReload)
{
    const std::string header = dir_ + "\\SaveDialogController.h";
    { std::ofstream(header, std::ios::binary) << kBindingHeaderWithModel; }
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [],
        components: [ { type: "StringListModel", name: "stringListModel1" } ] } })");

    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_EQ(editor.createController("SaveDialogController", "SaveDialogController.h"),
              CodeToolsVsix::CreateControllerStatus::Adopted);
    newui::Component* model = editor.workspace()->rootViewProxy()->findComponent("stringListModel1");
    ASSERT_NE(model, nullptr);

    // The Properties grid's Delegates rows reach the editor for a tray component too.
    std::string defaultName;
    editor.workspace()->propertiesPane()->onDelegateDefaultName.syncCallFirst(
        *editor.workspace()->propertiesPane(), model, "onChanged", defaultName);
    EXPECT_FALSE(defaultName.empty());

    CodeToolsVsix::WireResult wired;
    editor.wireDelegate(*model, "onChanged", "", [&](CodeToolsVsix::WireResult r) { wired = std::move(r); });
    ASSERT_EQ(wired.status, CodeToolsVsix::WireStatus::Ok);
    const std::string headerText = readAll(header);
    EXPECT_NE(headerText.find("stringListModel1_->onChanged.add(this, &SaveDialogController::" + wired.handlerName + ")"),
              std::string::npos) << headerText;
    EXPECT_NE(headerText.find("StringListModel* stringListModel1_"), std::string::npos) << headerText;
    ASSERT_EQ(editor.bindingChecks().size(), 1u);
    EXPECT_EQ(editor.bindingChecks()[0].check.status, cpptools::BindingStatus::Ok) << editor.bindingChecks()[0].check.detail;

    ASSERT_TRUE(editor.save(path.c_str(), path.size()));
    newui::RootView view2(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot2");
    TestDesigner testReopened(view2);
    CodeToolsVsix::DesignerView& reopened = testReopened.view();
    ASSERT_TRUE(reopened.load(path.c_str(), path.size()));
    ASSERT_EQ(reopened.bindingChecks().size(), 1u) << readAll(path_);
    EXPECT_EQ(reopened.bindingChecks()[0].descriptor, wired.descriptor);
    EXPECT_EQ(reopened.bindingChecks()[0].check.status, cpptools::BindingStatus::Ok) << reopened.bindingChecks()[0].check.detail;
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, WiringNeedsASavedDocumentAndAControllerFirst)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    auto* button = new newui::Button();
    button->setName("saveButton");
    editor.workspace()->rootViewProxy()->addChild(button);

    // A blank, never-saved document has nowhere to put a controller.
    EXPECT_EQ(editor.createController("C", "C.h"), CodeToolsVsix::CreateControllerStatus::NoDocument);
    CodeToolsVsix::WireResult result;
    editor.wireDelegate(*button, "onClick", "", [&](CodeToolsVsix::WireResult r) { result = std::move(r); });
    EXPECT_EQ(result.status, CodeToolsVsix::WireStatus::NoDocument);

    // A saved document without a controller must have one created first.
    writeFile(R"({ rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    newui::Button* loaded = nullptr;
    for (newui::SubView* child : editor.workspace()->rootViewProxy()->childViews()) {
        loaded = dynamic_cast<newui::Button*>(child);
    }
    ASSERT_NE(loaded, nullptr);
    editor.wireDelegate(*loaded, "onClick", "", [&](CodeToolsVsix::WireResult r) { result = std::move(r); });
    EXPECT_EQ(result.status, CodeToolsVsix::WireStatus::NoController);
}

TEST_F(DesignerEditorFileFixture, CreatingAControllerWritesTheHeaderAndRecordsItAsTheDocumentsController)
{
    writeFile(R"({ rootView: { type: "RootView" } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    ASSERT_FALSE(editor.document().isModified());

    ASSERT_EQ(editor.createController("DialogController", "DialogController.h"), CodeToolsVsix::CreateControllerStatus::Created);
    const std::string header = dir_ + "\\DialogController.h";
    EXPECT_NE(readAll(header).find("class DialogController : public newui::RootController"), std::string::npos);
    ASSERT_TRUE(editor.controllerRef());
    EXPECT_EQ(editor.controllerRef()->header, "DialogController.h");
    EXPECT_TRUE(editor.document().isModified()) << "the reference still has to be saved";
    ::DeleteFileA(header.c_str());
}

// What double-clicking a Delegates row does (the action itself; the input handling is PropertiesGrid's).
namespace {
    newui::Button* firstButton(CodeToolsVsix::DesignerView& editor)
    {
        newui::Button* found = nullptr;
        for (newui::SubView* child : editor.workspace()->rootViewProxy()->childViews()) {
            if (auto* button = dynamic_cast<newui::Button*>(child)) {
                found = button;
            }
        }
        return found;
    }

    std::string delegateRowTextFor(CodeToolsVsix::DesignerView& editor, newui::Button& button, const char* delegateName)
    {
        editor.workspace()->propertiesPane()->setSelection(&button);
        auto& model = editor.workspace()->propertiesPane()->model();
        const std::size_t rootChildren = model.childCount(std::vector<std::size_t>{});
        for (std::size_t i = 0; i < rootChildren; ++i) {
            if (model.nodeAt({i}).kind != CodeToolsVsix::PropertiesModel::Kind::DelegatesHeader) {
                continue;
            }
            for (std::size_t j = 0; j < model.childCount({i}); ++j) {
                CodeToolsVsix::PropertiesModel::Node node = model.nodeAt({i, j});
                if (node.delegate != nullptr && node.delegate->name() == delegateName) {
                    return model.delegateRowText(node);
                }
            }
        }
        return "<no such row>";
    }
}

TEST_F(DesignerEditorFileFixture, ActivatingAnUnwiredEventCreatesTheControllerAndWiresItAndTheRowShowsTheHandler)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    newui::Button* button = firstButton(editor);
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(delegateRowTextFor(editor, *button, "onClick"), "(double-click to add a handler)");

    editor.activateDelegate(*button, "onClick", {});

    // The controller was created beside the document, named after it, and recorded.
    ASSERT_TRUE(editor.controllerRef());
    EXPECT_EQ(editor.controllerRef()->className, "DesignerEditorProbeController");
    const std::string header = (std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h").string();
    const std::string text = readAll(header);
    EXPECT_NE(text.find("onSaveButtonClick"), std::string::npos) << text;
    EXPECT_NE(text.find("saveButton_->onClick.add(this, &DesignerEditorProbeController::onSaveButtonClick);"), std::string::npos);

    EXPECT_EQ(editor.delegateStatusMessage(), "Wired onClick to DesignerEditorProbeController::onSaveButtonClick");
    EXPECT_TRUE(editor.document().isModified());
    EXPECT_NE(delegateRowTextFor(editor, *button, "onClick").find("onSaveButtonClick"), std::string::npos);
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, ActivatingAnEventThatIsAlreadyWiredJustSaysSoAndCreatesNothing)
{
    writeFile(R"({ rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    editor.activateDelegate(*firstButton(editor), "onClick", {"someController@SomeController.onSaveButtonClick"});

    EXPECT_EQ(editor.delegateStatusMessage(), "onClick is already wired to someController.onSaveButtonClick")
        << "no controller here, so its name is shown";
    EXPECT_FALSE(editor.controllerRef());
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h"));
}

TEST_F(DesignerEditorFileFixture, WiringWithAChosenNameUsesThatNameInTheControllersCode)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    editor.wireDelegateAs(*firstButton(editor), "onClick", "handleSave");

    const std::string header = (std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h").string();
    const std::string text = readAll(header);
    EXPECT_NE(text.find("&DesignerEditorProbeController::handleSave);"), std::string::npos) << text;
    EXPECT_EQ(text.find("onSaveButtonClick"), std::string::npos);
    EXPECT_EQ(editor.delegateStatusMessage(), "Wired onClick to DesignerEditorProbeController::handleSave");
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, WiringAgainWithAnotherNameAddsASecondListener)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    newui::Button* button = firstButton(editor);

    editor.activateDelegate(*button, "onClick", {});
    editor.wireDelegateAs(*button, "onClick", "alsoOnSave");

    const std::string header = (std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h").string();
    const std::string text = readAll(header);
    EXPECT_NE(text.find("&DesignerEditorProbeController::onSaveButtonClick);"), std::string::npos) << text;
    EXPECT_NE(text.find("&DesignerEditorProbeController::alsoOnSave);"), std::string::npos) << text;
    const std::string row = delegateRowTextFor(editor, *button, "onClick");
    EXPECT_NE(row.find("onSaveButtonClick"), std::string::npos) << row;
    EXPECT_NE(row.find("alsoOnSave"), std::string::npos) << row;
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, AnExistingHandlerCanBeReusedUnwiredAndJumpedTo)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" }, { type: "Button", name: "otherButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    newui::Button* save = nullptr;
    newui::Button* other = nullptr;
    for (newui::SubView* child : editor.workspace()->rootViewProxy()->childViews()) {
        if (child->name() == "saveButton") {
            save = dynamic_cast<newui::Button*>(child);
        } else if (child->name() == "otherButton") {
            other = dynamic_cast<newui::Button*>(child);
        }
    }
    ASSERT_NE(save, nullptr);
    ASSERT_NE(other, nullptr);
    const std::string header = (std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h").string();

    editor.activateDelegate(*save, "onClick", {});

    // Reuse: the first control's handler is on offer to the second, and wiring it adds only a call.
    const std::vector<std::string> offered = editor.reusableHandlers(*other, "onClick");
    EXPECT_NE(std::find(offered.begin(), offered.end(), "onSaveButtonClick"), offered.end());
    EXPECT_EQ(std::find(offered.begin(), offered.end(), "internal_init"), offered.end());
    EXPECT_TRUE(editor.reusableHandlers(*save, "onClick").empty() ||
                std::find(editor.reusableHandlers(*save, "onClick").begin(), editor.reusableHandlers(*save, "onClick").end(),
                          "onSaveButtonClick") == editor.reusableHandlers(*save, "onClick").end())
        << "already wired to this event: not offered again";
    editor.wireDelegateAs(*other, "onClick", "onSaveButtonClick", /*reuseExisting=*/true);
    std::string text = readAll(header);
    EXPECT_NE(text.find("otherButton_->onClick.add(this, &DesignerEditorProbeController::onSaveButtonClick);"), std::string::npos) << text;
    EXPECT_EQ(editor.delegateStatusMessage(), "Wired onClick to DesignerEditorProbeController::onSaveButtonClick");

    // Jump: the host is asked to open the header at the handler's line.
    std::wstring openedPath;
    std::size_t openedLine = 0;
    answerOpenLocation(editor, [&](const std::wstring& p, std::size_t line, std::size_t) {
        openedPath = p;
        openedLine = line;
        return true;
    });
    editor.openHandlerSource("designerEditorProbeController@DesignerEditorProbeController.onSaveButtonClick");
    EXPECT_NE(openedPath.find(L"DesignerEditorProbeController.h"), std::wstring::npos);
    EXPECT_GT(openedLine, 1u);

    // Unwire: the second control's call and record go, the handler and the first control's wiring stay.
    editor.unwireDelegate(*other, "onClick", "designerEditorProbeController@DesignerEditorProbeController.onSaveButtonClick");
    text = readAll(header);
    EXPECT_EQ(text.find("otherButton_->onClick.add("), std::string::npos) << text;
    EXPECT_NE(text.find("saveButton_->onClick.add(this, &DesignerEditorProbeController::onSaveButtonClick);"), std::string::npos) << text;
    EXPECT_NE(text.find("newui::SyncReturn onSaveButtonClick("), std::string::npos) << text;
    EXPECT_NE(editor.delegateStatusMessage().find("Unwired"), std::string::npos) << editor.delegateStatusMessage();
    EXPECT_EQ(delegateRowTextFor(editor, *other, "onClick").find("onSaveButtonClick"), std::string::npos);
    ::DeleteFileA(header.c_str());
}

TEST_F(DesignerEditorFileFixture, AHandlerNameThatIsNotAnIdentifierIsRefusedAndCreatesNothing)
{
    writeFile(R"({ title: "T", rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    editor.wireDelegateAs(*firstButton(editor), "onClick", "not a name");

    EXPECT_NE(editor.delegateStatusMessage().find("isn't a valid C++ name"), std::string::npos);
    EXPECT_FALSE(editor.controllerRef());
}

TEST(DesignerEditorDelegateNaming, TheDefaultHandlerNameIsOnControlEvent)
{
    newui::Button button;
    button.setName("saveButton");
    EXPECT_EQ(CodeToolsVsix::DesignerView::defaultHandlerNameFor(button, "onClick"), "onSaveButtonClick");
}

TEST_F(DesignerEditorFileFixture, ActivatingInAnUnsavedDocumentAsksForASaveFirstAndCreatesNothing)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    auto* button = new newui::Button();
    button->setName("saveButton");
    editor.workspace()->rootViewProxy()->addChild(button);

    EXPECT_EQ(delegateRowTextFor(editor, *button, "onClick"), "(no listeners)") << "no hint: nowhere to put a controller";
    editor.activateDelegate(*button, "onClick", {});

    EXPECT_NE(editor.delegateStatusMessage().find("Save the document first"), std::string::npos);
    EXPECT_FALSE(editor.controllerRef());
}

TEST_F(DesignerEditorFileFixture, ActivatingWontOverwriteAFileThatIsNotTheController)
{
    writeFile(R"({ rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    const std::string header = (std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h").string();
    { std::ofstream(header, std::ios::binary) << "// somebody's own file\nclass Unrelated {};\n"; }
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    editor.activateDelegate(*firstButton(editor), "onClick", {});

    EXPECT_NE(editor.delegateStatusMessage().find("already exists but doesn't define"), std::string::npos)
        << editor.delegateStatusMessage();
    EXPECT_FALSE(editor.controllerRef());
    EXPECT_EQ(readAll(header), "// somebody's own file\nclass Unrelated {};\n");
    ::DeleteFileA(header.c_str());
}

// Asking which controller to create (the New Controller dialog in a real host; here a stand-in prompt).
TEST_F(DesignerEditorFileFixture, ThePromptIsGivenTheDocumentAndASuggestionAndItsAnswerIsWhatGetsCreated)
{
    writeFile(R"({ rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    std::filesystem::path seenDocument;
    std::string seenClass, seenHeader;
    answerNewControllerPrompt(editor, [&](const std::filesystem::path& document, const std::string& className,
                                      const std::string& header) -> std::optional<CodeToolsVsix::ControllerRef> {
        seenDocument = document;
        seenClass = className;
        seenHeader = header;
        return CodeToolsVsix::ControllerRef{"MyOwnController", "MyOwnController.hpp"};
    });

    editor.activateDelegate(*firstButton(editor), "onClick", {});

    EXPECT_EQ(seenDocument, std::filesystem::path(path_));
    EXPECT_EQ(seenClass, "DesignerEditorProbeController");
    EXPECT_EQ(seenHeader, "DesignerEditorProbeController.h");
    ASSERT_TRUE(editor.controllerRef());
    EXPECT_EQ(editor.controllerRef()->className, "MyOwnController");
    EXPECT_EQ(editor.controllerRef()->header, "MyOwnController.hpp");
    const std::filesystem::path header = std::filesystem::path(path_).parent_path() / "MyOwnController.hpp";
    EXPECT_TRUE(std::filesystem::exists(header));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h"))
        << "the suggestion was not used";
    EXPECT_EQ(editor.delegateStatusMessage(), "Wired onClick to MyOwnController::onSaveButtonClick");
    ::DeleteFileA(header.string().c_str());
}

TEST_F(DesignerEditorFileFixture, CancellingThePromptCreatesNothingAndWiresNothing)
{
    writeFile(R"({ rootView: { type: "RootView", childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    answerNewControllerPrompt(editor, [](const std::filesystem::path&, const std::string&, const std::string&)
                                      -> std::optional<CodeToolsVsix::ControllerRef> { return std::nullopt; });

    editor.activateDelegate(*firstButton(editor), "onClick", {});

    EXPECT_EQ(editor.delegateStatusMessage(), "Cancelled - no controller created");
    EXPECT_FALSE(editor.controllerRef());
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(path_).parent_path() / "DesignerEditorProbeController.h"));
    EXPECT_FALSE(editor.document().isModified());
}

TEST_F(DesignerEditorFileFixture, ThePromptIsNotAskedWhenTheDocumentAlreadyHasAController)
{
    const std::string header = (std::filesystem::path(path_).parent_path() / "Existing.h").string();
    { std::ofstream(header, std::ios::binary) << kBindingHeaderNoWiring; }
    writeFile(R"({ rootView: { type: "RootView",
        components: [ { type: "SaveDialogController", name: "saveDialogController" } ],
        childViews: [ { type: "Button", name: "saveButton" } ] } })");
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    answerClassHeader(editor, "Existing.h");
    std::wstring path = filePath();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    int asked = 0;
    answerNewControllerPrompt(editor, [&](const std::filesystem::path&, const std::string&, const std::string&)
                                      -> std::optional<CodeToolsVsix::ControllerRef> { ++asked; return std::nullopt; });

    editor.activateDelegate(*firstButton(editor), "onClick", {});

    EXPECT_EQ(asked, 0);
    EXPECT_EQ(editor.delegateStatusMessage(), "Wired onClick to SaveDialogController::onSaveButtonClick");
    ::DeleteFileA(header.c_str());
}

// Toolbar (top of Workspace) - real newui::Toolbar/ToolbarButton/
// SegmentedControl, not the plain SubView it used to be. No file needed -
// same bare-RootView construction as ConstructionSetsDesignTimeOnly... above.
TEST(DesignerEditorToolbar, TopBarHasFiveButtonsAndAModeControl)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    ASSERT_NE(editor.workspace(), nullptr);
    EXPECT_NE(editor.workspace()->newButton(), nullptr);
    EXPECT_NE(editor.workspace()->openButton(), nullptr);
    EXPECT_NE(editor.workspace()->saveButton(), nullptr);
    EXPECT_NE(editor.workspace()->undoButton(), nullptr);
    EXPECT_NE(editor.workspace()->redoButton(), nullptr);
    EXPECT_NE(editor.workspace()->modeControl(), nullptr);
}

TEST(DesignerEditorToolbar, ModeControlHasDesignSourceDataFlowWithDesignAndSourceEnabled)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    auto* mode = editor.workspace()->modeControl();
    ASSERT_EQ(mode->segments().size(), 3u);
    EXPECT_EQ(mode->segments()[0], "Design");
    EXPECT_EQ(mode->segments()[1], "Source");
    EXPECT_EQ(mode->segments()[2], "Data Flow");
    EXPECT_TRUE(mode->isSegmentEnabled(CodeToolsVsix::Workspace::kDesignModeSegment));
    EXPECT_TRUE(mode->isSegmentEnabled(CodeToolsVsix::Workspace::kSourceModeSegment));
    EXPECT_FALSE(mode->isSegmentEnabled(CodeToolsVsix::Workspace::kDataFlowModeSegment));
    EXPECT_EQ(mode->selectedIndex(), CodeToolsVsix::Workspace::kDesignModeSegment);
}

TEST(DesignerEditorToolbar, UndoRedoButtonsStartDisabled)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    EXPECT_FALSE(editor.workspace()->undoButton()->isEnabled());
    EXPECT_FALSE(editor.workspace()->redoButton()->isEnabled());
}

// Fires the real Control::onClick delegate directly - the same "call the
// real public API, not a synthesized OS mouse event" convention Toolbox's
// own onEntryActivated tests already use (test_toolbox.cpp), not the
// keyboard/mouse-handler simulation [[feedback_no_synthetic_input_unit_tests]]
// warns against - this exercises the business logic a click reaches, not
// whether a click reaches it.
TEST(DesignerEditorToolbar, PushingARealUndoableActionEnablesUndoAndOnUndoEnablesRedo)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    bool didUndo = false;
    editor.undoStack().push(newui::UndoableAction{"test action", [](){}, [&didUndo](){ didUndo = true; }});

    EXPECT_TRUE(editor.workspace()->undoButton()->isEnabled());
    EXPECT_FALSE(editor.workspace()->redoButton()->isEnabled());

    editor.workspace()->undoButton()->onClick(*editor.workspace()->undoButton());

    EXPECT_TRUE(didUndo);
    EXPECT_FALSE(editor.workspace()->undoButton()->isEnabled());
    EXPECT_TRUE(editor.workspace()->redoButton()->isEnabled());
}

TEST(DesignerEditorToolbar, ToolboxAddIsUndoAwareAndMarksTheDocumentDirty)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_FALSE(editor.isDirty());
    ASSERT_FALSE(editor.workspace()->undoButton()->isEnabled());

    auto* created = new newui::SubView();
    created->setName("addedChild");
    editor.workspace()->toolboxPane()->onEntryActivated(*editor.workspace()->toolboxPane(), created);

    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0], created);
    EXPECT_TRUE(created->isDesignTime());
    EXPECT_TRUE(editor.isDirty());
    EXPECT_TRUE(editor.workspace()->undoButton()->isEnabled());

    editor.workspace()->undoButton()->onClick(*editor.workspace()->undoButton());
    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews().empty());

    editor.workspace()->redoButton()->onClick(*editor.workspace()->redoButton());
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0], created);
}

TEST(DesignerEditorToolbar, ToolboxAddGivesTheNewControlSensibleDefaultBoundsAndLayoutParams)
{
    // Regression test for a real, reported bug: a freshly-created Toolbox control used to
    // land at Rect() = (0,0,0,0) with no LayoutParams at all - since rootViewProxy_'s own
    // AnchorLayout leaves an unconfigured child exactly where it is forever, it stayed pinned
    // at the top-left corner through every future resize too.
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    auto* created = new newui::SubView();
    editor.workspace()->toolboxPane()->onEntryActivated(*editor.workspace()->toolboxPane(), created);

    EXPECT_TRUE(created->isVisible());
    EXPECT_NE(created->bounds(), newui::Rect());
    EXPECT_GT(created->bounds().size().width, 0.0f);
    EXPECT_GT(created->bounds().size().height, 0.0f);

    auto* params = dynamic_cast<newui::AnchorLayoutParams*>(created->layoutParams());
    ASSERT_NE(params, nullptr);
    EXPECT_TRUE(newui::hasAnchor(params->anchors(), newui::Anchor::Left));
    EXPECT_TRUE(newui::hasAnchor(params->anchors(), newui::Anchor::Top));
    EXPECT_GT(params->width(), 0.0f);
    EXPECT_GT(params->height(), 0.0f);
}

TEST(DesignerEditorToolbar, ToolboxAddNestsIntoTheSelectedContainerWhenOneExists)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    // ToolboxRegistry::isContainer() requires a real Layout attached - the live signal that
    // dropping a child into it actually does something.
    auto* container = new newui::SubView();
    container->setName("container");
    container->setVisible(true);
    container->setLayout(std::make_unique<newui::AnchorLayout>());
    editor.workspace()->rootViewProxy()->addChild(container);
    editor.viewDesignerController().selectExclusive(container);

    auto* created = new newui::SubView();
    editor.workspace()->toolboxPane()->onEntryActivated(*editor.workspace()->toolboxPane(), created);

    ASSERT_EQ(container->childViews().size(), 1u);
    EXPECT_EQ(container->childViews()[0], created);
    // rootViewProxy_ itself only ever gained the one container, not created too.
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
}

TEST(DesignerEditorToolbar, ToolboxAddFallsBackToRootViewProxyWhenTheSelectionHasNoLayout)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    // A bare SubView with no Layout attached isn't a container yet (per the current, deliberate
    // "reject until a Layout can actually be added/changed/removed on it from the Properties
    // panel" scoping) - not a legitimate drop target.
    auto* bareSubView = new newui::SubView();
    bareSubView->setVisible(true);
    editor.workspace()->rootViewProxy()->addChild(bareSubView);
    editor.viewDesignerController().selectExclusive(bareSubView);

    auto* created = new newui::SubView();
    editor.workspace()->toolboxPane()->onEntryActivated(*editor.workspace()->toolboxPane(), created);

    EXPECT_TRUE(bareSubView->childViews().empty());
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 2u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[1], created);
}

TEST(DesignerEditorToolbar, ToolboxAddFallsBackToRootViewProxyWhenTheSelectionIsNotAContainer)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    // A Button has no Layout of its own either - not a legitimate drop target.
    auto* button = new newui::Button();
    button->setVisible(true);
    editor.workspace()->rootViewProxy()->addChild(button);
    editor.viewDesignerController().selectExclusive(button);

    auto* created = new newui::SubView();
    editor.workspace()->toolboxPane()->onEntryActivated(*editor.workspace()->toolboxPane(), created);

    EXPECT_TRUE(button->childViews().empty());
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 2u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[1], created);
}

TEST(DesignerEditorToolbar, DeleteKeyRemovesTheSelectedControlAndIsUndoAware)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    auto* child = new newui::SubView();
    editor.workspace()->rootViewProxy()->addChild(child);
    editor.viewDesignerController().selectExclusive(child);
    ASSERT_FALSE(editor.isDirty());

    view.onKeyDown(view, 0, 0, 0, static_cast<std::uint32_t>(newui::vkDelete));

    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews().empty());
    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);
    EXPECT_TRUE(editor.isDirty());
    EXPECT_TRUE(editor.workspace()->undoButton()->isEnabled());

    editor.workspace()->undoButton()->onClick(*editor.workspace()->undoButton());
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0], child);
}

// Real bug caught live: the first version of handleKeyDownForDelete()
// called removeChild()/addChild() on rootViewProxy() unconditionally,
// which silently no-oped for a view nested inside a container SubView
// (delete did nothing) and, on undo, re-attached the same instance a
// SECOND time directly under rootViewProxy() - leaving it attached to
// two parents at once (corrupting the tree, and crashing on teardown
// since both parents then try to delete the same object).
TEST(DesignerEditorToolbar, DeleteKeyRemovesAControlNestedInsideAContainerAndUndoRestoresItToTheSameParent)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    auto* container = new newui::SubView();
    container->setName("buttonRow");
    auto* nested = new newui::SubView();
    nested->setName("toggleButton");
    editor.workspace()->rootViewProxy()->addChild(container);
    container->addChild(nested);

    editor.viewDesignerController().selectExclusive(nested);
    view.onKeyDown(view, 0, 0, 0, static_cast<std::uint32_t>(newui::vkDelete));

    ASSERT_TRUE(container->childViews().empty());
    ASSERT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews()[0], container);

    editor.workspace()->undoButton()->onClick(*editor.workspace()->undoButton());

    ASSERT_EQ(container->childViews().size(), 1u);
    EXPECT_EQ(container->childViews()[0], nested);
    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);  // not re-added a second time here
}

TEST(DesignerEditorToolbar, DeleteKeyWithNoSelectionDoesNothing)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    auto* child = new newui::SubView();
    editor.workspace()->rootViewProxy()->addChild(child);

    view.onKeyDown(view, 0, 0, 0, static_cast<std::uint32_t>(newui::vkDelete));

    EXPECT_EQ(editor.workspace()->rootViewProxy()->childViews().size(), 1u);
    EXPECT_FALSE(editor.workspace()->undoButton()->isEnabled());
}

TEST(DesignerEditorToolbar, UndoRedoStatusLabelReflectsTheStackTopAsActionsAreCommittedUndoneAndRedone)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    // Real, live-reported bug: text() alone doesn't prove anything renders.
    // The actual cause was a zero desiredSize() - Label (unlike a plain
    // SubView) already defaults to visible, but this codebase's Labels/
    // ToolbarButtons never self-measure (see zoomLabel()'s own real
    // desiredSize() right next to this one) - with none set, AnchorLayout
    // gave it zero width, so it painted nothing regardless of its text.
    // A real resize (matching WorkspaceGetsRealBoundsWhenAddedAlongside...
    // above) is needed for bounds() to reflect anything beyond the tiny
    // 10x10 construction-time default.
    view.setBounds(newui::Rect(0, 0, 1000, 700));
    ASSERT_GT(editor.workspace()->undoRedoStatusLabel()->bounds().size().width, 0.0f);
    ASSERT_TRUE(editor.workspace()->undoRedoStatusLabel()->text().empty());

    editor.undoStack().push(newui::UndoableAction{"Add Button", [](){}, [](){}});
    EXPECT_EQ(editor.workspace()->undoRedoStatusLabel()->text(), "Undo: Add Button");

    editor.workspace()->undoButton()->onClick(*editor.workspace()->undoButton());
    EXPECT_EQ(editor.workspace()->undoRedoStatusLabel()->text(), "Redo: Add Button");

    editor.workspace()->redoButton()->onClick(*editor.workspace()->redoButton());
    EXPECT_EQ(editor.workspace()->undoRedoStatusLabel()->text(), "Undo: Add Button");
}

TEST(DesignerEditorToolbar, ClickingNewClearsTheDesignSurfaceAndSelection)
{
    newui::RootView view(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(view);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    auto* child = new newui::SubView();
    editor.workspace()->rootViewProxy()->addChild(child);
    editor.viewDesignerController().selectExclusive(child);
    ASSERT_FALSE(editor.workspace()->rootViewProxy()->childViews().empty());
    ASSERT_NE(editor.viewDesignerController().primary(), nullptr);

    editor.workspace()->newButton()->onClick(*editor.workspace()->newButton());

    EXPECT_TRUE(editor.workspace()->rootViewProxy()->childViews().empty());
    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);
    EXPECT_FALSE(editor.isDirty());
}

// ---------------------------------------------------------------------------
// The Properties panel's own Parent picker (PropertiesModel::Kind::ParentPicker) - wired in
// setupUI() via propertiesPane()->onParentCandidates/onParentChangeRequested,
// both private (parentCandidatesFor()/handlePropertiesParentChangeRequested(), DesignerEditor.h),
// so exercised here entirely through the real public path (propertiesPane()'s own TreeView),
// same "real public entry point, not a private reach-in" convention the canvas/Outline drag tests
// above already follow.
// ---------------------------------------------------------------------------

TEST(DesignerEditor, PropertiesParentPickerReparentsTheSelectedViewAndIsUndoAware)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* container = new newui::SubView();
    container->setName("container");
    container->setVisible(true);
    container->setLayout(std::make_unique<newui::AnchorLayout>());
    container->setBounds(newui::Rect(200, 10, 100, 100));
    surface->addChild(container);

    auto* control = new newui::SubView();
    control->setName("control");
    control->setVisible(true);
    control->setBounds(newui::Rect(10, 10, 30, 20));
    surface->addChild(control);

    CodeToolsVsix::PropertiesGrid* propertiesGrid = editor.workspace()->propertiesPane();
    ASSERT_NE(propertiesGrid, nullptr);
    propertiesGrid->setSelection(control);
    ASSERT_EQ(propertiesGrid->model().nodeAt({0}).kind, CodeToolsVsix::PropertiesModel::Kind::ParentPicker);

    // Same "select, then click the value column" gesture PropertiesGridTest's own
    // selectAndClickValueColumn() drives - reimplemented here since that helper is local to
    // test_properties_grid.cpp.
    propertiesGrid->treeView()->setSelectedPath(std::vector<std::size_t>{0});
    std::optional<newui::Rect> rowRect = propertiesGrid->treeView()->rectForPath(std::vector<std::size_t>{0});
    ASSERT_TRUE(rowRect.has_value());
    auto* propsController = dynamic_cast<CodeToolsVsix::PropertiesTreeController*>(&propertiesGrid->treeView()->controller());
    ASSERT_NE(propsController, nullptr);
    newui::Rect valueRect = CodeToolsVsix::PropertyItem::valueRectFor(*rowRect, std::vector<std::size_t>{0}, propsController->keyColumnFraction());
    newui::Point clickPt(valueRect.left() + 2.0f, valueRect.top() + 2.0f);
    propertiesGrid->treeView()->onMouseDown(*propertiesGrid->treeView(), clickPt, 0, 0);

    ASSERT_EQ(propertiesGrid->treeView()->childViews().size(), 1u);
    auto* dropdown = dynamic_cast<newui::DropDownList*>(propertiesGrid->treeView()->childViews()[0]);
    ASSERT_NE(dropdown, nullptr);

    // Real container candidates only (surface + container - control itself is excluded, and
    // there's nothing else in the tree) - the exact breadcrumb text isn't asserted here, just that
    // "container" is findable and picking it actually reparents control.
    std::size_t containerIndex = dropdown->model()->size();
    for (std::size_t i = 0; i < dropdown->model()->size(); ++i) {
        std::any value = dropdown->model()->value(i);
        if (const std::string* text = std::any_cast<std::string>(&value); text != nullptr && text->find("container") != std::string::npos) {
            containerIndex = i;
            break;
        }
    }
    ASSERT_LT(containerIndex, dropdown->model()->size()) << "expected \"container\" among the dropdown's own candidates";

    dropdown->setSelectedIndex(containerIndex);

    EXPECT_EQ(control->parent(), container);
    ASSERT_TRUE(editor.undoStack().canUndo());
    editor.undoStack().undo();
    EXPECT_EQ(control->parent(), surface);
}

TEST(DesignerEditor, PropertiesParentPickerNeverOffersTheSelectedViewsOwnDescendantsOrItself)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_NE(surface, nullptr);

    auto* container = new newui::SubView();
    container->setName("container");
    container->setVisible(true);
    container->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(container);

    auto* grandchild = new newui::SubView();
    grandchild->setName("grandchild");
    grandchild->setVisible(true);
    container->addChild(grandchild);

    CodeToolsVsix::PropertiesGrid* propertiesGrid = editor.workspace()->propertiesPane();
    ASSERT_NE(propertiesGrid, nullptr);
    propertiesGrid->setSelection(container);
    ASSERT_EQ(propertiesGrid->model().nodeAt({0}).kind, CodeToolsVsix::PropertiesModel::Kind::ParentPicker);

    propertiesGrid->treeView()->setSelectedPath(std::vector<std::size_t>{0});
    std::optional<newui::Rect> rowRect = propertiesGrid->treeView()->rectForPath(std::vector<std::size_t>{0});
    ASSERT_TRUE(rowRect.has_value());
    auto* propsController = dynamic_cast<CodeToolsVsix::PropertiesTreeController*>(&propertiesGrid->treeView()->controller());
    ASSERT_NE(propsController, nullptr);
    newui::Rect valueRect = CodeToolsVsix::PropertyItem::valueRectFor(*rowRect, std::vector<std::size_t>{0}, propsController->keyColumnFraction());
    propertiesGrid->treeView()->onMouseDown(*propertiesGrid->treeView(),
        newui::Point(valueRect.left() + 2.0f, valueRect.top() + 2.0f), 0, 0);

    ASSERT_EQ(propertiesGrid->treeView()->childViews().size(), 1u);
    auto* dropdown = dynamic_cast<newui::DropDownList*>(propertiesGrid->treeView()->childViews()[0]);
    ASSERT_NE(dropdown, nullptr);

    // container is being reparented, so neither it nor its own descendant (grandchild) can
    // legally appear - only surface (the root) is left as a candidate.
    ASSERT_EQ(dropdown->model()->size(), 1u);
    std::any value = dropdown->model()->value(std::size_t(0));
    const std::string* text = std::any_cast<std::string>(&value);
    ASSERT_NE(text, nullptr);
    EXPECT_EQ(*text, surface->name());
}

// ---------------------------------------------------------------------------
// Toolbox drag-and-drop onto the design surface: dropToolboxEntryAt() is what the surface's
// DropTarget calls (after reading the cursor) - driven directly here, no real OLE drag.
// ---------------------------------------------------------------------------

namespace
{
    std::wstring toolboxPayload(const std::string& displayName)
    {
        const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
        for (std::size_t c = 0; c < categories.size(); ++c) {
            for (std::size_t e = 0; e < categories[c].entries.size(); ++e) {
                if (categories[c].entries[e].displayName == displayName) {
                    return CodeToolsVsix::Toolbox::dragPayloadFor(c, e);
                }
            }
        }
        return std::wstring();
    }
}

TEST(DesignerEditorToolboxDrop, DroppingOntoAContainerNestsItThereAtTheDropPointAndIsUndoable)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();

    auto* container = new newui::SubView();
    container->setVisible(true);
    container->setBounds(newui::Rect(10, 10, 300, 200));
    container->setLayout(std::make_unique<newui::AnchorLayout>());
    surface->addChild(container);
    ASSERT_FALSE(editor.isDirty());

    newui::Rect containerRoot = CodeToolsVsix::SelectionOverlay::boundsInRootView(container);
    newui::Point dropPt(containerRoot.left() + 40.0f, containerRoot.top() + 25.0f);
    ASSERT_TRUE(editor.dropToolboxEntryAt(toolboxPayload("Button"), dropPt));

    ASSERT_EQ(container->childViews().size(), 1u);
    newui::SubView* created = container->childViews()[0];
    EXPECT_TRUE(created->isDesignTime());
    EXPECT_TRUE(created->isVisible());
    EXPECT_FLOAT_EQ(created->bounds().left(), 40.0f);   // container-local, top-left at the drop point
    EXPECT_FLOAT_EQ(created->bounds().top(), 25.0f);
    EXPECT_FLOAT_EQ(created->bounds().width(), CodeToolsVsix::Workspace::newControlDefaultWidth());
    EXPECT_FLOAT_EQ(created->bounds().height(), created->desiredSize().height);   // a Button's own height
    EXPECT_TRUE(editor.isDirty());
    EXPECT_EQ(editor.viewDesignerModel().childCount({0, 0}), 1u);  // Outline refreshed

    ASSERT_TRUE(editor.undoStack().canUndo());
    EXPECT_EQ(editor.undoStack().undoDescription(), "Add Button");
    editor.undoStack().undo();
    EXPECT_TRUE(container->childViews().empty());
    EXPECT_EQ(editor.viewDesignerModel().childCount({0, 0}), 0u);

    editor.undoStack().redo();
    ASSERT_EQ(container->childViews().size(), 1u);
    EXPECT_EQ(container->childViews()[0], created);
}

TEST(DesignerEditorToolboxDrop, DroppingOnEmptySurfaceAddsToTheRootViewProxyAtTheDropPoint)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();

    newui::Rect surfaceRoot = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);
    newui::Point dropPt(surfaceRoot.left() + 60.0f, surfaceRoot.top() + 70.0f);
    ASSERT_TRUE(editor.dropToolboxEntryAt(toolboxPayload("Button"), dropPt));

    ASSERT_EQ(surface->childViews().size(), 1u);
    EXPECT_FLOAT_EQ(surface->childViews()[0]->bounds().left(), 60.0f);
    EXPECT_FLOAT_EQ(surface->childViews()[0]->bounds().top(), 70.0f);
}

TEST(DesignerEditorToolboxDrop, DroppingIntoAFlexContainerInsertsAtTheIndexTheDropPointFallsAt)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();

    auto* column = new newui::SubView();
    column->setVisible(true);
    column->setBounds(newui::Rect(10, 10, 100, 300));
    column->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    surface->addChild(column);
    auto* first = new newui::SubView();
    first->setVisible(true);
    first->setBounds(newui::Rect(0, 0, 100, 30));
    column->addChild(first);
    auto* second = new newui::SubView();
    second->setVisible(true);
    second->setBounds(newui::Rect(0, 30, 100, 30));
    column->addChild(second);

    newui::Rect columnRoot = CodeToolsVsix::SelectionOverlay::boundsInRootView(column);
    // Dropped control's own center (drop y + half its default height) lands between the two
    // existing children's centers -> insertion index 1.
    newui::Point dropPt(columnRoot.left() + 10.0f, columnRoot.top() + 14.0f);
    ASSERT_TRUE(editor.dropToolboxEntryAt(toolboxPayload("Button"), dropPt));

    ASSERT_EQ(column->childViews().size(), 3u);
    EXPECT_EQ(column->childViews()[0], first);
    EXPECT_EQ(column->childViews()[2], second);
    EXPECT_NE(column->childViews()[1], first);
    EXPECT_NE(column->childViews()[1], second);
}

TEST(DesignerEditorToolboxDrop, ADropOffTheSurfaceOrOfForeignTextChangesNothing)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    newui::Rect surfaceRoot = CodeToolsVsix::SelectionOverlay::boundsInRootView(surface);

    // Off the design surface entirely (well left of it, in the toolbox's own area).
    EXPECT_FALSE(editor.dropToolboxEntryAt(toolboxPayload("Button"), newui::Point(2.0f, 2.0f)));
    // On the surface, but not a Toolbox payload.
    newui::Point onSurface(surfaceRoot.left() + 30.0f, surfaceRoot.top() + 30.0f);
    EXPECT_FALSE(editor.dropToolboxEntryAt(L"some other text", onSurface));

    EXPECT_TRUE(surface->childViews().empty());
    EXPECT_FALSE(editor.undoStack().canUndo());
    EXPECT_FALSE(editor.isDirty());
}

TEST(DesignerEditorToolboxDrop, TheDesignSurfaceHasATextDropTargetWired)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    newui::DropTarget* target = editor.workspace()->rootViewProxy()->dropTarget();
    ASSERT_NE(target, nullptr);
    EXPECT_FALSE(target->onTextDroppedAt.empty());
    EXPECT_FALSE(target->onTextDragOver.empty());
    EXPECT_FALSE(target->onDragLeave.empty());
}

// ---- Hover feedback while a Toolbox drag is over the surface ----

namespace
{
    // A designer with an AnchorLayout container at (10,10) 300x200 and a vertical FlexLayout column
    // at (400,10) 100x300 holding two 30px-tall children; root-space points computed from them.
    struct HoverFixture
    {
        newui::RootView root{nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"};
        TestDesigner testDesigner{root};
        CodeToolsVsix::DesignerView& editor = testDesigner.view();
        newui::RootViewProxy* surface = nullptr;
        newui::SubView* anchorBox = nullptr;
        newui::SubView* column = nullptr;

        HoverFixture()
        {
            root.setBounds(newui::Rect(0, 0, 1400, 700));
            surface = editor.workspace()->rootViewProxy();

            anchorBox = new newui::SubView();
            anchorBox->setVisible(true);
            anchorBox->setBounds(newui::Rect(10, 10, 300, 200));
            anchorBox->setLayout(std::make_unique<newui::AnchorLayout>());
            surface->addChild(anchorBox);

            column = new newui::SubView();
            column->setVisible(true);
            column->setBounds(newui::Rect(400, 10, 100, 300));
            column->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
            surface->addChild(column);
            for (float y : { 0.0f, 30.0f }) {
                auto* child = new newui::SubView();
                child->setVisible(true);
                child->setBounds(newui::Rect(0, y, 100, 30));
                column->addChild(child);
            }
        }

        newui::Point inAnchorBox(float x, float y) const
        {
            newui::Rect r = CodeToolsVsix::SelectionOverlay::boundsInRootView(anchorBox);
            return newui::Point(r.left() + x, r.top() + y);
        }
        newui::Point inColumn(float x, float y) const
        {
            newui::Rect r = CodeToolsVsix::SelectionOverlay::boundsInRootView(column);
            return newui::Point(r.left() + x, r.top() + y);
        }
    };
}

TEST(DesignerEditorToolboxHover, OverAFreePositionContainerHighlightsItAndShowsAGhostAtTheDropPoint)
{
    HoverFixture f;
    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(40, 25)));

    EXPECT_EQ(f.editor.toolboxHoverTarget(), f.anchorBox);
    std::optional<newui::Rect> ghost = f.editor.toolboxHoverGhostRect();
    ASSERT_TRUE(ghost.has_value());
    newui::Rect boxRoot = CodeToolsVsix::SelectionOverlay::boundsInRootView(f.anchorBox);
    EXPECT_FLOAT_EQ(ghost->left(), boxRoot.left() + 40.0f);
    EXPECT_FLOAT_EQ(ghost->top(), boxRoot.top() + 25.0f);
    EXPECT_FLOAT_EQ(ghost->size().width, CodeToolsVsix::Workspace::newControlDefaultWidth());

    // Hovering creates nothing and pushes no undo step.
    EXPECT_EQ(f.anchorBox->childViews().size(), 0u);
    EXPECT_FALSE(f.editor.undoStack().canUndo());

    f.editor.endToolboxHover();
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);
    EXPECT_FALSE(f.editor.toolboxHoverGhostRect().has_value());
}

TEST(DesignerEditorToolboxHover, OverAFlexContainerResolvesTheInsertionIndexAndNeedsNoGhost)
{
    HoverFixture f;
    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inColumn(10, 14)));

    EXPECT_EQ(f.editor.toolboxHoverTarget(), f.column);
    EXPECT_FALSE(f.editor.toolboxHoverGhostRect().has_value());  // the insertion line is the cue
    const CodeToolsVsix::GeometryEditResult* result = f.editor.toolboxHoverResult();
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->kind, CodeToolsVsix::GeometryEditKind::LinearReorder);
    EXPECT_EQ(result->targetSiblingIndex, 1u);  // same point the drop test above inserts at
}

TEST(DesignerEditorToolboxHover, ForeignTextOrOffTheSurfaceIsRefusedAndClearsEarlierFeedback)
{
    HoverFixture f;
    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(40, 25)));
    ASSERT_NE(f.editor.toolboxHoverTarget(), nullptr);

    EXPECT_FALSE(f.editor.hoverToolboxEntryAt(L"some other text", f.inAnchorBox(40, 25)));
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);

    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(40, 25)));
    EXPECT_FALSE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), newui::Point(2.0f, 2.0f)));
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);
}

// The whole path a real drag takes, minus only the OS's DoDragDrop loop: newui's COMDropTarget
// negotiating the cursor effect, feeding hover positions, and delivering leave/drop.
TEST(DesignerEditorToolboxHover, ThroughARealCOMDropTargetTheHoverNegotiatesEffectsAndAdropCreatesTheControl)
{
    HoverFixture f;
    auto comDropTarget = Microsoft::WRL::Make<newui::COMDropTarget>(f.root);
    auto payload = Microsoft::WRL::Make<newui::TextDataObject>(newui::fromWide(toolboxPayload("Button")));
    auto foreign = Microsoft::WRL::Make<newui::TextDataObject>(u"just some text");

    DWORD effect = DROPEFFECT_COPY;
    comDropTarget->dragEnterAt(payload.Get(), f.inAnchorBox(40, 25), &effect);
    EXPECT_EQ(effect, static_cast<DWORD>(DROPEFFECT_COPY));
    EXPECT_EQ(f.editor.toolboxHoverTarget(), f.anchorBox);

    effect = DROPEFFECT_COPY;
    comDropTarget->dragOverAt(f.inColumn(10, 14), &effect);  // moved into the flex column
    EXPECT_EQ(effect, static_cast<DWORD>(DROPEFFECT_COPY));
    EXPECT_EQ(f.editor.toolboxHoverTarget(), f.column);

    effect = DROPEFFECT_COPY;
    comDropTarget->dragOverAt(newui::Point(2.0f, 2.0f), &effect);  // off the surface entirely
    EXPECT_EQ(effect, static_cast<DWORD>(DROPEFFECT_NONE));
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);

    effect = DROPEFFECT_COPY;
    comDropTarget->dragOverAt(f.inAnchorBox(40, 25), &effect);
    ASSERT_EQ(f.editor.toolboxHoverTarget(), f.anchorBox);
    comDropTarget->DragLeave();  // e.g. Escape
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);

    // Foreign text over the surface: the surface accepts text, but its hover handler refuses.
    effect = DROPEFFECT_COPY;
    comDropTarget->dragEnterAt(foreign.Get(), f.inAnchorBox(40, 25), &effect);
    EXPECT_EQ(effect, static_cast<DWORD>(DROPEFFECT_NONE));
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);
    comDropTarget->DragLeave();

    // A real drop: ends the hover and creates the control at the drop point.
    effect = DROPEFFECT_COPY;
    comDropTarget->dragEnterAt(payload.Get(), f.inAnchorBox(40, 25), &effect);
    ASSERT_EQ(f.editor.toolboxHoverTarget(), f.anchorBox);
    effect = DROPEFFECT_COPY;
    comDropTarget->dropAt(payload.Get(), f.inAnchorBox(40, 25), &effect);
    EXPECT_EQ(f.editor.toolboxHoverTarget(), nullptr);
    ASSERT_EQ(f.anchorBox->childViews().size(), 1u);
    EXPECT_FLOAT_EQ(f.anchorBox->childViews()[0]->bounds().left(), 40.0f);
    EXPECT_FLOAT_EQ(f.anchorBox->childViews()[0]->bounds().top(), 25.0f);
}

// Real bug: during a real drag Windows runs its own modal loop (DoDragDrop), and RootView::
// markDirty() only *schedules* the repaint on the app's RunLoop idle queue - which doesn't run until
// that loop ends. So every hover change has to repaint synchronously, or the cues only show up
// after the drag is already over. Unchanged hovers (DragOver also fires on a timer) must not
// repaint the whole window each time.
TEST(DesignerEditorToolboxHover, HoverChangesRepaintSynchronouslyAndAnUnchangedHoverDoesNot)
{
    HoverFixture f;
    int redraws = 0;
    f.root.onRedrawNeeded.add([&redraws](newui::RootView&) {
        ++redraws;
        return newui::SyncReturn::Ignored;
    });

    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(40, 25)));
    EXPECT_EQ(redraws, 1);  // entering repaints right now, not "later on idle"

    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(40, 25)));
    EXPECT_EQ(redraws, 1);  // same spot again (the periodic DragOver): nothing changed

    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(80, 60)));
    EXPECT_EQ(redraws, 2);  // the ghost moved

    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inColumn(10, 14)));
    EXPECT_EQ(redraws, 3);  // different container

    f.editor.endToolboxHover();
    EXPECT_EQ(redraws, 4);  // leaving repaints right now too, so the cues actually disappear
    f.editor.endToolboxHover();
    EXPECT_EQ(redraws, 4);  // nothing was showing
}

// Real pixels: the hover's ghost has to actually be painted by the overlay - including with
// nothing selected, which SelectionOverlay::paint() used to bail out on.
TEST(DesignerEditorToolboxHover, TheGhostOutlineIsActuallyPaintedByTheOverlayWithNothingSelected)
{
    HoverFixture f;
    ASSERT_EQ(f.editor.viewDesignerController().primary(), nullptr);
    ASSERT_NE(f.root.overlay(), nullptr);
    ASSERT_TRUE(f.editor.hoverToolboxEntryAt(toolboxPayload("Button"), f.inAnchorBox(40, 25)));
    newui::Rect ghost = *f.editor.toolboxHoverGhostRect();

    BLImage image(1400, 700, BL_FORMAT_PRGB32);
    {
        BLContext ctx(image);
        ctx.clear_all();
        f.root.overlay()->paint(ctx, newui::Rect(0, 0, 1400, 700));
        ctx.end();
    }
    BLImageData data{};
    ASSERT_EQ(image.get_data(&data), BL_SUCCESS);

    // Some pixel in a small band around the ghost's left edge mid-height must be the green
    // "valid drop" stroke (G clearly above R and B).
    bool foundGreen = false;
    int y = static_cast<int>(ghost.top() + ghost.size().height * 0.5f);
    for (int x = static_cast<int>(ghost.left()) - 2; x <= static_cast<int>(ghost.left()) + 2; ++x) {
        const auto* row = static_cast<const std::uint8_t*>(data.pixel_data) + y * data.stride;
        std::uint32_t px = reinterpret_cast<const std::uint32_t*>(row)[x];
        std::uint32_t g = (px >> 8) & 0xFF, r = (px >> 16) & 0xFF, b = px & 0xFF;
        if (g > r + 40 && g > b + 20) {
            foundGreen = true;
        }
    }
    EXPECT_TRUE(foundGreen);

    // ...and once the hover ends, the same paint leaves no ghost behind.
    f.editor.endToolboxHover();
    BLImage after(1400, 700, BL_FORMAT_PRGB32);
    {
        BLContext ctx(after);
        ctx.clear_all();
        f.root.overlay()->paint(ctx, newui::Rect(0, 0, 1400, 700));
        ctx.end();
    }
    BLImageData afterData{};
    ASSERT_EQ(after.get_data(&afterData), BL_SUCCESS);
    const auto* afterRow = static_cast<const std::uint8_t*>(afterData.pixel_data) + y * afterData.stride;
    for (int x = static_cast<int>(ghost.left()) - 2; x <= static_cast<int>(ghost.left()) + 2; ++x) {
        EXPECT_EQ(reinterpret_cast<const std::uint32_t*>(afterRow)[x] >> 24, 0u) << "x=" << x;
    }
}

// ---------------------------------------------------------------------------
// ComponentEditor verbs (right-click context menu) - the native popup itself blocks on real
// input, so the tests drive createComponentEditorFor() directly, which is everything the menu's
// items call.
// ---------------------------------------------------------------------------

TEST(DesignerEditorComponentEditor, ATabControlsAddTabVerbIsUndoableRefreshesTheOutlineAndMarksDirty)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();

    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();

    auto* tabs = new newui::TabControl();
    tabs->setBounds(newui::Rect(10, 10, 300, 200));
    surface->addChild(tabs);
    editor.viewDesignerModel().refresh();
    ASSERT_FALSE(editor.isDirty());

    auto verbs = editor.createComponentEditorFor(tabs);
    ASSERT_NE(verbs, nullptr);
    verbs->executeVerb(0);

    EXPECT_EQ(tabs->tabCount(), 1u);
    EXPECT_TRUE(editor.isDirty());
    ASSERT_TRUE(editor.undoStack().canUndo());
    EXPECT_EQ(editor.undoStack().undoDescription(), "Add Tab");
    editor.undoStack().undo();
    EXPECT_EQ(tabs->tabCount(), 0u);
}

TEST(DesignerEditorComponentEditor, AClassWithNoRegisteredEditorYieldsNone)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();

    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    newui::SubView plain;

    EXPECT_EQ(editor.createComponentEditorFor(&plain), nullptr);
    EXPECT_EQ(editor.createComponentEditorFor(nullptr), nullptr);
}

TEST(DesignerEditorComponentEditor, InternalAndReadOnlyViewsGetNoComponentEditor)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();

    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    auto* tabs = new newui::TabControl();

    ASSERT_NE(editor.createComponentEditorFor(tabs), nullptr);
    tabs->setDesignTimeFlag(newui::DesignTimeFlags::ReadOnly);
    EXPECT_EQ(editor.createComponentEditorFor(tabs), nullptr);
    tabs->setDesignTimeFlags(newui::DesignTimeFlags::Internal);
    EXPECT_EQ(editor.createComponentEditorFor(tabs), nullptr);

    tabs->destroy();
    delete tabs;
}

// Tabs added through the designer's "Add Tab" verb come back, with their labels, after Save + reopen.
TEST_F(DesignerEditorFileFixture, TabsAddedInTheDesignerSurviveSaveAndReopen)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    std::wstring path = filePath();
    {
        newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
        TestDesigner testDesigner{root};
        CodeToolsVsix::DesignerView& editor = testDesigner.view();
        root.setBounds(newui::Rect(0, 0, 1400, 700));
        auto* tabs = new newui::TabControl();
        tabs->setBounds(newui::Rect(10, 10, 300, 200));
        editor.workspace()->rootViewProxy()->addChild(tabs);
        auto verbs = editor.createComponentEditorFor(tabs);
        verbs->executeVerb(0);
        verbs->executeVerb(0);
        static_cast<newui::TabPage*>(tabs->page(1))->setTitle("Second");
        ASSERT_EQ(tabs->tabCount(), 2u);
        ASSERT_TRUE(editor.save(path.c_str(), path.size()));
    }

    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();
    ASSERT_EQ(surface->childViews().size(), 1u);
    auto* tabs = dynamic_cast<newui::TabControl*>(surface->childViews()[0]);
    ASSERT_NE(tabs, nullptr);
    EXPECT_EQ(tabs->childViews().size(), 2u);  // strip + pages area, nothing duplicated
    ASSERT_EQ(tabs->tabCount(), 2u);
    EXPECT_EQ(tabs->tabButton(0)->name(), "Tab 1");
    EXPECT_EQ(tabs->tabButton(1)->name(), "Second");
    EXPECT_NE(dynamic_cast<newui::TabPage*>(tabs->page(0)), nullptr);

    // The outline shows just the two pages under the control.
    EXPECT_EQ(editor.viewDesignerModel().childCount(std::vector<std::size_t>{0, 0}), 2u);
}

// The drag feedback overrides a dragged view's Cursor - which is a real, saved property the user can
// set. It must come back exactly as it was (a system kind or a custom file cursor), and a view that
// was never dragged must not be touched at all.
TEST(DesignerEditorDragCursor, TheViewsOwnCursorIsRestoredAfterTheDragFeedback)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();

    newui::SubView view;
    view.cursor().setCursorKind(newui::CursorKind::Hand);   // what the user chose in the grid
    newui::SubView untouched;
    untouched.cursor().setCursorKind(newui::CursorKind::IBeam);

    editor.beginDragCursor(&view, newui::CursorKind::SizeAll);
    EXPECT_EQ(view.cursorKind(), newui::CursorKind::SizeAll);
    editor.beginDragCursor(&view, newui::CursorKind::Hand);   // the reparent-target feedback, same drag
    EXPECT_EQ(view.cursorKind(), newui::CursorKind::Hand);
    editor.beginDragCursor(&view, newui::CursorKind::SizeAll);

    editor.endDragCursors();
    EXPECT_EQ(view.cursorKind(), newui::CursorKind::Hand);    // the user's, not Arrow
    EXPECT_EQ(untouched.cursorKind(), newui::CursorKind::IBeam);

    editor.endDragCursors();   // nothing parked: a plain click must change nothing
    EXPECT_EQ(view.cursorKind(), newui::CursorKind::Hand);
}

TEST(DesignerEditorDragCursor, ACustomFileCursorSurvivesTheDragToo)
{
    char tempPath[MAX_PATH]{};
    ::GetTempPathA(MAX_PATH, tempPath);
    const std::string svg = std::string(tempPath) + "DragCursor.svg";
    {
        std::ofstream file(svg, std::ios::binary);
        file << R"(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32"><rect width="32" height="32" fill="green"/></svg>)";
    }

    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    newui::SubView view;
    ASSERT_TRUE(view.cursor().loadPath(svg));
    ASSERT_EQ(view.cursorKind(), newui::CursorKind::Custom);

    editor.beginDragCursor(&view, newui::CursorKind::SizeAll);
    EXPECT_EQ(view.cursorKind(), newui::CursorKind::SizeAll);
    editor.endDragCursors();

    EXPECT_EQ(view.cursorKind(), newui::CursorKind::Custom);
    EXPECT_EQ(view.cursor().path(), svg);
    ::DeleteFileA(svg.c_str());
}

// ---------------------------------------------------------------------------
// Copy / paste / duplicate. The system clipboard itself is never touched here (a test run must not
// clobber the developer's clipboard) - pasteSerializedViews() takes the text directly.
// ---------------------------------------------------------------------------

TEST(DesignerEditorCopyPaste, DuplicateClonesTheSelectionOffsetIntoTheSameParentAsOneUndoStep)
{
    HoverFixture f;
    auto* button = new newui::Button();
    button->setText("Go");
    button->setName("myButton");
    button->setBounds(newui::Rect(20, 30, 80, 24));
    f.anchorBox->addChild(button);
    f.editor.viewDesignerModel().refresh();
    f.editor.viewDesignerController().selectExclusive(button);
    ASSERT_FALSE(f.editor.isDirty());

    ASSERT_TRUE(f.editor.duplicateSelection());

    ASSERT_EQ(f.anchorBox->childViews().size(), 2u);
    auto* clone = dynamic_cast<newui::Button*>(f.anchorBox->childViews()[1]);
    ASSERT_NE(clone, nullptr);
    EXPECT_EQ(clone->text(), "Go");
    EXPECT_FALSE(clone->name().empty());
    EXPECT_NE(clone->name(), "myButton");          // a fresh unique name, not a duplicate
    EXPECT_TRUE(clone->isDesignTime());
    auto* params = dynamic_cast<newui::AnchorLayoutParams*>(clone->layoutParams());
    ASSERT_NE(params, nullptr);
    EXPECT_FLOAT_EQ(params->leftMargin(), 20.0f + CodeToolsVsix::DesignerView::kPasteOffsetPixels);
    EXPECT_FLOAT_EQ(params->topMargin(), 30.0f + CodeToolsVsix::DesignerView::kPasteOffsetPixels);
    EXPECT_FLOAT_EQ(params->width(), 80.0f);
    EXPECT_TRUE(f.editor.isDirty());
    ASSERT_EQ(f.editor.viewDesignerController().selected().size(), 1u);
    EXPECT_EQ(f.editor.viewDesignerController().primary(), clone);   // the clone is what's selected now

    ASSERT_TRUE(f.editor.undoStack().canUndo());
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Duplicate Control");
    f.editor.undoStack().undo();
    EXPECT_EQ(f.anchorBox->childViews().size(), 1u);
    EXPECT_TRUE(f.editor.viewDesignerController().selected().empty());
    f.editor.undoStack().redo();
    ASSERT_EQ(f.anchorBox->childViews().size(), 2u);
    EXPECT_EQ(f.anchorBox->childViews()[1], clone);                  // the very same instance
}

TEST(DesignerEditorCopyPaste, DuplicatingAContainerAndItsChildTogetherClonesOnlyTheContainer)
{
    HoverFixture f;
    auto* button = new newui::Button();
    f.anchorBox->addChild(button);
    f.editor.viewDesignerModel().refresh();
    const std::size_t before = f.surface->childViews().size();
    f.editor.viewDesignerController().setSelection({ f.anchorBox, button });

    ASSERT_TRUE(f.editor.duplicateSelection());

    ASSERT_EQ(f.surface->childViews().size(), before + 1);
    auto* clonedBox = f.surface->childViews().back();
    EXPECT_EQ(clonedBox->childViews().size(), 1u);   // the child came along inside the container's clone
}

TEST(DesignerEditorCopyPaste, PasteGoesIntoTheNearestContainerAboveTheSelectionAndRekindsItsParams)
{
    HoverFixture f;
    auto* source = new newui::Button();
    source->setText("Pasted");
    source->setBounds(newui::Rect(5, 5, 60, 20));
    f.anchorBox->addChild(source);
    std::string text = CodeToolsVsix::DesignerClipboard::serialize(*source);

    // A child of the vertical Flex column is selected - not a container itself, so its parent gets the paste.
    newui::SubView* columnChild = f.column->childViews()[0];
    f.editor.viewDesignerModel().refresh();
    f.editor.viewDesignerController().selectExclusive(columnChild);

    ASSERT_TRUE(f.editor.pasteSerializedViews({ text }, 0.0f));

    ASSERT_EQ(f.column->childViews().size(), 3u);
    auto* pasted = dynamic_cast<newui::Button*>(f.column->childViews()[2]);
    ASSERT_NE(pasted, nullptr);
    EXPECT_EQ(pasted->text(), "Pasted");
    // The source had AnchorLayoutParams; under a FlexLayout it must carry Flex ones instead.
    EXPECT_NE(dynamic_cast<newui::FlexLayoutParams*>(pasted->layoutParams()), nullptr);
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Paste Control");
}

TEST(DesignerEditorCopyPaste, WithNothingSelectedAPasteLandsOnTheDesignSurface)
{
    HoverFixture f;
    auto* source = new newui::Button();
    source->setBounds(newui::Rect(5, 5, 60, 20));
    f.anchorBox->addChild(source);
    std::string text = CodeToolsVsix::DesignerClipboard::serialize(*source);
    f.editor.viewDesignerController().clearSelection();
    const std::size_t before = f.surface->childViews().size();

    ASSERT_TRUE(f.editor.pasteSerializedViews({ text, text }, 0.0f));

    EXPECT_EQ(f.surface->childViews().size(), before + 2);
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Paste Controls");
    EXPECT_FALSE(f.editor.pasteSerializedViews({ "garbage" }, 0.0f));   // unreadable text changes nothing
}

TEST(DesignerEditorCopyPaste, DuplicatingATabControlKeepsItsTabsAndUndoRemovesTheWholeClone)
{
    HoverFixture f;
    auto* tabs = new newui::TabControl();
    tabs->setBounds(newui::Rect(10, 10, 200, 100));
    tabs->addTab("Alpha", new newui::TabPage());
    tabs->addTab("Beta", new newui::TabPage());
    f.anchorBox->addChild(tabs);
    f.editor.viewDesignerModel().refresh();
    f.editor.viewDesignerController().selectExclusive(tabs);

    ASSERT_TRUE(f.editor.duplicateSelection());

    ASSERT_EQ(f.anchorBox->childViews().size(), 2u);
    auto* clone = dynamic_cast<newui::TabControl*>(f.anchorBox->childViews()[1]);
    ASSERT_NE(clone, nullptr);
    ASSERT_EQ(clone->tabCount(), 2u);
    EXPECT_EQ(clone->tabButton(1)->name(), "Beta");

    f.editor.undoStack().undo();
    EXPECT_EQ(f.anchorBox->childViews().size(), 1u);
}

TEST(DesignerEditorCopyPaste, NothingSelectedMeansNothingToDuplicate)
{
    HoverFixture f;
    f.editor.viewDesignerController().clearSelection();
    EXPECT_FALSE(f.editor.duplicateSelection());
    EXPECT_FALSE(f.editor.undoStack().canUndo());
}

// The designer's shortcuts (Ctrl+C/X/V/D, PageUp/PageDown, Delete) share the window with real text
// fields: they must only act while the canvas has attention, and UIInputManager's click-to-focus
// policy is what says so (a click on the canvas clears focus, a click in a field focuses it).
TEST(DesignerEditorKeyboardOwnership, TheCanvasOwnsTheKeyboardOnlyWhileNothingIsFocused)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    EXPECT_TRUE(editor.canvasOwnsKeyboard());            // nothing focused: the canvas has attention

    auto* field = new newui::TextField();                // stands in for a Properties field
    field->setVisible(true);
    editor.workspace()->addChild(field);
    root.setFocusedSubView(field);
    ASSERT_EQ(root.focusedSubView(), field);
    EXPECT_FALSE(editor.canvasOwnsKeyboard());           // the field owns Ctrl+C now, not the designer

    root.setFocusedSubView(nullptr);                     // what a canvas click resolves to
    EXPECT_TRUE(editor.canvasOwnsKeyboard());
}

// Ctrl+Z / Shift+Ctrl+Z, the toolbar buttons and the host's Edit commands all go through undo()/redo().
TEST(DesignerEditorUndoRedo, UndoAndRedoStepThroughTheStackAndKeepTheToolbarButtonsInStep)
{
    HoverFixture f;
    auto* button = new newui::Button();
    button->setBounds(newui::Rect(20, 30, 80, 24));
    f.anchorBox->addChild(button);
    f.editor.viewDesignerModel().refresh();
    f.editor.viewDesignerController().selectExclusive(button);

    EXPECT_FALSE(f.editor.undo());                                  // nothing yet
    EXPECT_FALSE(f.editor.redo());

    ASSERT_TRUE(f.editor.duplicateSelection());
    ASSERT_EQ(f.anchorBox->childViews().size(), 2u);
    EXPECT_TRUE(f.editor.workspace()->undoButton()->isEnabled());
    EXPECT_FALSE(f.editor.workspace()->redoButton()->isEnabled());

    EXPECT_TRUE(f.editor.undo());
    EXPECT_EQ(f.anchorBox->childViews().size(), 1u);
    EXPECT_FALSE(f.editor.workspace()->undoButton()->isEnabled());
    EXPECT_TRUE(f.editor.workspace()->redoButton()->isEnabled());

    EXPECT_TRUE(f.editor.redo());
    EXPECT_EQ(f.anchorBox->childViews().size(), 2u);
    EXPECT_FALSE(f.editor.redo());                                  // nothing further to redo
}

// ---------------------------------------------------------------------------
// Grid row / column verbs.
// ---------------------------------------------------------------------------

TEST(DesignerEditorGridVerbs, AddAndRemoveRowsAndColumnsAreUndoableAndOnlyOfferWhatApplies)
{
    HoverFixture f;
    auto* panel = new newui::SubView();
    panel->setVisible(true);
    panel->setBounds(newui::Rect(10, 250, 200, 100));
    panel->setLayout(std::make_unique<newui::GridLayout>());
    f.surface->addChild(panel);
    f.editor.viewDesignerModel().refresh();
    auto* grid = dynamic_cast<newui::GridLayout*>(panel->layout());

    auto editors = f.editor.createComponentEditorsFor(panel);
    ASSERT_EQ(editors.size(), 1u);
    ASSERT_EQ(editors[0]->verbCount(), 2u);            // nothing to remove yet
    EXPECT_EQ(editors[0]->verb(0), "Add Row");
    EXPECT_EQ(editors[0]->verb(1), "Add Column");

    editors[0]->executeVerb(0);
    editors[0]->executeVerb(0);
    editors[0]->executeVerb(1);
    EXPECT_EQ(grid->rows().size(), 2u);
    EXPECT_EQ(grid->columns().size(), 1u);
    EXPECT_EQ(grid->rows()[0].kind, newui::GridTrackKind::Star);
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Add Column");
    EXPECT_TRUE(f.editor.isDirty());

    ASSERT_EQ(editors[0]->verbCount(), 4u);            // remove appears once there is something to remove
    EXPECT_EQ(editors[0]->verb(2), "Remove Last Row");
    EXPECT_EQ(editors[0]->verb(3), "Remove Last Column");
    editors[0]->executeVerb(2);
    EXPECT_EQ(grid->rows().size(), 1u);
    EXPECT_EQ(f.editor.undoStack().undoDescription(), "Remove Row");

    f.editor.undoStack().undo();                        // the removal
    EXPECT_EQ(grid->rows().size(), 2u);
    f.editor.undoStack().undo();                        // the column
    EXPECT_EQ(grid->columns().size(), 0u);
    f.editor.undoStack().redo();
    EXPECT_EQ(grid->columns().size(), 1u);
}

TEST(DesignerEditorGridVerbs, ViewsWithoutAGridLayoutGetNoGridVerbsAndAGridWithAClassEditorGetsBoth)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    HoverFixture f;
    EXPECT_TRUE(f.editor.createComponentEditorsFor(f.anchorBox).empty());   // Anchor layout, no class editor

    auto* tabs = new newui::TabControl();
    tabs->setBounds(newui::Rect(10, 10, 100, 60));
    f.surface->addChild(tabs);
    auto editors = f.editor.createComponentEditorsFor(tabs);
    ASSERT_EQ(editors.size(), 1u);                       // TabControl's own; its layout is Flex, not Grid
    EXPECT_NE(dynamic_cast<CodeToolsVsix::TabControlEditor*>(editors[0].get()), nullptr);
}

TEST(DesignerEditor, EditComponentOpensTheDefaultPropertyInThePropertiesGrid)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    auto* button = new newui::Button();
    button->setText("OK");
    button->setVisible(true);
    button->setBounds(newui::Rect(10, 10, 80, 24));
    editor.workspace()->rootViewProxy()->addChild(button);
    editor.viewDesignerController().selectExclusive(button);

    // No RunLoop in tests, so the grid edit runs inline.
    editor.editComponent(button);

    CodeToolsVsix::PropertiesGrid* grid = editor.workspace()->propertiesPane();
    std::optional<std::vector<std::size_t>> path = grid->treeView()->selectedPath();
    ASSERT_TRUE(path.has_value());
    ASSERT_EQ(path->size(), 1u);
    const newui::reflection::Property* property = grid->model().nodeAt(*path).property;
    ASSERT_NE(property, nullptr);
    EXPECT_EQ(property->name(), "text");
    ASSERT_EQ(grid->treeView()->childViews().size(), 1u);
    auto* field = dynamic_cast<newui::TextField*>(grid->treeView()->childViews()[0]);
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(root.focusedSubView(), field);
    ASSERT_EQ(field->selection().ranges().size(), 1u);
    EXPECT_EQ(field->selection().ranges()[0].start(), 0u);
    EXPECT_EQ(field->selection().ranges()[0].length(), 2u);
}

namespace
{
    // A heap root (as a document tab has) holding a designer host with a selected button and its text open in the
    // Properties grid.
    struct HostedDesigner
    {
        HostedDesigner()
        {
            CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
            CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
            root = new newui::RootView(nullptr, newui::Rect(0, 0, 10, 10), "tabRoot");
            host = std::make_unique<CodeToolsVsix::DesignerEditor>(root);
            root->setBounds(newui::Rect(0, 0, 1400, 700));
            CodeToolsVsix::DesignerView& view = *host->designer();
            auto* button = new newui::Button();
            button->setText("OK");
            button->setVisible(true);
            button->setBounds(newui::Rect(10, 10, 80, 24));
            view.workspace()->rootViewProxy()->addChild(button);
            view.viewDesignerController().selectExclusive(button);
            view.editComponent(button);
        }

        void destroyRoot()
        {
            root->destroy();
            delete root;
            root = nullptr;
        }

        newui::RootView* root = nullptr;
        std::unique_ptr<CodeToolsVsix::DesignerEditor> host;
    };
}

// testharness's tab close: the host goes, then the tab destroys its RootView. The designer goes with the root, its
// panes before its own members.
TEST(DesignerEditor, ClosingATabFreesTheDesignerWithItsRootAfterTheHost)
{
    HostedDesigner tab;
    ASSERT_NE(tab.host->designer(), nullptr);
    ASSERT_NE(tab.root->focusedSubView(), nullptr) << "a Properties edit is open";
    bool freed = false;
    tab.host->designer()->onFreeing().add([&freed](newui::Component&) {
        freed = true;
        return newui::SyncReturn::Handled;
    });

    tab.host.reset();
    EXPECT_FALSE(freed) << "the root owns the designer, not the host";
    tab.destroyRoot();
    EXPECT_TRUE(freed);
}

// The other order: the root goes while the host is still alive. The host is told and stops reaching the designer.
TEST(DesignerEditor, AHostWhoseRootWentFirstNoLongerReachesTheDesigner)
{
    HostedDesigner tab;
    tab.destroyRoot();

    EXPECT_EQ(tab.host->designer(), nullptr);
    EXPECT_FALSE(tab.host->isDirty());
    EXPECT_TRUE(tab.host->currentPath().empty());
    tab.host.reset();
}

// A selected control that is freed leaves the selection, and the listeners hear about it.
TEST(DesignerEditor, AFreedSelectedControlLeavesTheSelection)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    auto* kept = new newui::SubView();
    auto* doomed = new newui::SubView();
    editor.workspace()->rootViewProxy()->addChild(kept);
    editor.workspace()->rootViewProxy()->addChild(doomed);
    editor.viewDesignerController().setSelection({kept, doomed});
    int changes = 0;
    editor.viewDesignerController().onSelectionChanged.add([&changes](CodeToolsVsix::ViewDesignerController&) {
        ++changes;
        return newui::SyncReturn::Handled;
    });

    doomed->free();

    EXPECT_EQ(editor.viewDesignerController().selected(), std::vector<newui::SubView*>{kept});
    EXPECT_EQ(editor.viewDesignerController().primary(), kept);
    EXPECT_EQ(changes, 1);
}

// The outline model forgets a source that is freed before it (the designer frees its model before its panes).
TEST(DesignerEditor, TheOutlineModelForgetsAFreedSource)
{
    TestOwner owner;
    auto* outline = owner.make<CodeToolsVsix::DocumentOutlineModel>();
    auto* source = owner.make<CodeToolsVsix::ViewDesignerModel>();
    outline->setSource(source);
    ASSERT_EQ(outline->source(), source);

    source->free();

    EXPECT_EQ(outline->source(), nullptr);
    EXPECT_EQ(outline->childCount({}), 0u);
}

// The menu designer lets go of a MenuBar that is freed while it is open, dropping an open edit.
TEST(MenuDesigner, AFreedOpenBarClosesTheDesigner)
{
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    auto* bar = new newui::MenuBar();
    bar->setBounds(newui::Rect(10, 10, 400, 28));
    auto* file = new newui::MenuItem("File");
    file->addChild(new newui::MenuItem("Open"));
    bar->addMenu(file);
    editor.workspace()->rootViewProxy()->addChild(bar);
    editor.viewDesignerController().selectExclusive(bar);
    editor.menuDesigner()->select(file);
    ASSERT_EQ(editor.menuDesigner()->menuBar(), bar);
    ASSERT_FALSE(editor.menuDesigner()->visibleColumns().empty());
    editor.menuDesigner()->beginEdit(file, 1);   // an edit left open
    editor.menuDesigner()->editField()->setText(u"Unsaved");

    bar->free();

    EXPECT_FALSE(editor.undoStack().canUndo()) << "nothing is committed into the bar as it goes";
    EXPECT_FALSE(editor.menuDesigner()->isEditing());
    EXPECT_EQ(editor.menuDesigner()->menuBar(), nullptr);
    EXPECT_EQ(editor.menuDesigner()->selectedItem(), nullptr);
    EXPECT_EQ(editor.viewDesignerController().primary(), nullptr);
    EXPECT_TRUE(editor.menuDesigner()->visibleColumns().empty());
}

TEST(DesignerEditor, EditComponentOnATabSwitchesToItAndOpensItsPageTitle)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    ASSERT_NE(editor.workspace(), nullptr);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    auto* tabs = new newui::TabControl();
    tabs->setVisible(true);
    tabs->setBounds(newui::Rect(10, 10, 300, 200));
    editor.workspace()->rootViewProxy()->addChild(tabs);
    for (int i = 0; i < 2; ++i) {
        auto* page = new newui::TabPage();
        page->setVisible(true);
        tabs->addTab("Tab " + std::to_string(i + 1), page);
    }
    tabs->selectTab(0);
    editor.viewDesignerController().selectExclusive(tabs);

    newui::Rect secondTab = CodeToolsVsix::SelectionOverlay::boundsInRootView(tabs->tabButton(1));
    ASSERT_GT(secondTab.size().width, 0.0f);
    editor.editComponent(tabs, newui::Point(secondTab.left() + 2.0f, secondTab.top() + 2.0f));

    EXPECT_EQ(tabs->selectedIndex(), 1u);
    EXPECT_EQ(editor.viewDesignerController().primary(), tabs->page(1));
    CodeToolsVsix::PropertiesGrid* grid = editor.workspace()->propertiesPane();
    std::optional<std::vector<std::size_t>> path = grid->treeView()->selectedPath();
    ASSERT_TRUE(path.has_value());
    const newui::reflection::Property* property = grid->model().nodeAt(*path).property;
    ASSERT_NE(property, nullptr);
    EXPECT_EQ(property->name(), "title");
}

TEST(DesignerEditor, EditComponentOnATabControlWithNoTabsDoesNothing)
{
    CodeToolsVsix::ComponentEditorRegistry::instance().registerBuiltinEditors();
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    auto* tabs = new newui::TabControl();
    tabs->setVisible(true);
    tabs->setBounds(newui::Rect(10, 10, 300, 200));
    editor.workspace()->rootViewProxy()->addChild(tabs);
    editor.viewDesignerController().selectExclusive(tabs);

    editor.editComponent(tabs, newui::Point(20, 20));

    EXPECT_EQ(editor.viewDesignerController().primary(), tabs);
    EXPECT_FALSE(editor.workspace()->propertiesPane()->treeView()->selectedPath().has_value());
}

namespace
{
    // A designer with a MenuBar on its surface: File (Open, Recent > a.txt, -, Exit) and Edit.
    struct MenuDesignerFixture
    {
        MenuDesignerFixture() : root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"), testDesigner(root), editor(testDesigner.view())
        {
            CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
            root.setBounds(newui::Rect(0, 0, 1400, 700));
            bar = new newui::MenuBar();
            bar->setBounds(newui::Rect(10, 10, 400, 28));
            file = new newui::MenuItem("&File");
            open = file->addChild(new newui::MenuItem("Open"));
            recent = file->addChild(new newui::MenuItem("Recent"));
            recent->addChild(new newui::MenuItem("a.txt"));
            file->addChild(newui::MenuItem::Separator());
            file->addChild(new newui::MenuItem("Exit"));
            bar->addMenu(file);
            edit = new newui::MenuItem("Edit");
            bar->addMenu(edit);
            editor.workspace()->rootViewProxy()->addChild(bar);
            bar->updateLayout();
        }

        CodeToolsVsix::MenuDesigner& designer() { return *editor.menuDesigner(); }

        newui::RootView root;
        TestDesigner testDesigner;
        CodeToolsVsix::DesignerView& editor;
        newui::MenuBar* bar = nullptr;
        newui::MenuItem* file = nullptr;
        newui::MenuItem* open = nullptr;
        newui::MenuItem* recent = nullptr;
        newui::MenuItem* edit = nullptr;
    };
}

TEST(MenuDesigner, SelectingAMenuBarOpensItWithAPlaceholderAfterTheLastMenu)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    ASSERT_TRUE(f.designer().isOpen());
    EXPECT_EQ(f.designer().menuBar(), f.bar);
    EXPECT_TRUE(f.designer().visibleColumns().empty());
    ASSERT_NE(f.designer().barPlaceholder(), nullptr);
    ASSERT_TRUE(f.designer().barPlaceholder()->isVisible());

    newui::Rect lastButton = CodeToolsVsix::SelectionOverlay::boundsInRootView(f.bar->childViews().back());
    newui::Rect placeholder = CodeToolsVsix::SelectionOverlay::boundsInRootView(f.designer().barPlaceholder());
    EXPECT_GE(placeholder.left(), lastButton.right());
    EXPECT_TRUE(f.designer().contains(newui::Point(placeholder.left() + 4, placeholder.top() + 4)));
}

TEST(MenuDesigner, SelectingATopLevelMenuShowsItsItemsBelowItsButtonAndInTheGrid)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().select(f.file);

    std::vector<CodeToolsVsix::MenuColumnView*> columns = f.designer().visibleColumns();
    ASSERT_EQ(columns.size(), 1u);
    EXPECT_EQ(columns[0]->menu(), f.file);
    newui::Rect fileButton = CodeToolsVsix::SelectionOverlay::boundsInRootView(f.bar->childViews()[0]);
    newui::Rect column = CodeToolsVsix::SelectionOverlay::boundsInRootView(columns[0]);
    EXPECT_FLOAT_EQ(column.left(), fileButton.left());
    EXPECT_FLOAT_EQ(column.top(), CodeToolsVsix::SelectionOverlay::boundsInRootView(f.bar).bottom());

    EXPECT_EQ(f.editor.workspace()->propertiesPane()->selected(), f.file);
    EXPECT_EQ(f.editor.viewDesignerController().primary(), f.bar) << "the canvas selection stays on the bar";
}

TEST(MenuDesigner, SelectingAnItemWithASubmenuOpensItBesideItsRow)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().select(f.recent);

    std::vector<CodeToolsVsix::MenuColumnView*> columns = f.designer().visibleColumns();
    ASSERT_EQ(columns.size(), 2u);
    EXPECT_EQ(columns[0]->menu(), f.file);
    EXPECT_EQ(columns[1]->menu(), f.recent);
    newui::Rect first = CodeToolsVsix::SelectionOverlay::boundsInRootView(columns[0]);
    newui::Rect second = CodeToolsVsix::SelectionOverlay::boundsInRootView(columns[1]);
    EXPECT_LT(second.left(), first.right());   // overlaps by a hair, like a native cascade
    EXPECT_FLOAT_EQ(second.top(), first.top() + columns[0]->rowTop(1) - 2.0f);
}

TEST(MenuDesigner, SelectingALeafOpensNoSubmenu)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().select(f.open);

    ASSERT_EQ(f.designer().visibleColumns().size(), 1u);
    EXPECT_EQ(f.designer().visibleColumns()[0]->menu(), f.file);
    EXPECT_EQ(f.editor.workspace()->propertiesPane()->selected(), f.open);
}

TEST(MenuDesigner, SelectingAnotherControlClosesIt)
{
    MenuDesignerFixture f;
    auto* other = new newui::SubView();
    other->setVisible(true);
    other->setBounds(newui::Rect(10, 200, 50, 50));
    f.editor.workspace()->rootViewProxy()->addChild(other);
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.recent);

    f.editor.viewDesignerController().selectExclusive(other);

    EXPECT_FALSE(f.designer().isOpen());
    EXPECT_TRUE(f.designer().visibleColumns().empty());
    EXPECT_FALSE(f.designer().barPlaceholder()->isVisible());
    EXPECT_EQ(f.editor.workspace()->propertiesPane()->selected(), other);
}

TEST(MenuDesigner, TopLevelMenuAtMapsBarButtonsToTheirMenus)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    newui::Rect editButton = CodeToolsVsix::SelectionOverlay::boundsInRootView(f.bar->childViews()[1]);
    EXPECT_EQ(f.designer().topLevelMenuAt(newui::Point(editButton.left() + 3, editButton.top() + 3)), f.edit);
    EXPECT_EQ(f.designer().topLevelMenuAt(newui::Point(5, 600)), nullptr);
}

TEST(MenuDesigner, AColumnRowMapsPointsToItemsAndThePlaceholder)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.file);
    CodeToolsVsix::MenuColumnView* column = f.designer().visibleColumns()[0];

    EXPECT_EQ(column->rowAt(newui::Point(10, column->rowTop(1) + 2)), 1u);
    EXPECT_EQ(column->rowAt(newui::Point(10, column->rowTop(4) + 2)), 4u) << "row 4 is the Type Here placeholder";
    EXPECT_LT(column->rowTop(3) - column->rowTop(2), CodeToolsVsix::MenuColumnView::kRowHeight) << "row 2 is a separator";
}

TEST(MenuDesignerEditing, TypingIntoTheBarPlaceholderCreatesAMenuAndMovesIntoIt)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    const std::size_t before = f.bar->menus().size();

    f.designer().beginEdit(&f.bar->root(), before);
    ASSERT_TRUE(f.designer().isEditing());
    newui::TextField* field = f.designer().editField();
    EXPECT_EQ(f.root.focusedSubView(), field);
    EXPECT_EQ(field->bounds(), f.designer().barPlaceholder()->bounds()) << "the field sits over the placeholder";

    field->setText(u"View");
    f.designer().commitEdit(true);

    ASSERT_EQ(f.bar->menus().size(), before + 1);
    newui::MenuItem* view = f.bar->menus().back();
    EXPECT_EQ(view->text(), "View");
    EXPECT_EQ(f.bar->childViews().size(), before + 1) << "a button for the new menu";
    EXPECT_EQ(f.designer().selectedItem(), view);
    EXPECT_TRUE(f.designer().isEditing()) << "Enter moves on to the new menu's first placeholder";
    EXPECT_TRUE(f.editor.isDirty());

    field->setText(u"Zoom");
    f.designer().commitEdit(true);
    field->setText(u"-");
    f.designer().commitEdit(true);
    field->setText(u"");
    f.designer().commitEdit(true);   // empty: nothing more, editing ends

    ASSERT_EQ(view->children().size(), 2u);
    EXPECT_EQ(view->children()[0]->text(), "Zoom");
    EXPECT_TRUE(view->children()[1]->isSeparator());
    EXPECT_FALSE(f.designer().isEditing());
    EXPECT_NE(f.root.focusedSubView(), field);
}

TEST(MenuDesignerEditing, AddingAnItemIsUndoableAndRedoable)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    newui::MenuItem* help = f.designer().insertItem(&f.bar->root(), f.bar->menus().size(), "Help");
    ASSERT_EQ(f.bar->menus().size(), 3u);

    ASSERT_TRUE(f.editor.undoStack().canUndo());
    f.editor.undoStack().undo();
    EXPECT_EQ(f.bar->menus().size(), 2u);
    EXPECT_EQ(f.bar->childViews().size(), 2u);

    f.editor.undoStack().redo();
    ASSERT_EQ(f.bar->menus().size(), 3u);
    EXPECT_EQ(f.bar->menus()[2], help);
}

TEST(MenuDesignerEditing, RenamingAnItemIsUndoable)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.file);

    f.designer().beginEdit(f.file, 0);   // "Open"
    ASSERT_TRUE(f.designer().isEditing());
    EXPECT_EQ(f.designer().editField()->text(), u"Open");
    EXPECT_EQ(f.designer().selectedItem(), f.open);
    f.designer().editField()->setText(u"Open...");
    f.designer().commitEdit(false);

    EXPECT_EQ(f.open->text(), "Open...");
    EXPECT_FALSE(f.designer().isEditing());
    f.editor.undoStack().undo();
    EXPECT_EQ(f.open->text(), "Open");
}

TEST(MenuDesignerEditing, CancelLeavesTheMenuUnchanged)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.file);
    const std::size_t count = f.file->children().size();

    f.designer().beginEdit(f.file, count);
    f.designer().editField()->setText(u"Print");
    f.designer().cancelEdit();

    EXPECT_EQ(f.file->children().size(), count);
    EXPECT_FALSE(f.designer().isEditing());
    EXPECT_FALSE(f.editor.undoStack().canUndo());
}

TEST(MenuDesignerEditing, RenamingATopLevelMenuRelabelsItsButton)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().renameItem(f.edit, "Edit2");

    EXPECT_EQ(f.bar->childViews()[1]->name(), "Edit2");
}

TEST(MenuDesignerStructure, DeleteRemovesTheItemSelectsTheNextAndUndoRestoresItInPlace)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);

    f.designer().deleteItem(f.open);

    ASSERT_EQ(f.file->children().size(), 3u);
    EXPECT_EQ(f.file->children()[0], f.recent);
    EXPECT_EQ(f.designer().selectedItem(), f.recent);
    EXPECT_TRUE(f.editor.isDirty());

    f.editor.undoStack().undo();
    ASSERT_EQ(f.file->children().size(), 4u);
    EXPECT_EQ(f.file->children()[0], f.open);
}

TEST(MenuDesignerStructure, DeletingATopLevelMenuRemovesItsButton)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.edit);

    f.designer().deleteItem(f.edit);

    EXPECT_EQ(f.bar->menus().size(), 1u);
    EXPECT_EQ(f.bar->childViews().size(), 1u);
    EXPECT_EQ(f.designer().selectedItem(), f.file);
}

TEST(MenuDesignerStructure, InsertBeforeAddsANewItemAboveAndStartsRenamingIt)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.recent);

    newui::MenuItem* created = f.designer().insertBefore(f.recent);

    ASSERT_NE(created, nullptr);
    EXPECT_EQ(f.file->children()[1], created);
    EXPECT_EQ(f.file->children()[2], f.recent);
    EXPECT_EQ(created->text(), "New Item");
    EXPECT_EQ(f.designer().selectedItem(), created);
    ASSERT_TRUE(f.designer().isEditing());
    EXPECT_EQ(f.designer().editField()->text(), u"New Item");

    f.designer().editField()->setText(u"Save");
    f.designer().commitEdit(false);
    EXPECT_EQ(created->text(), "Save");
}

TEST(MenuDesignerStructure, InsertSeparatorAddsOneAboveAndKeepsTheSelection)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.recent);

    newui::MenuItem* created = f.designer().insertBefore(f.recent, true);

    ASSERT_NE(created, nullptr);
    EXPECT_TRUE(created->isSeparator());
    EXPECT_EQ(f.file->children()[1], created);
    EXPECT_EQ(f.designer().selectedItem(), f.recent);
    EXPECT_FALSE(f.designer().isEditing());
}

TEST(MenuDesignerStructure, CreateSubmenuOnALeafAddsAFirstItemAndRenamesIt)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);

    f.designer().createSubmenu(f.open);

    ASSERT_EQ(f.open->children().size(), 1u);
    EXPECT_EQ(f.designer().selectedItem(), f.open->children()[0]);
    EXPECT_TRUE(f.designer().isEditing());
    ASSERT_EQ(f.designer().visibleColumns().size(), 2u);
    EXPECT_EQ(f.designer().visibleColumns()[1]->menu(), f.open);
}

TEST(MenuDesignerStructure, CreateSubmenuOnAnItemWithOneSelectsItsFirstItem)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.recent);

    f.designer().createSubmenu(f.recent);

    EXPECT_EQ(f.recent->children().size(), 1u);
    EXPECT_EQ(f.designer().selectedItem(), f.recent->children()[0]);
    EXPECT_FALSE(f.designer().isEditing());
    EXPECT_FALSE(f.editor.undoStack().canUndo());
}

TEST(MenuDesignerStructure, ArrowNavigationSkipsSeparatorsWrapsAndCrossesMenus)
{
    MenuDesignerFixture f;
    using D = CodeToolsVsix::MenuDesigner::Direction;
    newui::MenuItem* exitItem = f.file->children()[3];
    newui::MenuItem* aTxt = f.recent->children()[0];
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().select(f.file);
    f.designer().moveSelection(D::Down);
    EXPECT_EQ(f.designer().selectedItem(), f.open) << "Down from a bar menu opens it";
    f.designer().moveSelection(D::Down);
    EXPECT_EQ(f.designer().selectedItem(), f.recent);
    f.designer().moveSelection(D::Down);
    EXPECT_EQ(f.designer().selectedItem(), exitItem) << "skips the separator";
    f.designer().moveSelection(D::Down);
    EXPECT_EQ(f.designer().selectedItem(), f.open) << "wraps";
    f.designer().moveSelection(D::Up);
    EXPECT_EQ(f.designer().selectedItem(), exitItem);

    f.designer().select(f.recent);
    f.designer().moveSelection(D::Right);
    EXPECT_EQ(f.designer().selectedItem(), aTxt) << "Right enters a submenu";
    f.designer().moveSelection(D::Left);
    EXPECT_EQ(f.designer().selectedItem(), f.recent) << "Left leaves it";

    f.designer().select(f.open);
    f.designer().moveSelection(D::Right);
    EXPECT_EQ(f.designer().selectedItem(), f.edit) << "Right on a leaf moves to the next bar menu";
    f.designer().moveSelection(D::Left);
    EXPECT_EQ(f.designer().selectedItem(), f.file);
}

TEST(MenuDesignerDrag, MoveItemReordersWithinAMenuAndUndoRestores)
{
    MenuDesignerFixture f;
    newui::MenuItem* exitItem = f.file->children()[3];
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().moveItem(f.open, f.file, 4);   // after Exit (index counted before the move)
    EXPECT_EQ(f.file->children().back(), f.open);
    EXPECT_EQ(f.file->children()[2], exitItem);

    f.designer().moveItem(f.open, f.file, 0);   // back to the top
    EXPECT_EQ(f.file->children()[0], f.open);

    f.editor.undoStack().undo();
    EXPECT_EQ(f.file->children().back(), f.open);
    f.editor.undoStack().undo();
    EXPECT_EQ(f.file->children()[0], f.open);
}

TEST(MenuDesignerDrag, MoveItemCarriesAnItemIntoAnotherMenuOrOntoTheBar)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().moveItem(f.open, f.edit, 0);
    EXPECT_EQ(f.open->parent(), f.edit);
    EXPECT_EQ(f.file->children().size(), 3u);

    f.designer().moveItem(f.recent, &f.bar->root(), 1);   // between File and Edit
    ASSERT_EQ(f.bar->menus().size(), 3u);
    EXPECT_EQ(f.bar->menus()[1], f.recent);
    EXPECT_EQ(f.bar->childViews().size(), 3u) << "a button for the new top-level menu";

    f.editor.undoStack().undo();
    EXPECT_EQ(f.recent->parent(), f.file);
    EXPECT_EQ(f.bar->childViews().size(), 2u);
}

TEST(MenuDesignerDrag, MoveItemRefusesADropIntoItsOwnSubmenu)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().moveItem(f.file, f.recent, 0);

    EXPECT_EQ(f.file->parent(), &f.bar->root());
    EXPECT_FALSE(f.editor.undoStack().canUndo());
}

TEST(MenuDesignerDrag, DropTargetsFollowRowHalvesAndBarButtonHalves)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);
    CodeToolsVsix::MenuColumnView* column = f.designer().visibleColumns()[0];
    const newui::Rect c = CodeToolsVsix::SelectionOverlay::boundsInRootView(column);
    f.designer().armDrag(f.open, newui::Point(c.left() + 10, c.top() + 10));

    auto upperOfRecent = f.designer().dropTargetAt(newui::Point(c.left() + 20, c.top() + column->rowTop(1) + 3));
    ASSERT_TRUE(upperOfRecent.has_value());
    EXPECT_EQ(upperOfRecent->parent, f.file);
    EXPECT_EQ(upperOfRecent->index, 1u);
    auto lowerOfRecent = f.designer().dropTargetAt(newui::Point(c.left() + 20, c.top() + column->rowTop(2) - 3));
    ASSERT_TRUE(lowerOfRecent.has_value());
    EXPECT_EQ(lowerOfRecent->index, 2u);

    const newui::Rect editButton = CodeToolsVsix::SelectionOverlay::boundsInRootView(f.bar->childViews()[1]);
    auto leftOfEdit = f.designer().dropTargetAt(newui::Point(editButton.left() + 2, editButton.top() + 5));
    ASSERT_TRUE(leftOfEdit.has_value());
    EXPECT_EQ(leftOfEdit->parent, &f.bar->root());
    EXPECT_EQ(leftOfEdit->index, 1u);

    EXPECT_FALSE(f.designer().dropTargetAt(newui::Point(5, 650)).has_value()) << "nowhere near the menus";
    f.designer().cancelDrag();
}

TEST(MenuDesignerDrag, ADragMovesTheItemShowsAMarkAndAShortPressIsJustAClick)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);
    CodeToolsVsix::MenuColumnView* column = f.designer().visibleColumns()[0];
    const newui::Rect c = CodeToolsVsix::SelectionOverlay::boundsInRootView(column);
    const newui::Point press(c.left() + 20, c.top() + column->rowTop(0) + 5);

    f.designer().armDrag(f.open, press);
    f.designer().dragTo(newui::Point(press.x + 1, press.y + 1));
    EXPECT_FALSE(f.designer().isDragActive()) << "under the threshold";
    f.designer().endDrag(newui::Point(press.x + 1, press.y + 1));
    EXPECT_EQ(f.file->children()[0], f.open);
    EXPECT_FALSE(f.editor.undoStack().canUndo());

    const newui::Point belowExit(c.left() + 20, c.top() + column->rowTop(4) - 2);
    f.designer().armDrag(f.open, press);
    f.designer().dragTo(belowExit);
    EXPECT_TRUE(f.designer().isDragActive());
    ASSERT_NE(f.designer().dropMark(), nullptr);
    EXPECT_TRUE(f.designer().dropMark()->isVisible());
    f.designer().endDrag(belowExit);

    EXPECT_EQ(f.file->children().back(), f.open);
    EXPECT_FALSE(f.designer().dropMark()->isVisible());
    EXPECT_EQ(f.designer().selectedItem(), f.open);
}

TEST(MenuDesignerPolish, TheOpenMenusBarButtonIsHighlighted)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.recent);

    ASSERT_NE(f.designer().barHighlight(), nullptr);
    EXPECT_TRUE(f.designer().barHighlight()->isVisible());
    EXPECT_EQ(CodeToolsVsix::SelectionOverlay::boundsInRootView(f.designer().barHighlight()),
        CodeToolsVsix::SelectionOverlay::boundsInRootView(f.bar->childViews()[0]));

    f.designer().select(nullptr);
    EXPECT_FALSE(f.designer().barHighlight()->isVisible());
}

// testharness destroys the editor on close, then the frame destroys its RootView (canvas well and
// all). That teardown used to lay the tree out again and reach a canvas-well listener pointing at
// the dead editor.
TEST(MenuDesigner, TheDesignerCanBeFreedWhileItsRootViewLivesOn)
{
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    auto* editor = CodeToolsVsix::DesignerView::create(root);
    root.setBounds(newui::Rect(0, 0, 1400, 700));

    auto* bar = new newui::MenuBar();
    bar->setBounds(newui::Rect(10, 10, 400, 28));
    auto* file = new newui::MenuItem("File");
    file->addChild(new newui::MenuItem("Open"));
    bar->addMenu(file);
    editor->workspace()->rootViewProxy()->addChild(bar);
    editor->viewDesignerController().selectExclusive(bar);
    editor->menuDesigner()->select(file);
    editor->menuDesigner()->beginEdit(file, 1);   // an edit left open
    editor->menuDesigner()->editField()->setText(u"Unsaved");

    // The document goes with the designer: count file's items as it is freed.
    std::size_t itemsWhenFreed = 0;
    file->onFreeing().add([&itemsWhenFreed, file](newui::Component&) {
        itemsWhenFreed = file->children().size();
        return newui::SyncReturn::Handled;
    });
    editor->free();
    EXPECT_EQ(itemsWhenFreed, 1u) << "an open edit is dropped, not committed, on teardown";
    root.destroy();   // what the frame does next - its teardown used to lay out the canvas well
}

TEST(MenuDesignerEditing, EnterAfterRenamingANewSubmenuItemMovesToTheNextRow)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);

    f.designer().createSubmenu(f.open);   // "New Item", being renamed
    f.designer().editField()->setText(u"Recent A");
    f.designer().commitEdit(true);

    ASSERT_TRUE(f.designer().isEditing()) << "Enter moves on to the submenu's Type Here row";
    EXPECT_EQ(f.designer().editField()->text(), u"");
    f.designer().editField()->setText(u"Recent B");
    f.designer().commitEdit(true);

    ASSERT_EQ(f.open->children().size(), 2u);
    EXPECT_EQ(f.open->children()[0]->text(), "Recent A");
    EXPECT_EQ(f.open->children()[1]->text(), "Recent B");
}

TEST(MenuDesignerEditing, EnterAfterRenamingAMiddleItemMovesToRenameTheNextOne)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);

    f.designer().beginEdit(f.file, 0);   // rename Open
    f.designer().commitEdit(true);

    ASSERT_TRUE(f.designer().isEditing());
    EXPECT_EQ(f.designer().selectedItem(), f.recent);
    EXPECT_EQ(f.designer().editField()->text(), u"Recent");
}

TEST(MenuDesignerEditing, CreateSubmenuOpensTheNewItemWithAllItsTextSelected)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);

    f.designer().createSubmenu(f.open);

    newui::TextField* field = f.designer().editField();
    ASSERT_TRUE(f.designer().isEditing());
    ASSERT_EQ(field->selection().ranges().size(), 1u);
    EXPECT_EQ(field->selection().ranges()[0].start(), 0u);
    EXPECT_EQ(field->selection().ranges()[0].length(), field->text().size());
}

TEST(MenuDesignerNames, NewItemsGetUniqueNamesFromTheirCaptions)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    newui::MenuItem* saveAs = f.designer().insertItem(f.file, 0, "Save &As...");
    newui::MenuItem* open2 = f.designer().insertItem(f.file, 0, "Open");
    newui::MenuItem* separator = f.designer().insertItem(f.file, 0, "-");
    newui::MenuItem* digits = f.designer().insertItem(f.file, 0, "123");

    EXPECT_EQ(saveAs->name(), "saveAs1");
    EXPECT_EQ(open2->name(), "open2") << "the fixture's own Open was named open1 when the bar opened";
    EXPECT_EQ(separator->name(), "separator2") << "the fixture's File menu already has separator1";
    EXPECT_EQ(digits->name(), "menuItem1") << "not a valid identifier start";
}

TEST(MenuDesignerNames, OpeningABarNamesItsUnnamedItemsAndKeepsLoadedNames)
{
    MenuDesignerFixture f;
    f.edit->setName("editMenu");   // as if loaded from a file

    f.editor.viewDesignerController().selectExclusive(f.bar);

    EXPECT_EQ(f.file->name(), "file1");
    EXPECT_EQ(f.open->name(), "open1");
    EXPECT_EQ(f.edit->name(), "editMenu");
    EXPECT_TRUE(f.root.nameManager().isTaken("editMenu"));
}

TEST(MenuDesignerNames, APlaceholderItemIsRenamedFromItsFirstCaptionAndUndoRestoresIt)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);
    f.designer().select(f.open);

    f.designer().createSubmenu(f.open);   // "New Item"
    newui::MenuItem* created = f.open->children()[0];
    EXPECT_EQ(created->name(), "newItem1");
    f.designer().editField()->setText(u"Recent Files");
    f.designer().commitEdit(false);

    EXPECT_EQ(created->name(), "recentFiles1");
    f.editor.undoStack().undo();
    EXPECT_EQ(created->name(), "newItem1");
    EXPECT_EQ(created->text(), "New Item");
}

TEST(MenuDesignerNames, RenamingARealItemKeepsItsName)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);

    f.designer().renameItem(f.open, "Open File");

    EXPECT_EQ(f.open->name(), "open1");
}

namespace
{
    void collectMenuItemNames(const newui::MenuItem& parent, std::vector<std::string>& out)
    {
        for (const newui::MenuItem* item : parent.children()) {
            out.push_back(item->name());
            collectMenuItemNames(*item, out);
        }
    }
}

TEST(MenuDesignerNames, DuplicatingAMenuBarGivesTheCopysItemsUniqueNames)
{
    MenuDesignerFixture f;
    f.editor.viewDesignerController().selectExclusive(f.bar);   // names the items: file1, open1, ...
    std::vector<std::string> originalNames;
    collectMenuItemNames(f.bar->root(), originalNames);

    ASSERT_TRUE(f.editor.duplicateSelection());

    const auto& surfaceChildren = f.editor.workspace()->rootViewProxy()->childViews();
    auto* copy = dynamic_cast<newui::MenuBar*>(surfaceChildren.back());
    ASSERT_NE(copy, nullptr);
    ASSERT_NE(copy, f.bar);
    std::vector<std::string> copyNames;
    collectMenuItemNames(copy->root(), copyNames);
    ASSERT_EQ(copyNames.size(), originalNames.size());
    for (const std::string& name : copyNames) {
        EXPECT_FALSE(name.empty());
        EXPECT_EQ(std::find(originalNames.begin(), originalNames.end(), name), originalNames.end()) << name;
    }
    EXPECT_EQ(copy->menus()[0]->name(), "file2");
}

TEST(MenuDesignerNames, PastingABarWhoseOriginalWasNeverOpenedStillAvoidsItsNames)
{
    MenuDesignerFixture f;
    f.file->setName("fileMenu");   // as loaded from a file, never opened in the menu designer

    newui::MenuBar copy;
    copy.addMenu(new newui::MenuItem("File"));
    copy.menus()[0]->setName("fileMenu");
    CodeToolsVsix::DesignerClipboard::uniquifyNames(copy, f.root);

    EXPECT_NE(copy.menus()[0]->name(), "fileMenu");
    EXPECT_EQ(copy.menus()[0]->name(), "file1");
}

TEST(DesignerPasteText, EditedBoundsInPastedTextAreRespectedUnderAnAnchorLayout)
{
    newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
    TestDesigner testDesigner(root);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    root.setBounds(newui::Rect(0, 0, 1400, 700));
    newui::RootViewProxy* surface = editor.workspace()->rootViewProxy();

    auto* original = new newui::Button();
    original->setText("OK");
    original->setBounds(newui::Rect(10, 20, 80, 24));
    surface->addChild(original);
    std::string text = CodeToolsVsix::DesignerClipboard::serialize(*original);

    // What a user does in Notepad: move bounds.pos, leave layoutParams' margins alone.
    auto replaceFirst = [&text](const std::string& from, const std::string& to) {
        const std::size_t at = text.find(from, text.find("bounds"));
        ASSERT_NE(at, std::string::npos) << from;
        text.replace(at, from.size(), to);
    };
    replaceFirst("x: 10", "x: 200");
    replaceFirst("y: 20", "y: 150");

    ASSERT_TRUE(editor.pasteSerializedViews({ text }, 0.0f));
    newui::SubView* pasted = surface->childViews().back();
    ASSERT_NE(pasted, original);
    EXPECT_FLOAT_EQ(pasted->bounds().left(), 200.0f);
    EXPECT_FLOAT_EQ(pasted->bounds().top(), 150.0f);
}

namespace
{
    struct SourceFixture
    {
        SourceFixture() : root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot"), testDesigner(root), editor(testDesigner.view())
        {
            CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
            root.setBounds(newui::Rect(0, 0, 1400, 700));
            button = new newui::Button();
            button->setName("okButton");
            button->setText("OK");
            button->setBounds(newui::Rect(10, 20, 80, 24));
            editor.workspace()->rootViewProxy()->addChild(button);
        }

        CodeToolsVsix::SourceView& source() { return *editor.workspace()->sourceView(); }
        newui::RootViewProxy& surface() { return *editor.workspace()->rootViewProxy(); }

        newui::RootView root;
        TestDesigner testDesigner;
        CodeToolsVsix::DesignerView& editor;
        newui::Button* button = nullptr;
    };

    void replaceOnce(std::string& text, const std::string& from, const std::string& to)
    {
        const std::size_t at = text.find(from);
        ASSERT_NE(at, std::string::npos) << from;
        text.replace(at, from.size(), to);
    }
}

TEST(DesignerSourceClipboard, CopyCutAndPasteOnTheSourcePageActOnTheText)
{
    SourceFixture f;
    f.editor.setSourceMode(true);
    newui::TextFoldingControl* text = f.source().textControl();
    const std::string original = f.source().text();

    // Copy: the selected text, not the design selection.
    text->selection().setRange(newui::text::TextRange(0, 1));
    ASSERT_TRUE(f.editor.execCommand(EditorCommand::Copy, 0, nullptr));
    std::u16string onClipboard;
    ASSERT_TRUE(newui::ClipboardManager::getText(onClipboard));
    EXPECT_EQ(onClipboard, std::u16string(1, static_cast<char16_t>(original[0])));
    EXPECT_EQ(f.source().text(), original);

    // Cut removes it; Paste puts it back - each one undo step on the Source page.
    ASSERT_TRUE(f.editor.execCommand(EditorCommand::Cut, 0, nullptr));
    EXPECT_EQ(f.source().text(), original.substr(1));
    text->caret().setPosition(newui::text::TextPosition(0));
    ASSERT_TRUE(f.editor.execCommand(EditorCommand::Paste, 0, nullptr));
    EXPECT_EQ(f.source().text(), original);

    ASSERT_TRUE(f.editor.undo());   // the paste
    EXPECT_EQ(f.source().text(), original.substr(1));
    ASSERT_TRUE(f.editor.undo());   // the cut
    EXPECT_EQ(f.source().text(), original);
    EXPECT_FALSE(f.editor.undoStack().canUndo()) << "the document's history was never involved";
}

TEST(DesignerSourceClipboard, TheDesignSurfaceStillCopiesItsSelectionOnTheDesignPage)
{
    SourceFixture f;
    f.editor.viewDesignerController().selectExclusive(f.button);
    ASSERT_TRUE(f.editor.execCommand(EditorCommand::Copy, 0, nullptr));
    std::u16string onClipboard;
    ASSERT_TRUE(newui::ClipboardManager::getText(onClipboard));
    EXPECT_NE(onClipboard.find(u"okButton"), std::u16string::npos) << "the serialized control, not source text";
}


TEST(DesignerSourceUndo, UndoAndRedoOnTheSourcePageActOnTheSourceTextNotTheDocument)
{
    SourceFixture f;
    int documentUndos = 0;
    newui::UndoableAction action;
    action.description = "Document change";
    action.doIt = [] {};
    action.undoIt = [&documentUndos] { ++documentUndos; };
    f.editor.undoStack().push(std::move(action));

    f.editor.setSourceMode(true);
    const std::string original = f.source().text();
    f.source().textControl()->model().insert(0, u"  ");
    ASSERT_NE(f.source().text(), original);

    ASSERT_TRUE(f.editor.undo());
    EXPECT_EQ(f.source().text(), original);
    EXPECT_EQ(documentUndos, 0) << "the document's history isn't touched from the Source page";
    EXPECT_TRUE(f.editor.undoStack().canUndo());

    ASSERT_TRUE(f.editor.redo());
    EXPECT_NE(f.source().text(), original);
    EXPECT_EQ(documentUndos, 0);

    // Nothing more to undo there - and still not the document's step.
    ASSERT_TRUE(f.editor.undo());
    EXPECT_FALSE(f.editor.undo());
    EXPECT_EQ(documentUndos, 0);
}

TEST(DesignerSourceUndo, TheToolbarButtonsFollowTheHistoryThatIsShowing)
{
    SourceFixture f;
    newui::UndoableAction action;
    action.description = "Document change";
    action.doIt = [] {};
    action.undoIt = [] {};
    f.editor.undoStack().push(std::move(action));
    EXPECT_TRUE(f.editor.workspace()->undoButton()->isEnabled());

    f.editor.setSourceMode(true);
    EXPECT_FALSE(f.editor.workspace()->undoButton()->isEnabled()) << "nothing to undo in the fresh Source text";
    EXPECT_FALSE(f.editor.workspace()->redoButton()->isEnabled());

    f.source().textControl()->model().insert(0, u" ");
    EXPECT_TRUE(f.editor.workspace()->undoButton()->isEnabled());
    EXPECT_FALSE(f.editor.workspace()->redoButton()->isEnabled());

    f.editor.undo();
    EXPECT_FALSE(f.editor.workspace()->undoButton()->isEnabled());
    EXPECT_TRUE(f.editor.workspace()->redoButton()->isEnabled());

    ASSERT_TRUE(f.editor.setSourceMode(false));
    EXPECT_TRUE(f.editor.workspace()->undoButton()->isEnabled()) << "back to the document's own history";
    EXPECT_FALSE(f.editor.workspace()->redoButton()->isEnabled());
}

TEST(DesignerSourceUndo, EnteringSourceStartsAFreshTextHistory)
{
    SourceFixture f;
    f.editor.setSourceMode(true);
    f.source().textControl()->model().insert(0, u" ");
    ASSERT_TRUE(f.source().textControl()->canUndo());
    ASSERT_TRUE(f.editor.setSourceMode(false));

    f.editor.setSourceMode(true);
    EXPECT_FALSE(f.source().textControl()->canUndo());
}


TEST(DesignerSource, EnteringSourceShowsTheDocumentText)
{
    SourceFixture f;

    ASSERT_TRUE(f.editor.setSourceMode(true));

    EXPECT_TRUE(f.editor.isSourceMode());
    EXPECT_EQ(f.editor.workspace()->modeControl()->selectedIndex(), CodeToolsVsix::Workspace::kSourceModeSegment);
    EXPECT_EQ(f.source().text(), f.editor.documentText());
    EXPECT_NE(f.source().text().find("okButton"), std::string::npos);
    EXPECT_FALSE(f.editor.isDirty());
}

TEST(DesignerSource, LeavingWithoutEditsChangesNothing)
{
    SourceFixture f;
    f.editor.setSourceMode(true);

    ASSERT_TRUE(f.editor.setSourceMode(false));

    EXPECT_FALSE(f.editor.isSourceMode());
    EXPECT_FALSE(f.editor.undoStack().canUndo());
    ASSERT_EQ(f.surface().childViews().size(), 1u);
    EXPECT_EQ(f.surface().childViews()[0], f.button);
}

TEST(DesignerSource, LeavingWithEditsAppliesThemAsOneUndoableStep)
{
    SourceFixture f;
    f.editor.setSourceMode(true);
    std::string text = f.source().text();
    replaceOnce(text, "text: \"OK\"", "text: \"Apply\"");
    f.source().setText(text);
    EXPECT_TRUE(f.editor.isDirty()) << "unapplied Source edits are unsaved changes";

    ASSERT_TRUE(f.editor.setSourceMode(false));

    ASSERT_EQ(f.surface().childViews().size(), 1u);
    auto* rebuilt = dynamic_cast<newui::Button*>(f.surface().childViews()[0]);
    ASSERT_NE(rebuilt, nullptr);
    EXPECT_NE(rebuilt, f.button);
    EXPECT_EQ(rebuilt->text(), "Apply");

    ASSERT_TRUE(f.editor.undoStack().canUndo());
    f.editor.undoStack().undo();
    ASSERT_EQ(f.surface().childViews().size(), 1u);
    EXPECT_EQ(f.surface().childViews()[0], f.button) << "undo puts the very same control back";
    EXPECT_EQ(f.button->text(), "OK");

    f.editor.undoStack().redo();
    EXPECT_EQ(f.surface().childViews()[0], rebuilt);
}

TEST(DesignerSource, TextThatDoesNotParseKeepsYouInSourceWithTheError)
{
    SourceFixture f;
    f.editor.setSourceMode(true);
    f.source().setText("{ rootView: { ");

    EXPECT_FALSE(f.editor.setSourceMode(false));

    EXPECT_TRUE(f.editor.isSourceMode());
    EXPECT_EQ(f.editor.workspace()->modeControl()->selectedIndex(), CodeToolsVsix::Workspace::kSourceModeSegment);
    EXPECT_FALSE(f.source().error().empty());
    EXPECT_TRUE(f.source().errorBar()->isVisible());
    ASSERT_EQ(f.surface().childViews().size(), 1u);
    EXPECT_EQ(f.surface().childViews()[0], f.button) << "the canvas is untouched";
    EXPECT_FALSE(f.editor.undoStack().canUndo());
}

TEST(DesignerSource, AnEditElsewhereRefreshesUneditedSourceText)
{
    SourceFixture f;
    f.editor.setSourceMode(true);

    newui::Button extra;
    extra.setName("extraButton");
    ASSERT_TRUE(f.editor.pasteSerializedViews({ CodeToolsVsix::DesignerClipboard::serialize(extra) }, 0.0f));

    EXPECT_NE(f.source().text().find("extraButton"), std::string::npos);
    EXPECT_EQ(f.source().text(), f.editor.documentText());
}

TEST(DesignerSource, UndoOnTheSourcePageLeavesTheDocumentsHistoryAlone)
{
    // Undo is scoped to the page that's showing: on Source it's the text's own history, so it can't
    // silently revert a design change you can't see (and rewrite the text under you).
    SourceFixture f;
    newui::Button extra;
    extra.setName("extraButton");
    ASSERT_TRUE(f.editor.pasteSerializedViews({ CodeToolsVsix::DesignerClipboard::serialize(extra) }, 0.0f));
    f.editor.setSourceMode(true);
    ASSERT_NE(f.source().text().find("extraButton"), std::string::npos);

    EXPECT_FALSE(f.editor.undo()) << "nothing has been typed on the Source page";

    EXPECT_NE(f.source().text().find("extraButton"), std::string::npos);
    EXPECT_TRUE(f.editor.undoStack().canUndo()) << "the paste is still there to undo from Design";

    // From the Design page it does undo, and the Source page then shows the document as it is.
    ASSERT_TRUE(f.editor.setSourceMode(false));
    ASSERT_TRUE(f.editor.undo());
    f.editor.setSourceMode(true);
    EXPECT_EQ(f.source().text().find("extraButton"), std::string::npos);
}

namespace
{
    std::size_t paintedOverlayPixels(newui::RootView& root)
    {
        BLImage image(1400, 700, BL_FORMAT_PRGB32);
        {
            BLContext ctx(image);
            ctx.clear_all();
            root.overlay()->paint(ctx, newui::Rect(0, 0, 1400, 700));
            ctx.end();
        }
        BLImageData data{};
        image.get_data(&data);
        std::size_t count = 0;
        for (int y = 0; y < 700; ++y) {
            const auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(data.pixel_data) + y * data.stride);
            for (int x = 0; x < 1400; ++x) {
                count += row[x] != 0 ? 1 : 0;
            }
        }
        return count;
    }
}

TEST(DesignerSource, TheSelectionOverlayDrawsNothingOverTheSourceText)
{
    SourceFixture f;
    f.editor.viewDesignerController().selectExclusive(f.button);
    ASSERT_GT(paintedOverlayPixels(f.root), 0u) << "handles are drawn in Design mode";

    f.editor.setSourceMode(true);

    EXPECT_EQ(paintedOverlayPixels(f.root), 0u);
    EXPECT_EQ(f.editor.viewDesignerController().primary(), f.button) << "the selection itself is kept";
}

TEST(DesignerSource, ToolboxDropsAreRefusedWhileSourceShows)
{
    SourceFixture f;
    const std::wstring payload = CodeToolsVsix::Toolbox::dragPayloadFor(0, 0);
    const newui::Rect surfaceRect = CodeToolsVsix::SelectionOverlay::boundsInRootView(&f.surface());
    const newui::Point onSurface(surfaceRect.left() + 200, surfaceRect.top() + 150);
    const std::size_t before = f.surface().childViews().size();
    ASSERT_TRUE(f.editor.dropToolboxEntryAt(payload, onSurface)) << "the same drop works in Design mode";
    f.editor.undoStack().undo();
    ASSERT_EQ(f.surface().childViews().size(), before);

    f.editor.setSourceMode(true);

    EXPECT_FALSE(f.editor.dropToolboxEntryAt(payload, onSurface));
    EXPECT_EQ(f.surface().childViews().size(), before);
}

namespace
{
    // The run covering text position `at`, or nullptr.
    const newui::text::TextColorRun* runAt(const CodeToolsVsix::SourceView& view, std::size_t at)
    {
        for (const newui::text::TextColorRun& run : view.colorRuns()) {
            if (at >= run.start && at < run.start + run.length) {
                return &run;
            }
        }
        return nullptr;
    }

    newui::Color themeColor(lex::StyleId style)
    {
        const lex::Theme theme = newui::UIColorManager::isDarkMode() ? lex::Theme::dark() : lex::Theme::light();
        const std::uint32_t argb = theme.style(style).foreground;
        return newui::Color(((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f,
            (argb & 0xFF) / 255.0f, ((argb >> 24) & 0xFF) / 255.0f);
    }
}

TEST(SourceViewHighlight, KeysStringsNumbersAndLiteralsGetTheirThemeColors)
{
    CodeToolsVsix::SourceView view;
    const std::string text = "{ name: \"OK\", size: 12, on: true }";
    view.setText(text);

    const newui::text::TextColorRun* key = runAt(view, text.find("name"));
    const newui::text::TextColorRun* str = runAt(view, text.find("\"OK\""));
    const newui::text::TextColorRun* num = runAt(view, text.find("12"));
    const newui::text::TextColorRun* lit = runAt(view, text.find("true"));
    ASSERT_NE(key, nullptr);
    ASSERT_NE(str, nullptr);
    ASSERT_NE(num, nullptr);
    ASSERT_NE(lit, nullptr);
    EXPECT_EQ(key->color, themeColor(lex::StyleId::PropertyName));
    EXPECT_EQ(str->color, themeColor(lex::StyleId::String));
    EXPECT_EQ(num->color, themeColor(lex::StyleId::Number));
    EXPECT_EQ(lit->color, themeColor(lex::StyleId::Constant));
    for (const newui::text::TextColorRun& run : view.colorRuns()) {
        EXPECT_LE(run.start + run.length, text.size());
    }
}

namespace
{
    // Runs fn on the loop's thread and waits for it.
    template <typename Fn>
    void onLoop(newui::RunLoop& loop, Fn fn)
    {
        std::promise<void> done;
        loop.post([&]() { fn(); done.set_value(); });
        done.get_future().wait();
    }
}

TEST(SourceViewHighlight, WithARunLoopTheColorsArriveAfterTheBackgroundPass)
{
    newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *loopThread.loop;
    loop.waitForStart();

    std::unique_ptr<CodeToolsVsix::SourceView> view;
    onLoop(loop, [&]() {
        view = std::make_unique<CodeToolsVsix::SourceView>();
        view->setText("{ a: 1 }");
        EXPECT_TRUE(view->colorRuns().empty());   // deferred, not synchronous
    });

    bool colored = false;
    for (int i = 0; i < 100 && !colored; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        onLoop(loop, [&]() { colored = runAt(*view, 5) != nullptr; });
    }
    EXPECT_TRUE(colored);
    if (colored) {
        onLoop(loop, [&]() { EXPECT_EQ(runAt(*view, 5)->color, themeColor(lex::StyleId::Number)); });
    }

    onLoop(loop, [&]() { view.reset(); });
    loop.quit();
    loopThread.thread.join();
}

TEST(SourceViewHighlight, ADestroyedViewIsNotTouchedByAWorkerStillRunning)
{
    newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *loopThread.loop;
    loop.waitForStart();

    std::unique_ptr<CodeToolsVsix::SourceView> view;
    std::string big = "[\n";
    for (int i = 0; i < 20000; ++i) {
        big += "  { a: " + std::to_string(i) + ", b: 'x' },\n";
    }
    big += "]";
    onLoop(loop, [&]() {
        view = std::make_unique<CodeToolsVsix::SourceView>();
        view->setText(big);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(80));   // past the debounce: the worker is running
    onLoop(loop, [&]() { view.reset(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // let its completion task run and bail
    onLoop(loop, []() {});

    loop.quit();
    loopThread.thread.join();
}

TEST(SourceViewHighlight, RecolorsWhenTheTextChanges)
{
    CodeToolsVsix::SourceView view;
    view.setText("{ a: 1 }");
    ASSERT_EQ(runAt(view, 5)->color, themeColor(lex::StyleId::Number));

    view.setText("{ a: 'x' }");

    const newui::text::TextColorRun* str = runAt(view, 5);
    ASSERT_NE(str, nullptr);
    EXPECT_EQ(str->color, themeColor(lex::StyleId::String));
}

TEST(SourceViewHistory, EditsCanBeUndoneTheHighlightingFollowsAndSetTextForgetsTheHistory)
{
    CodeToolsVsix::SourceView view;
    view.setText("{ a: 1 }");
    newui::text::TextModel& model = view.textControl()->model();
    EXPECT_FALSE(model.canUndo());   // loading isn't an edit

    model.replace(newui::text::TextRange(5, 1), u"'x'");
    ASSERT_EQ(view.text(), "{ a: 'x' }");
    ASSERT_EQ(runAt(view, 5)->color, themeColor(lex::StyleId::String));
    EXPECT_TRUE(model.canUndo());

    ASSERT_TRUE(model.undo());
    EXPECT_EQ(view.text(), "{ a: 1 }");
    EXPECT_EQ(runAt(view, 5)->color, themeColor(lex::StyleId::Number));   // re-highlighted for the restored text
    ASSERT_TRUE(model.redo());
    EXPECT_EQ(view.text(), "{ a: 'x' }");

    view.setText("{ b: 2 }");
    EXPECT_FALSE(model.canUndo());
    EXPECT_FALSE(model.canRedo());
}

TEST(SourceViewHighlight, ValidTextHasNoSquiggles)
{
    CodeToolsVsix::SourceView view;
    view.setText("{ name: \"OK\", size: [1, 2] }");
    EXPECT_TRUE(view.problems().empty());
}

TEST(SourceViewHighlight, ProblemsAreSquiggledWhereTheyAre)
{
    CodeToolsVsix::SourceView view;
    const std::string text = "{ name: \"OK, size: 12 }";   // the string never closes
    view.setText(text);

    ASSERT_FALSE(view.problems().empty());
    bool coversTheString = false;
    for (const newui::text::TextDecoration& problem : view.problems()) {
        EXPECT_EQ(problem.kind, newui::text::TextDecorationKind::Squiggle);
        EXPECT_GE(problem.length, 1u);
        EXPECT_LE(problem.start + problem.length, text.size());
        const std::size_t quote = text.find('"');
        coversTheString = coversTheString || (problem.start <= quote && quote < problem.start + problem.length);
    }
    EXPECT_TRUE(coversTheString);
}

TEST(SourceViewHighlight, AMissingEndIsStillSquiggledOnTheLastCharacter)
{
    CodeToolsVsix::SourceView view;
    const std::string text = "{ a: 1";
    view.setText(text);

    ASSERT_FALSE(view.problems().empty());
    for (const newui::text::TextDecoration& problem : view.problems()) {
        EXPECT_LE(problem.start + problem.length, text.size());
        EXPECT_GE(problem.length, 1u);
    }
}

namespace
{
    // What a fold hides, as text.
    std::string hidden(const CodeToolsVsix::SourceView& view, const newui::text::TextFold& fold)
    {
        return view.text().substr(fold.start, fold.length);
    }
}

TEST(SourceViewFolding, MultiLineObjectsArraysAndBlockCommentsFold)
{
    CodeToolsVsix::SourceView view;
    view.setText("/* a\n   note */\n{\n  a: [\n    1,\n    2\n  ],\n  b: { c: 1 },\n  d: [3]\n}");
    const std::vector<newui::text::TextFold>& folds = view.textControl()->folds();

    ASSERT_EQ(folds.size(), 3u) << "the one-line { c: 1 } and [3] don't fold";
    EXPECT_EQ(hidden(view, folds[0]), " a\n   note ");
    EXPECT_EQ(hidden(view, folds[1]), "\n  a: [\n    1,\n    2\n  ],\n  b: { c: 1 },\n  d: [3]\n");
    EXPECT_EQ(hidden(view, folds[2]), "\n    1,\n    2\n  ");
    for (const newui::text::TextFold& fold : folds) {
        EXPECT_FALSE(fold.collapsed);
        EXPECT_EQ(fold.placeholder, u"...");
    }
}

TEST(SourceViewFolding, ACollapsedFoldStaysCollapsedThroughEdits)
{
    CodeToolsVsix::SourceView view;
    view.setText("{\n  a: [\n    1,\n    2\n  ]\n}");
    ASSERT_EQ(view.textControl()->folds().size(), 2u);
    view.textControl()->setFoldCollapsed(1, true);   // the array

    view.textControl()->model().insert(1, u" // top");   // before it: re-parsed, moved
    const std::vector<newui::text::TextFold>& folds = view.textControl()->folds();
    ASSERT_EQ(folds.size(), 2u);
    EXPECT_FALSE(folds[0].collapsed);
    EXPECT_TRUE(folds[1].collapsed);
    EXPECT_EQ(hidden(view, folds[1]), "\n    1,\n    2\n  ");

    view.textControl()->model().insert(view.text().find("1,"), u"0, ");   // inside it: expands
    EXPECT_FALSE(view.textControl()->folds()[1].collapsed);
}

TEST(SourceViewFolding, UnparsableTextKeepsTheFolds)
{
    CodeToolsVsix::SourceView view;
    view.setText("{\n  a: 1\n}");
    ASSERT_EQ(view.textControl()->folds().size(), 1u);
    view.textControl()->setFoldCollapsed(0, true);

    view.textControl()->model().insert(0, u"@@@ ");
    ASSERT_EQ(view.textControl()->folds().size(), 1u);
    EXPECT_TRUE(view.textControl()->folds()[0].collapsed);
}

TEST(SourceViewStatus, LineAndCharacterAreOneBased)
{
    const newui::text::PieceTree text(u"{\n  a: 1,\n  b: 2\n}");
    EXPECT_EQ(CodeToolsVsix::SourceView::statusFor(text, 0, {}, false), "Ln 1, Ch 1    INS");
    EXPECT_EQ(CodeToolsVsix::SourceView::statusFor(text, 4, {}, false), "Ln 2, Ch 3    INS");
    EXPECT_EQ(CodeToolsVsix::SourceView::statusFor(text, text.length(), {}, true), "Ln 4, Ch 2    OVR");
}

TEST(SourceViewStatus, SelectionShowsItsSizeAndLines)
{
    const newui::text::PieceTree text(u"{\n  a: 1,\n  b: 2\n}");
    EXPECT_EQ(CodeToolsVsix::SourceView::statusFor(text, 5, { newui::text::TextRange(2, 3) }, false),
        "Ln 2, Ch 4    Sel 3    INS");
    EXPECT_EQ(CodeToolsVsix::SourceView::statusFor(text, 12, { newui::text::TextRange(2, 10) }, false),
        "Ln 3, Ch 3    Sel 10 (2 lines)    INS");
}

TEST(SourceViewStatus, TheBarFollowsTheCaretSelectionAndMode)
{
    CodeToolsVsix::SourceView view;
    view.setText("{\n  a: 1\n}");
    view.textControl()->caret().setPosition(newui::text::TextPosition(4));
    EXPECT_EQ(view.statusBar()->text(), "  Ln 2, Ch 3    INS");

    view.textControl()->selection().setRange(newui::text::TextRange(2, 6));
    EXPECT_EQ(view.statusBar()->text(), "  Ln 2, Ch 3    Sel 6    INS");

    view.textControl()->controller().setOverwriteMode(true);
    EXPECT_EQ(view.statusBar()->text(), "  Ln 2, Ch 3    Sel 6    OVR");
}

namespace
{
    const std::wstring kCrumbDoc =
        L"{\n"
        L"  panel: {\n"
        L"    type: \"DemoPanel\",\n"
        L"    flags: [\"Resizable\", \"AlwaysOnTop\"],\n"
        L"    children: [\n"
        L"      { type: \"Button\", name: \"ok\", bounds: { x: 1 } }\n"
        L"    ]\n"
        L"  }\n"
        L"}";
    const std::string kSep = "  \xE2\x80\xBA  ";

    std::string crumbsAt(const std::wstring& find, std::size_t plus = 0)
    {
        return CodeToolsVsix::SourceView::breadcrumbsFor(lex::json5::parse(kCrumbDoc), kCrumbDoc.find(find) + plus);
    }
}

TEST(SourceViewBreadcrumbs, FollowPropertiesIndexesNamesAndTypes)
{
    EXPECT_EQ(crumbsAt(L"panel"), "root" + kSep + "panel (DemoPanel)");
    EXPECT_EQ(crumbsAt(L"\"DemoPanel\""), "root" + kSep + "panel (DemoPanel)" + kSep + "type");
    EXPECT_EQ(crumbsAt(L"\"AlwaysOnTop\""), "root" + kSep + "panel (DemoPanel)" + kSep + "flags" + kSep + "[1]");
    EXPECT_EQ(crumbsAt(L"x: 1", 3),
        "root" + kSep + "panel (DemoPanel)" + kSep + "children" + kSep + "ok (Button)" + kSep + "bounds" + kSep + "x");
    EXPECT_EQ(crumbsAt(L"{"), "root");
    EXPECT_EQ(CodeToolsVsix::SourceView::breadcrumbsFor(lex::json5::parse(L""), 0), "");
}

TEST(SourceViewBreadcrumbs, TheBarFollowsTheCaret)
{
    CodeToolsVsix::SourceView view;
    view.textControl()->setText(newui::fromWide(kCrumbDoc));
    view.textControl()->caret().setPosition(newui::text::TextPosition(kCrumbDoc.find(L"\"AlwaysOnTop\"")));
    EXPECT_EQ(view.breadcrumbBar()->text(), "  root" + kSep + "panel (DemoPanel)" + kSep + "flags" + kSep + "[1]");
}

TEST(SourceViewWhitespace, TheToggleShowsWhitespace)
{
    CodeToolsVsix::SourceView view;
    EXPECT_FALSE(view.textControl()->showsWhitespace());
    view.whitespaceToggle()->setChecked(true);
    EXPECT_TRUE(view.textControl()->showsWhitespace());
    view.whitespaceToggle()->setChecked(false);
    EXPECT_FALSE(view.textControl()->showsWhitespace());
}

// A dropped control is created at the size layouts give it, so it doesn't snap smaller on the next
// layout pass: the default width, and a Button's own height (it fixes its height to its font's).
TEST(DesignerEditorToolboxDrop, ADroppedButtonIsCreatedAtTheSizeLayoutsGiveIt)
{
    for (bool flex : { false, true }) {
        SCOPED_TRACE(flex ? "flex" : "anchor");
        newui::RootView root(nullptr, newui::Rect(0, 0, 10, 10), "designerRoot");
        TestDesigner testDesigner{root};
        CodeToolsVsix::DesignerView& editor = testDesigner.view();
        root.setBounds(newui::Rect(0, 0, 1400, 700));
        auto* container = new newui::SubView();
        container->setVisible(true);
        container->setBounds(newui::Rect(10, 10, 300, 200));
        if (flex) {
            container->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        } else {
            container->setLayout(std::make_unique<newui::AnchorLayout>());
        }
        editor.workspace()->rootViewProxy()->addChild(container);

        newui::Rect r = CodeToolsVsix::SelectionOverlay::boundsInRootView(container);
        ASSERT_TRUE(editor.dropToolboxEntryAt(toolboxPayload("Button"), newui::Point(r.left() + 40.0f, r.top() + 25.0f)));
        newui::SubView* created = container->childViews().back();
        const newui::Size dropped = created->bounds().size();
        container->updateLayout();
        EXPECT_FLOAT_EQ(dropped.height, static_cast<newui::Button*>(created)->style().resolvedFont().controlHeight());
        EXPECT_FLOAT_EQ(created->bounds().height(), dropped.height);
        if (!flex) {
            EXPECT_FLOAT_EQ(created->bounds().width(), CodeToolsVsix::Workspace::newControlDefaultWidth());
        }
    }
}

// The host's own toolbar (the IDE's Designer toolbar) in place of the Workspace's: what it asks, and when it is told to.
TEST_F(DesignerEditorFileFixture, WithoutItsOwnBarItTellsTheHostWhatItsCommandsCanDo)
{
    writeFile(R"({ title: "Form", rootView: { type: "RootView", childViews: [
        { type: "Label", name: "one", layoutParams: { type: "AnchorLayoutParams", anchors: ["Left", "Top"], leftMargin: 10, topMargin: 10, width: 50, height: 20 } },
        { type: "Label", name: "two", layoutParams: { type: "AnchorLayoutParams", anchors: ["Left", "Top"], leftMargin: 90, topMargin: 60, width: 50, height: 20 } } ] } })");
    newui::RootView root(nullptr, newui::Rect(0, 0, 1000, 700), "designerNoBarRoot");
    TestDesigner testDesigner(root, nullptr, /*ownBar=*/false);
    CodeToolsVsix::DesignerView& editor = testDesigner.view();
    int told = 0;
    editor.onStateChanged.add([&told](CodeToolsVsix::DesignerView&) {
        ++told;
        return newui::SyncReturn::Handled;
    });
    EXPECT_FALSE(editor.canCreateController()) << "not saved";
    ASSERT_TRUE(editor.load(filePath().c_str(), filePath().size()));
    EXPECT_TRUE(editor.canCreateController());
    EXPECT_FALSE(editor.hasSelection());
    EXPECT_FALSE(editor.canReorder());

    auto* one = dynamic_cast<newui::SubView*>(root.findView("one"));
    auto* two = dynamic_cast<newui::SubView*>(root.findView("two"));
    ASSERT_TRUE(one != nullptr && two != nullptr);
    told = 0;
    editor.viewDesignerController().setSelection({ one });
    EXPECT_GT(told, 0);
    EXPECT_TRUE(editor.hasSelection());
    EXPECT_TRUE(editor.canReorder());
    EXPECT_FALSE(editor.canArrange(2));
    editor.viewDesignerController().setSelection({ one, two });
    EXPECT_TRUE(editor.canArrange(2));
    EXPECT_FALSE(editor.canArrange(3));
    EXPECT_TRUE(editor.alignSelection(CodeToolsVsix::AlignKind::Left));
    EXPECT_TRUE(editor.canUndo());

    told = 0;
    ASSERT_TRUE(editor.setSourceMode(true));
    EXPECT_GT(told, 0);
    EXPECT_FALSE(editor.canArrange(2)) << "the canvas is hidden";
    ASSERT_TRUE(editor.setSourceMode(false));
    told = 0;
    ASSERT_TRUE(editor.workspace()->showSurface(CodeToolsVsix::DesignerSurface::Fonts));
    EXPECT_GT(told, 0);
    EXPECT_FALSE(editor.canReorder());
}
