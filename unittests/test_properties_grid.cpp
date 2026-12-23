#include "../extension/NativeEditControls/ColorChoices.h"
#include "../extension/NativeEditControls/PropertiesGrid.h"

#include <newui/controls.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/reflection.h>
#include <newui/rootview.h>
#include <newui/undostack.h>

#include <gtest/gtest.h>

#include <memory>
#include <typeindex>

using newui::reflection::classinfo;
using newui::reflection::Property;
using CodeToolsVsix::PropertiesGrid;
using CodeToolsVsix::PropertiesModel;
using CodeToolsVsix::PropertiesTreeController;

// registerReflectionData() is already run once globally for this whole
// binary by test_component_editor.cpp's own ::testing::Environment - real
// newui::Button properties/delegates are already registered by the time
// these tests run.

class PropertiesGridTest : public ::testing::Test {
protected:
    void SetUp() override {
        CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
        classinfo(typeid(newui::Button))->allProperties(properties_);
        ASSERT_FALSE(properties_.empty());

        grid_ = new PropertiesGrid();
        // Real bounds so ScrollView::updateLayout() actually sizes
        // treeView() to a non-degenerate viewport - TreeView::
        // rectForPath()/getClientBounds() are otherwise degenerate (see
        // TreeView::rectForPath()'s own doc comment, newui/controls.h).
        grid_->setBounds(newui::Rect(0.0f, 0.0f, 320.0f, 400.0f));
    }

    void TearDown() override {
        delete grid_;
    }

    // First root property classifying as kind, or properties_.size() if
    // none does.
    std::size_t firstIndexOfKind(PropertiesModel::Kind kind) const {
        for (std::size_t i = 0; i < properties_.size(); ++i) {
            if (grid_->model().nodeAt({i}).kind == kind) {
                return i;
            }
        }
        return properties_.size();
    }

    std::size_t firstLeafIndexOfType(const std::type_index& type) const {
        for (std::size_t i = 0; i < properties_.size(); ++i) {
            if (grid_->model().nodeAt({i}).kind == PropertiesModel::Kind::PropertyLeaf
                && properties_[i]->type() == type) {
                return i;
            }
        }
        return properties_.size();
    }

    // Index of basePath's child whose own Property is named `name` - childCount(basePath) itself
    // (i.e. "not found") if none matches. Used to walk down into a real nested PropertyGroup/
    // PropertySubGroup (e.g. "style" -> "font") without hardcoding reflectgen's own property
    // order.
    std::size_t indexOfChildNamed(const std::vector<std::size_t>& basePath, const std::string& name) const {
        std::size_t count = grid_->model().childCount(basePath);
        for (std::size_t i = 0; i < count; ++i) {
            std::vector<std::size_t> path = basePath;
            path.push_back(i);
            const Property* property = grid_->model().nodeAt(path).property;
            if (property != nullptr && property->name() == name) {
                return i;
            }
        }
        return count;
    }

    // Selecting a row no longer activates its live editor by itself - only
    // a real click landing in the *value* column does (see
    // PropertiesGrid::activateLiveEditorIfClickedOnValueColumn()'s own
    // comment) - this drives exactly that click, for tests that need a
    // real live editor to exist. setSelectedPath() alone (still used
    // directly by tests specifically proving selection-without-a-click
    // does *not* create one) never does.
    void selectAndClickValueColumn(const std::vector<std::size_t>& path) {
        grid_->treeView()->setSelectedPath(path);
        std::optional<newui::Rect> rowRect = grid_->treeView()->rectForPath(path);
        ASSERT_TRUE(rowRect.has_value());

        auto* propsController = dynamic_cast<PropertiesTreeController*>(&grid_->treeView()->controller());
        float keyColumnFraction = propsController != nullptr
            ? propsController->keyColumnFraction() : PropertiesTreeController::kDefaultKeyColumnFraction;
        newui::Rect valueRect = CodeToolsVsix::PropertyItem::valueRectFor(*rowRect, path, keyColumnFraction);
        newui::Point clickPt(valueRect.left() + 2.0f, valueRect.top() + 2.0f);
        grid_->treeView()->onMouseDown(*grid_->treeView(), clickPt, 0, 0);
    }

    std::vector<const Property*> properties_;
    newui::Button button_;
    PropertiesGrid* grid_ = nullptr;
};

TEST_F(PropertiesGridTest, SetSelectionPopulatesTheTreeViewsModel)
{
    grid_->setSelection(&button_);
    EXPECT_EQ(grid_->selected(), &button_);
    EXPECT_GT(grid_->treeView()->controller().visibleCount(), 0u);
}

TEST_F(PropertiesGridTest, ClearingSelectionEmptiesTheTree)
{
    grid_->setSelection(&button_);
    grid_->setSelection(nullptr);
    EXPECT_EQ(grid_->selected(), nullptr);
    EXPECT_EQ(grid_->treeView()->controller().visibleCount(), 0u);
}

TEST_F(PropertiesGridTest, ReselectingClearsAnyPreviouslySelectedPath)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size());
    grid_->treeView()->setSelectedPath(std::vector<std::size_t>{leafIndex});
    ASSERT_TRUE(grid_->treeView()->selectedPath().has_value());

    newui::Button other;
    grid_->setSelection(&other);

    EXPECT_FALSE(grid_->treeView()->selectedPath().has_value());
    EXPECT_TRUE(grid_->treeView()->childViews().empty()) << "no live editor should survive re-selection";
}

TEST_F(PropertiesGridTest, SelectingALeafRowAloneDoesNotCreateALiveEditor)
{
    // The real behavior this whole class exists to get right: clicking a
    // row (or programmatically selecting it, same as a keyboard-navigated
    // selection would) must not, by itself, spawn an editable widget -
    // only a click that actually lands on the value column does (see
    // ClickingTheValueColumnCreatesALiveTextField/ALiveToggle below).
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size()) << "expected newui::Button to have a real std::string leaf property";

    grid_->treeView()->setSelectedPath(std::vector<std::size_t>{leafIndex});

    EXPECT_TRUE(grid_->treeView()->childViews().empty());
}

TEST_F(PropertiesGridTest, ClickingTheValueColumnCreatesALiveTextField)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size()) << "expected newui::Button to have a real std::string leaf property";

    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    EXPECT_NE(dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]), nullptr);
}

TEST_F(PropertiesGridTest, ClickingTheValueColumnCreatesALiveToggle)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(bool)));
    ASSERT_LT(leafIndex, properties_.size()) << "expected newui::Button to have a real bool leaf property";

    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    EXPECT_NE(dynamic_cast<newui::Toggle*>(grid_->treeView()->childViews()[0]), nullptr);
}

// Real, live-reported bug: a boolean-shaped sub-property row (FontPropertyEditor's
// bold/italic/underlined/strikeThrough, painted as a checkbox glyph via subPropertyIsBool() -
// PropertyItem::paint()) used to fall through rebuildLiveEditor()'s "a SubPropertyEntry is
// always plain text" branch, so clicking the checkbox silently swapped it for a text field
// showing "true"/"false" instead of actually toggling.
TEST_F(PropertiesGridTest, ClickingABoolSubPropertyValueCreatesALiveToggleNotATextField)
{
    grid_->setSelection(&button_);
    std::size_t styleIdx = indexOfChildNamed({}, "style");
    ASSERT_LT(styleIdx, properties_.size()) << "expected newui::Button to have a real 'style' property";
    std::size_t fontIdx = indexOfChildNamed({styleIdx}, "font");
    ASSERT_LT(fontIdx, grid_->model().childCount({styleIdx})) << "expected style to have a real 'font' property";

    // The font's own sub-property rows aren't visible (so rectForPath() below has nothing to
    // find) until both the "style" group and the "font" sub-group are expanded - same convention
    // EditingBoundsUnder...'s own nested-row tests already use.
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx}, true);
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx, fontIdx}, true);

    // FontPropertyEditor::subPropertyNames() == {name, size, bold, italic, underlined,
    // strikeThrough} - index 2 is "bold".
    selectAndClickValueColumn(std::vector<std::size_t>{styleIdx, fontIdx, 2});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    EXPECT_NE(dynamic_cast<newui::Toggle*>(grid_->treeView()->childViews()[0]), nullptr);
}

TEST_F(PropertiesGridTest, TogglingABoolSubPropertyCommitsThroughTheRealFont)
{
    grid_->setSelection(&button_);
    std::size_t styleIdx = indexOfChildNamed({}, "style");
    std::size_t fontIdx = indexOfChildNamed({styleIdx}, "font");
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx}, true);
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx, fontIdx}, true);
    selectAndClickValueColumn(std::vector<std::size_t>{styleIdx, fontIdx, 2});  // "bold"

    auto* toggle = dynamic_cast<newui::Toggle*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(toggle, nullptr);
    ASSERT_FALSE(button_.style().font().bold());

    toggle->setChecked(true);  // fires onCheckedChanged, same as a real click's handleClicked()

    EXPECT_TRUE(button_.style().font().bold());
}

// Real, live-reported gap: FontPropertyEditor's "name" sub-property offered no way to pick a
// real, installed font by name - only free text. subPropertyDropdownValues() (non-empty for
// index 0) should make rebuildLiveEditor() build a real DropDownList instead of a text field.
TEST_F(PropertiesGridTest, ClickingTheFontNameSubPropertyValueCreatesALiveDropdownOfRealFonts)
{
    grid_->setSelection(&button_);
    std::size_t styleIdx = indexOfChildNamed({}, "style");
    std::size_t fontIdx = indexOfChildNamed({styleIdx}, "font");
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx}, true);
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx, fontIdx}, true);

    selectAndClickValueColumn(std::vector<std::size_t>{styleIdx, fontIdx, 0});  // "name"

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    auto* dropdown = dynamic_cast<newui::DropDownList*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(dropdown, nullptr);
    ASSERT_NE(dropdown->model(), nullptr);
    EXPECT_GT(dropdown->model()->size(), 0u) << "expected at least one real installed system font";
}

// A Color row's value cell opens a live dropdown of system + named colors (its "..." button keeps
// the dialog). Real bug this guards: customizeDropdown() installs a custom ListController, which
// replaces the dropdown's model with it - installed after setModel(), the dropdown came up empty
// and its popup silently refused to open (openPopup() bails on a null/empty model).
TEST_F(PropertiesGridTest, ClickingAColorValueCellCreatesALiveDropdownWithEveryColorChoiceAndSwatchRows)
{
    grid_->setSelection(&button_);
    std::size_t styleIdx = indexOfChildNamed({}, "style");
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx}, true);
    std::size_t colorIdx = indexOfChildNamed({styleIdx}, "borderFill");
    ASSERT_LT(colorIdx, grid_->model().childCount({styleIdx})) << "expected ViewStyle::borderFill (a Color)";

    selectAndClickValueColumn(std::vector<std::size_t>{styleIdx, colorIdx});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    auto* dropdown = dynamic_cast<newui::DropDownList*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(dropdown, nullptr);
    ASSERT_NE(dropdown->model(), nullptr);
    EXPECT_EQ(dropdown->model()->size(), CodeToolsVsix::colorChoices().size());
    EXPECT_NE(dynamic_cast<CodeToolsVsix::ColorListController*>(&dropdown->controller()), nullptr);
}

// Real, live-reported bug: vBar()/hBar() (inherited from ScrollView) are siblings of treeView_,
// not part of it, so a click on either one never reached handleTreeMouseDown()/
// handleSelectionChanged() at all - the live editor stayed on screen, positioned against the
// *old* scroll offset, once the scrollbar drag actually scrolled the tree underneath it.
TEST_F(PropertiesGridTest, ClickingTheVerticalScrollBarDestroysTheLiveEditor)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size()) << "expected newui::Button to have a real std::string leaf property";
    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u) << "expected the live editor to have been created";

    grid_->vBar()->onMouseDown(*grid_->vBar(), newui::Point(), 0, 0);

    EXPECT_TRUE(grid_->treeView()->childViews().empty());
}

TEST_F(PropertiesGridTest, ClickingTheHorizontalScrollBarDestroysTheLiveEditor)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size()) << "expected newui::Button to have a real std::string leaf property";
    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u) << "expected the live editor to have been created";

    grid_->hBar()->onMouseDown(*grid_->hBar(), newui::Point(), 0, 0);

    EXPECT_TRUE(grid_->treeView()->childViews().empty());
}

TEST_F(PropertiesGridTest, ClickingTheValueColumnGivesTheLiveEditorRealKeyboardFocus)
{
    // Real, reported bug: the live editor is created *during* the very
    // RootView::mouseDown() dispatch that activated it - which runs
    // *after* RootView::mouseDown() already hit-tested and called
    // setFocusedSubView() for this same click (rootview.cpp), so it never
    // received real focus on its own, and every subsequent keystroke
    // (Escape, Enter, ordinary typing) kept routing to whatever the
    // original hit-test found instead (treeView_ itself) - invisible to
    // every other test in this file, which fires onKeyDown/onReturnPressed
    // directly on the widget, bypassing real focus routing entirely (and
    // to grid_'s own, unattached-to-any-RootView construction, where
    // treeView_->rootView() is simply null and focusLiveEditorView() is a
    // no-op). Needs a real, attached RootView specifically to catch this.
    newui::RootView root(nullptr, newui::Rect(0.0f, 0.0f, 320.0f, 400.0f), "root");
    root.addChild(grid_);

    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size());

    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    EXPECT_EQ(root.focusedSubView(), grid_->treeView()->childViews()[0]);

    root.removeChild(grid_);  // detach before TearDown()'s own delete grid_
}

TEST_F(PropertiesGridTest, SelectingAGroupOrDelegatesHeaderRowCreatesNoLiveEditor)
{
    grid_->setSelection(&button_);

    std::size_t groupIndex = firstIndexOfKind(PropertiesModel::Kind::PropertyGroup);
    ASSERT_LT(groupIndex, properties_.size()) << "expected newui::Button to have a SubProperties-style property";
    grid_->treeView()->setSelectedPath(std::vector<std::size_t>{groupIndex});
    EXPECT_TRUE(grid_->treeView()->childViews().empty());

    grid_->treeView()->setSelectedPath(std::vector<std::size_t>{properties_.size()});  // DelegatesHeader
    EXPECT_TRUE(grid_->treeView()->childViews().empty());
}

TEST_F(PropertiesGridTest, DeselectingDestroysTheLiveEditor)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size());

    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);

    grid_->treeView()->clearSelection();
    EXPECT_TRUE(grid_->treeView()->childViews().empty());
}

// Commit-on-blur/Enter and discard-on-Escape (PropertyEditor::
// handleLiveTextCommit()/handleLiveTextReturnPressed()/
// handleLiveEditorKeyDown()) deliberately have no unit tests here -
// every attempt synthesized the event by calling textField->onLostFocus()/
// onReturnPressed()/onKeyDown() directly, bypassing the real Win32
// message pump and RootView's own focus routing entirely. Those tests
// stayed green through two real, live-debugged bugs this exact behavior
// had (RootView::lostFocus() clearing focus on a window-level
// WM_KILLFOCUS wholly unrelated to this app, and destroyLiveEditor()
// never calling markDirty() so the removal never actually repainted) -
// proving they verify nothing but the handler's own body, not that a
// real keystroke ever reaches it. A real test would need an actual
// RunLoop and synthesized window messages (SendMessage/SendInput against
// the real HWND) - out of scope for now; verify this by hand via
// testharness.exe instead.

// Resizable key/value divider (bluesky/property-grid-design.md).

TEST_F(PropertiesGridTest, ClickingAwayFromTheDividerDoesNotChangeTheKeyColumnFraction)
{
    grid_->setSelection(&button_);
    newui::Rect clientBounds = grid_->treeView()->getClientBounds();
    float startFraction = PropertiesTreeController::kDefaultKeyColumnFraction;

    // Well clear of the divider (kDividerHitSlop is only a few px either
    // side of clientBounds.left() + width*fraction).
    float awayX = clientBounds.left() + 5.0f;
    float y = clientBounds.top() + 5.0f;
    grid_->treeView()->onMouseDown(*grid_->treeView(), newui::Point(awayX, y), 0, 0);
    grid_->treeView()->onMouseMove(*grid_->treeView(), newui::Point(awayX + 20.0f, y), 0, 0);
    grid_->treeView()->onMouseUp(*grid_->treeView(), newui::Point(awayX + 20.0f, y), 0, 0);

    auto* propsController = dynamic_cast<PropertiesTreeController*>(&grid_->treeView()->controller());
    ASSERT_NE(propsController, nullptr);
    EXPECT_FLOAT_EQ(propsController->keyColumnFraction(), startFraction);
}

TEST_F(PropertiesGridTest, DraggingTheDividerChangesTheSharedKeyColumnFraction)
{
    grid_->setSelection(&button_);
    newui::Rect clientBounds = grid_->treeView()->getClientBounds();
    float y = clientBounds.top() + 5.0f;
    float dividerX = clientBounds.left() + clientBounds.size().width * PropertiesTreeController::kDefaultKeyColumnFraction;

    grid_->treeView()->onMouseDown(*grid_->treeView(), newui::Point(dividerX, y), 0, 0);
    float draggedToX = clientBounds.left() + clientBounds.size().width * 0.6f;
    grid_->treeView()->onMouseMove(*grid_->treeView(), newui::Point(draggedToX, y), 0, 0);
    grid_->treeView()->onMouseUp(*grid_->treeView(), newui::Point(draggedToX, y), 0, 0);

    auto* propsController = dynamic_cast<PropertiesTreeController*>(&grid_->treeView()->controller());
    ASSERT_NE(propsController, nullptr);
    EXPECT_NEAR(propsController->keyColumnFraction(), 0.6f, 0.01f);
}

// Real, live-reported bug: resizing the Properties pane (its splitter) left the active live editor
// at its old size/position while everything else re-laid-out - repositionLiveEditor() only ever
// ran for a divider drag, never for the grid itself being resized.
TEST_F(PropertiesGridTest, ResizingTheGridRepositionsTheLiveEditorToTheNewValueColumn)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size());
    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    newui::SubView* editor = grid_->treeView()->childViews()[0];
    float widthBefore = editor->bounds().width();

    grid_->setBounds(newui::Rect(0.0f, 0.0f, 640.0f, 400.0f));

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u) << "resizing must not drop the live editor";
    EXPECT_GT(editor->bounds().width(), widthBefore);
}

// A Color row's live dropdown leaves room for the "..." button - a resize (or divider drag) must
// keep it that way instead of growing the dropdown over the button.
TEST_F(PropertiesGridTest, ResizingTheGridKeepsAColorDropdownClearOfItsEllipsisButton)
{
    grid_->setSelection(&button_);
    std::size_t styleIdx = indexOfChildNamed({}, "style");
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{styleIdx}, true);
    std::size_t colorIdx = indexOfChildNamed({styleIdx}, "borderFill");
    ASSERT_LT(colorIdx, grid_->model().childCount({styleIdx}));
    std::vector<std::size_t> path{styleIdx, colorIdx};
    selectAndClickValueColumn(path);
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    newui::SubView* dropdown = grid_->treeView()->childViews()[0];

    grid_->setBounds(newui::Rect(0.0f, 0.0f, 640.0f, 400.0f));

    std::optional<newui::Rect> rowRect = grid_->treeView()->rectForPath(path);
    ASSERT_TRUE(rowRect.has_value());
    auto* propsController = dynamic_cast<PropertiesTreeController*>(&grid_->treeView()->controller());
    ASSERT_NE(propsController, nullptr);
    newui::Rect valueRect = CodeToolsVsix::PropertyItem::valueRectFor(*rowRect, path, propsController->keyColumnFraction());
    newui::Rect ellipsis = CodeToolsVsix::PropertyItem::ellipsisButtonRectFor(valueRect);
    EXPECT_LE(dropdown->bounds().right(), ellipsis.left());
    EXPECT_FLOAT_EQ(dropdown->bounds().left(), valueRect.left());
}

TEST_F(PropertiesGridTest, DraggingTheDividerRepositionsTheLiveEditorWithoutLosingTypedText)
{
    grid_->setSelection(&button_);
    std::size_t leafIndex = firstLeafIndexOfType(std::type_index(typeid(std::string)));
    ASSERT_LT(leafIndex, properties_.size());
    selectAndClickValueColumn(std::vector<std::size_t>{leafIndex});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    auto* textField = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(textField, nullptr);

    textField->setText(u"uncommitted typed text");
    float leftBefore = textField->bounds().left();

    newui::Rect clientBounds = grid_->treeView()->getClientBounds();
    float y = clientBounds.top() + 5.0f;
    float dividerX = clientBounds.left() + clientBounds.size().width * PropertiesTreeController::kDefaultKeyColumnFraction;
    grid_->treeView()->onMouseDown(*grid_->treeView(), newui::Point(dividerX, y), 0, 0);
    float draggedToX = clientBounds.left() + clientBounds.size().width * 0.65f;
    grid_->treeView()->onMouseMove(*grid_->treeView(), newui::Point(draggedToX, y), 0, 0);
    grid_->treeView()->onMouseUp(*grid_->treeView(), newui::Point(draggedToX, y), 0, 0);

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u) << "the drag should reposition, not destroy/recreate, the live editor";
    EXPECT_EQ(textField, dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]))
        << "same widget instance - a rebuild would have replaced it";
    EXPECT_EQ(textField->text(), u"uncommitted typed text") << "typed-but-uncommitted text must survive a divider drag";
    EXPECT_NE(textField->bounds().left(), leftBefore) << "the widget should have actually moved with the new column split";
}

// ---------------------------------------------------------------------------
// The BOUNDS-editing-vs-governing-Layout gap (Node::readOnly, PropertiesModel.h) - "bounds" must
// refuse to build a live editor at all once its owning View's real parent Layout affords something
// other than free pixel positioning, and must keep the parent's AnchorLayoutParams in sync (via
// PropertyEditor::setPostCommitSync(), wired in PropertiesGrid::rebuildLiveEditor()) when it does.
// ---------------------------------------------------------------------------

TEST_F(PropertiesGridTest, ClickingBoundsValueColumnCreatesNoLiveEditorWhenTheParentHasAFlexLayout)
{
    newui::SubView container;
    container.setName("container");
    container.setLayout(std::make_unique<newui::FlexLayout>());
    container.addChild(&button_);

    grid_->setSelection(&button_);

    std::size_t boundsIndex = properties_.size();
    for (std::size_t i = 0; i < properties_.size(); ++i) {
        if (properties_[i]->name() == "bounds") {
            boundsIndex = i;
            break;
        }
    }
    ASSERT_LT(boundsIndex, properties_.size());
    boundsIndex += 1;  // ParentPicker row shift - button_ now has a real parent.

    // The x/y/width/height rows aren't visible (so rectForPath() below has nothing to find) until
    // their own PropertySubGroup row is expanded - same convention test_document_outline.cpp's own
    // nested-row tests already use.
    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{boundsIndex}, true);
    selectAndClickValueColumn(std::vector<std::size_t>{boundsIndex, 2});  // "width"

    EXPECT_EQ(grid_->treeView()->childViews().size(), 0u)
        << "a read-only row must never spawn a live editor, even on a real click";

    container.removeChild(&button_);
}

// Real, live-reported bug: editing Desired Size (height) and pressing Enter changed nothing on
// screen until the window was resized - View::setDesiredSize() only stores the override, and it's
// the *parent's* layout that reads it (FlexLayout::arrange()), which nothing re-ran after the
// commit. Any commit (and undo/redo of it) has to re-arrange the parent and repaint.
TEST_F(PropertiesGridTest, EditingDesiredSizeReArrangesTheParentLayoutImmediatelyAndUndoDoesToo)
{
    newui::SubView container;
    container.setName("container");
    container.setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Horizontal));
    container.setBounds(newui::Rect(0.0f, 0.0f, 300.0f, 400.0f));
    container.addChild(&button_);
    button_.setDesiredSize(newui::Size(100.0f, 30.0f));
    container.updateLayout();
    // A button's height is its font's (Button::desiredSize()), so this edits the width.
    ASSERT_FLOAT_EQ(button_.bounds().width(), 100.0f);

    newui::UndoStack undoStack;
    grid_->setUndoStack(&undoStack);
    grid_->setSelection(&button_);

    std::size_t desiredIndex = properties_.size();
    for (std::size_t i = 0; i < properties_.size(); ++i) {
        if (properties_[i]->name() == "desiredSize") {
            desiredIndex = i;
            break;
        }
    }
    ASSERT_LT(desiredIndex, properties_.size());
    desiredIndex += 1;  // same offset the bounds tests above use for this model's leading row

    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{desiredIndex}, true);
    selectAndClickValueColumn(std::vector<std::size_t>{desiredIndex, 0});  // "width"
    auto* textField = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(textField, nullptr);
    textField->setText(u"160");
    textField->onLostFocus(*textField);  // same public commit path the neighbouring bounds test uses

    EXPECT_FLOAT_EQ(button_.desiredSize().width, 160.0f);
    EXPECT_FLOAT_EQ(button_.bounds().width(), 160.0f) << "the parent's layout must have re-run on commit";

    ASSERT_TRUE(undoStack.canUndo());
    undoStack.undo();
    EXPECT_FLOAT_EQ(button_.desiredSize().width, 100.0f);
    EXPECT_FLOAT_EQ(button_.bounds().width(), 100.0f) << "and again on undo";

    container.removeChild(&button_);
}

TEST_F(PropertiesGridTest, EditingBoundsUnderAnAnchorLayoutParentSyncsAnchorLayoutParamsAndUndoRestoresBoth)
{
    newui::SubView container;
    container.setName("container");
    container.setLayout(std::make_unique<newui::AnchorLayout>());
    container.setBounds(newui::Rect(0.0f, 0.0f, 500.0f, 500.0f));
    container.addChild(&button_);
    button_.setBounds(newui::Rect(10.0f, 20.0f, 100.0f, 30.0f));

    newui::UndoStack undoStack;
    grid_->setUndoStack(&undoStack);
    grid_->setSelection(&button_);

    std::size_t boundsIndex = properties_.size();
    for (std::size_t i = 0; i < properties_.size(); ++i) {
        if (properties_[i]->name() == "bounds") {
            boundsIndex = i;
            break;
        }
    }
    ASSERT_LT(boundsIndex, properties_.size());
    boundsIndex += 1;

    grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{boundsIndex}, true);
    selectAndClickValueColumn(std::vector<std::size_t>{boundsIndex, 2});  // "width"
    auto* textField = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(textField, nullptr);
    textField->setText(u"250");
    textField->onLostFocus(*textField);  // real public Delegate call - same commit path a real
                                          // focus-loss/Enter takes (handleLiveTextCommit()).

    EXPECT_FLOAT_EQ(button_.bounds().width(), 250.0f);
    auto* params = dynamic_cast<newui::AnchorLayoutParams*>(button_.layoutParams());
    ASSERT_NE(params, nullptr) << "a directly-typed bounds edit must create real AnchorLayoutParams so a later relayout doesn't revert it";
    EXPECT_FLOAT_EQ(params->width(), 250.0f);

    ASSERT_TRUE(undoStack.canUndo());
    undoStack.undo();
    EXPECT_FLOAT_EQ(button_.bounds().width(), 100.0f);
    params = dynamic_cast<newui::AnchorLayoutParams*>(button_.layoutParams());
    ASSERT_NE(params, nullptr);
    EXPECT_FLOAT_EQ(params->width(), 100.0f) << "undo must restore the old AnchorLayoutParams too, not just bounds()";

    container.removeChild(&button_);
}

// ---------------------------------------------------------------------------
// Kind::ParentPicker's own live editor - not a PropertyEditor at all (see
// that Kind's own comment, PropertiesModel.h), so it's driven entirely by
// onParentCandidates/onParentChangeRequested rather than
// PropertyEditorRegistry. A real DesignerEditor wires these to
// parentCandidatesFor()/handlePropertiesParentChangeRequested() - these tests
// stand in with a bare fixture container/handler instead, same "test this
// class's own contract independently of DesignerEditor" spirit every other
// test in this file already follows.
// ---------------------------------------------------------------------------

class PropertiesGridParentPickerTest : public PropertiesGridTest {
protected:
    void SetUp() override {
        PropertiesGridTest::SetUp();
        container_.setName("container");
        other_.setName("other");
        container_.addChild(&button_);
        container_.addChild(&other_);

        grid_->onParentCandidates.add([this](CodeToolsVsix::PropertiesGrid&, newui::SubView* /*view*/,
                                             CodeToolsVsix::PropertiesGrid::ParentCandidates& out) {
            out = {{&container_, "root > container"}, {&other_, "root > container > other"}};
            return newui::SyncReturn::Handled;
        });
        grid_->onParentChangeRequested.add([this](CodeToolsVsix::PropertiesGrid&, newui::SubView* view, newui::SubView* newParent) {
            ++changeRequestedCount_;
            lastChangeView_ = view;
            lastChangeNewParent_ = newParent;
            return newui::SyncReturn::Handled;
        });
    }

    void TearDown() override {
        container_.removeChild(&button_);
        container_.removeChild(&other_);
        PropertiesGridTest::TearDown();
    }

    newui::SubView container_;
    newui::SubView other_;
    int changeRequestedCount_ = 0;
    newui::SubView* lastChangeView_ = nullptr;
    newui::SubView* lastChangeNewParent_ = nullptr;
};

TEST_F(PropertiesGridParentPickerTest, ClickingTheValueColumnCreatesALiveDropdownFromTheProvider)
{
    grid_->setSelection(&button_);
    ASSERT_EQ(grid_->model().nodeAt({0}).kind, PropertiesModel::Kind::ParentPicker);

    selectAndClickValueColumn(std::vector<std::size_t>{0});

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    auto* dropdown = dynamic_cast<newui::DropDownList*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(dropdown, nullptr);
    ASSERT_EQ(dropdown->model()->size(), 2u);
    // container_ is button_'s real current parent() - preselected, same
    // "initial selection matches the current value" convention every other
    // live dropdown editor already follows.
    ASSERT_TRUE(dropdown->selectedIndex().has_value());
    EXPECT_EQ(*dropdown->selectedIndex(), 0u);
}

TEST_F(PropertiesGridParentPickerTest, PickingADifferentEntryFiresTheHandlerNotAPropertyCommit)
{
    grid_->setSelection(&button_);
    selectAndClickValueColumn(std::vector<std::size_t>{0});

    auto* dropdown = dynamic_cast<newui::DropDownList*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(dropdown, nullptr);

    dropdown->setSelectedIndex(1);  // "other" - setSelectedIndex() already fires onSelectionChanged()

    EXPECT_EQ(changeRequestedCount_, 1);
    EXPECT_EQ(lastChangeView_, &button_);
    EXPECT_EQ(lastChangeNewParent_, &other_);
    // The handler owns the actual reparent (a real caller routes it through
    // an undo-aware action) - this class never mutates the tree itself, so
    // button_'s own real parent() is untouched by picking a dropdown entry.
    EXPECT_EQ(button_.parent(), &container_);
}

TEST_F(PropertiesGridTest, EditPropertySelectsTheNamedRowAndOpensItsLiveEditor)
{
    grid_->setSelection(&button_);
    const std::size_t textIndex = indexOfChildNamed({}, "text");
    ASSERT_LT(textIndex, grid_->model().childCount({}));

    EXPECT_TRUE(grid_->editProperty({ "text" }));

    EXPECT_EQ(grid_->treeView()->selectedPath(), std::optional<std::vector<std::size_t>>({ textIndex }));
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    EXPECT_NE(dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]), nullptr);
}

TEST_F(PropertiesGridTest, EditPropertyExpandsGroupsOnTheWayToANestedRow)
{
    auto* list = new newui::ListView();
    auto model = std::make_unique<newui::StringListModel>();
    model->items() = { "a", "b" };
    list->setModel(model.release());
    grid_->setSelection(list);

    EXPECT_TRUE(grid_->editProperty({ "model", "items" }));

    const std::size_t modelIndex = indexOfChildNamed({}, "model");
    ASSERT_LT(modelIndex, grid_->model().childCount({}));
    const std::size_t itemsIndex = indexOfChildNamed({ modelIndex }, "items");
    EXPECT_TRUE(grid_->treeView()->controller().isExpanded({ modelIndex }));
    EXPECT_EQ(grid_->treeView()->selectedPath(), std::optional<std::vector<std::size_t>>({ modelIndex, itemsIndex }));
    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    EXPECT_NE(dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]), nullptr);

    grid_->setSelection(nullptr);
    list->destroy();
    delete list;
}

TEST_F(PropertiesGridTest, EditPropertyStopsAtTheDeepestRowFound)
{
    grid_->setSelection(&button_);
    const std::size_t textIndex = indexOfChildNamed({}, "text");

    EXPECT_TRUE(grid_->editProperty({ "text", "noSuchChild" }));
    EXPECT_EQ(grid_->treeView()->selectedPath(), std::optional<std::vector<std::size_t>>({ textIndex }));
}

TEST_F(PropertiesGridTest, EditPropertyWithAnUnknownNameDoesNothing)
{
    grid_->setSelection(&button_);

    EXPECT_FALSE(grid_->editProperty({ "noSuchProperty" }));
    EXPECT_FALSE(grid_->treeView()->selectedPath().has_value());
    EXPECT_TRUE(grid_->treeView()->childViews().empty());
}

TEST_F(PropertiesGridTest, AMenuItemSelectionListsItsEditableProperties)
{
    newui::MenuItem item("File");
    grid_->setSelection(&item);

    EXPECT_EQ(grid_->selected(), &item);
    for (const char* name : { "text", "shortcutText", "checked", "separator", "name" }) {
        const std::size_t index = indexOfChildNamed({}, name);
        ASSERT_LT(index, grid_->model().childCount({})) << name;
        EXPECT_EQ(grid_->model().nodeAt({ index }).kind, PropertiesModel::Kind::PropertyLeaf) << name;
    }
    grid_->setSelection(nullptr);
}

TEST_F(PropertiesGridTest, EditPropertyOnAMenuItemOpensItsTextWithTheCurrentValue)
{
    newui::MenuItem item("File");
    grid_->setSelection(&item);

    EXPECT_TRUE(grid_->editProperty({ "text" }));

    ASSERT_EQ(grid_->treeView()->childViews().size(), 1u);
    auto* field = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews()[0]);
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->text(), u"File");
    grid_->setSelection(nullptr);
}

TEST_F(PropertiesGridTest, AMenuItemPropertyEditorWritesThroughItsSetter)
{
    newui::MenuItem item("File");
    grid_->setSelection(&item);
    const std::size_t index = indexOfChildNamed({}, "shortcutText");
    PropertiesModel::Node node = grid_->model().nodeAt({ index });
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(node.property, node.ownerClass, node.ownerInstance);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("Ctrl+F");

    EXPECT_EQ(item.shortcutText(), "Ctrl+F");
    grid_->setSelection(nullptr);
}

// ---- Delegates row picker ("▾"): driven through its own methods, not synthetic mouse input ----

namespace {
struct WireCall { newui::Component* owner; std::string delegateName; std::string handlerName; };
}

// Selects the Delegates group's first row (expanded) as `path`. The header's index isn't fixed -
// synthetic rows like Parent sit among the root's children - so it is found by kind.
#define SELECT_FIRST_DELEGATE_ROW(path)                                                                  grid_->setSelection(&button_);                                                                       std::size_t headerIndex = grid_->model().childCount(std::vector<std::size_t>{});                     for (std::size_t i = 0; i < headerIndex; ++i) {                                                          if (grid_->model().nodeAt({i}).kind == PropertiesModel::Kind::DelegatesHeader) {                         headerIndex = i;                                                                                     break;                                                                                           }                                                                                                }                                                                                                    ASSERT_LT(headerIndex, grid_->model().childCount(std::vector<std::size_t>{}));                       grid_->treeView()->controller().setExpanded(std::vector<std::size_t>{headerIndex}, true);            const std::vector<std::size_t> path{headerIndex, 0};                                                 grid_->treeView()->setSelectedPath(path);

TEST_F(PropertiesGridTest, TheDelegatePickerListsJustTheGenerateRowWhenNothingIsWired)
{
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    grid_->openDelegatePicker();
    EXPECT_TRUE(grid_->delegatePickerOpen());
    EXPECT_EQ(grid_->delegatePickerRows(), std::vector<std::string>{"+ Generate new handler..."});
}

TEST_F(PropertiesGridTest, ChoosingGenerateSwapsThePickerForANameFieldPrefilledWithTheDefault)
{
    std::string asked;
    grid_->onDelegateDefaultName.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string& delegateName, std::string& name) {
        asked = delegateName;
        name = "onThingHappened";
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    grid_->openDelegatePicker();

    grid_->chooseDelegatePickerRow(0);

    EXPECT_FALSE(grid_->delegatePickerOpen());
    EXPECT_TRUE(grid_->delegateNameEditorOpen());
    EXPECT_FALSE(asked.empty());
    auto* field = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews().at(0));
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->text(), u"onThingHappened");
}

TEST_F(PropertiesGridTest, CommittingTheNameClosesTheFieldAndWiresWithTheTrimmedName)
{
    std::vector<WireCall> calls;
    grid_->onDelegateWire.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component* owner, const std::string& d, const std::string& h) {
        calls.push_back({owner, d, h});
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    grid_->openDelegatePicker();
    grid_->chooseDelegatePickerRow(0);

    grid_->commitDelegateName("  onMine ");

    EXPECT_FALSE(grid_->delegateNameEditorOpen());
    EXPECT_TRUE(grid_->treeView()->childViews().empty());
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_EQ(calls[0].owner, &button_);
    EXPECT_EQ(calls[0].handlerName, "onMine");
    EXPECT_FALSE(calls[0].delegateName.empty());
}

TEST_F(PropertiesGridTest, CommittingWithNoNameFieldOpenDoesNothing)
{
    int calls = 0;
    grid_->onDelegateWire.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, const std::string&) {
        ++calls;
        return newui::SyncReturn::Handled;
    });
    grid_->commitDelegateName("onX");
    EXPECT_EQ(calls, 0);
}

TEST_F(PropertiesGridTest, SelectingAnotherRowDiscardsTheOpenPickerWithoutWiring)
{
    int calls = 0;
    grid_->onDelegateWire.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, const std::string&) {
        ++calls;
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    grid_->openDelegatePicker();
    grid_->chooseDelegatePickerRow(0);
    ASSERT_TRUE(grid_->delegateNameEditorOpen());

    grid_->treeView()->clearSelection();

    EXPECT_FALSE(grid_->delegateNameEditorOpen());
    EXPECT_EQ(calls, 0);
}

namespace {
// Records `descriptor` on button's delegate `delegateName`, so its Delegates row has a listener.
void recordOn(newui::Button& button, const std::string& delegateName, const std::string& descriptor)
{
    std::vector<const newui::reflection::Delegate*> delegates;
    newui::reflection::classinfo(std::string("Button"))->allDelegates(delegates);
    for (const newui::reflection::Delegate* delegate : delegates) {
        if (delegate->name() == delegateName) {
            delegate->addDescriptorListener(&button, descriptor);
        }
    }
}
}

TEST_F(PropertiesGridTest, ThePickerOffersTheControllersExistingHandlersBetweenTheWiredOnesAndGenerate)
{
    std::vector<std::string> reused;
    grid_->onDelegateReuseCandidates.add([](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, std::vector<std::string>& names) {
        names = {"onA", "onB"};
        return newui::SyncReturn::Handled;
    });
    grid_->onDelegateReuse.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string& d, const std::string& h) {
        reused.push_back(d + ":" + h);
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    recordOn(button_, grid_->model().nodeAt(rowPath).delegate->name(), "c@C.onWired");
    CodeToolsVsix::PropertiesModel::DelegatePresenter presenter;
    presenter.controllerName = [] { return std::string("c"); };   // the controller's own handlers show by method
    grid_->model().setDelegatePresenter(std::move(presenter));
    grid_->openDelegatePicker();

    const std::vector<std::string> expected{"\xE2\x80\xA2 onWired", "use onA", "use onB", "+ Generate new handler..."};
    EXPECT_EQ(grid_->delegatePickerRows(), expected);

    grid_->chooseDelegatePickerRow(2);   // "use onB"

    EXPECT_FALSE(grid_->delegatePickerOpen());
    ASSERT_EQ(reused.size(), 1u);
    EXPECT_NE(reused[0].find(":onB"), std::string::npos) << reused[0];
}

TEST_F(PropertiesGridTest, ChoosingAWiredHandlerInThePickerJumpsToIt)
{
    std::vector<std::string> jumped;
    grid_->onDelegateJump.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, const std::string& descriptor) {
        jumped.push_back(descriptor);
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    recordOn(button_, grid_->model().nodeAt(rowPath).delegate->name(), "c@C.onWired");
    grid_->openDelegatePicker();

    grid_->chooseDelegatePickerRow(0);

    EXPECT_EQ(jumped, std::vector<std::string>{"c@C.onWired"});
}

TEST_F(PropertiesGridTest, AGeneratedNameNeverCollidesWithAnExistingHandlerOfTheController)
{
    grid_->onDelegateDefaultName.add([](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, std::string& name) {
        name = "onThing";
        return newui::SyncReturn::Handled;
    });
    grid_->onDelegateReuseCandidates.add([](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, std::vector<std::string>& names) {
        names = {"onThing"};
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    grid_->openDelegatePicker();

    grid_->chooseDelegatePickerRow(1);   // Generate, after the one "use onThing" row

    auto* field = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews().at(0));
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->text(), u"onThing2");
}

TEST_F(PropertiesGridTest, AChipsLabelJumpsAndItsXUnwires)
{
    std::vector<std::string> jumped, removed;
    grid_->onDelegateJump.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, const std::string& d) {
        jumped.push_back(d);
        return newui::SyncReturn::Handled;
    });
    grid_->onDelegateRemove.add([&](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, const std::string& d) {
        removed.push_back(d);
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    const std::string delegateName = grid_->model().nodeAt(rowPath).delegate->name();
    recordOn(button_, delegateName, "c@C.onFirst");
    recordOn(button_, delegateName, "c@C.onSecond");
    grid_->treeView()->style().markDirty();

    const std::vector<CodeToolsVsix::DelegateChip> chips = grid_->selectedDelegateChips();
    ASSERT_EQ(chips.size(), 2u);

    const newui::Point onSecondLabel(chips[1].bounds.left() + 8.0f, chips[1].bounds.top() + 8.0f);
    EXPECT_TRUE(grid_->clickDelegateChip(onSecondLabel));
    const newui::Point onFirstX(chips[0].removeBox.left() + 2.0f, chips[0].removeBox.top() + 2.0f);
    EXPECT_TRUE(grid_->clickDelegateChip(onFirstX));
    EXPECT_FALSE(grid_->clickDelegateChip(newui::Point(-50.0f, -50.0f)));

    EXPECT_EQ(jumped, std::vector<std::string>{"c@C.onSecond"});
    EXPECT_EQ(removed, std::vector<std::string>{"c@C.onFirst"});
}

TEST(PropertiesGridHandlerNames, ASuggestionAlreadyWiredGetsANumberAppendedUntilFree)
{
    using CodeToolsVsix::PropertiesGrid;
    EXPECT_EQ(PropertiesGrid::uniqueHandlerName("onSaveClick", {}), "onSaveClick");
    EXPECT_EQ(PropertiesGrid::uniqueHandlerName("onSaveClick", {"onOther"}), "onSaveClick");
    EXPECT_EQ(PropertiesGrid::uniqueHandlerName("onSaveClick", {"onSaveClick"}), "onSaveClick2");
    EXPECT_EQ(PropertiesGrid::uniqueHandlerName("onSaveClick", {"onSaveClick", "onSaveClick2"}), "onSaveClick3");
    EXPECT_EQ(PropertiesGrid::uniqueHandlerName("", {"x"}), "") << "no default to vary";
}

TEST_F(PropertiesGridTest, TheNameFieldStartsOnTheDefaultAndTellsTheUserWhatToDo)
{
    std::string hint;
    grid_->onDelegateHint.add([&](CodeToolsVsix::PropertiesGrid&, const std::string& message) {
        hint = message;
        return newui::SyncReturn::Handled;
    });
    grid_->onDelegateDefaultName.add([](CodeToolsVsix::PropertiesGrid&, newui::Component*, const std::string&, std::string& name) {
        name = "onMine";
        return newui::SyncReturn::Handled;
    });
    SELECT_FIRST_DELEGATE_ROW(rowPath);
    grid_->openDelegatePicker();

    grid_->chooseDelegatePickerRow(0);

    auto* field = dynamic_cast<newui::TextField*>(grid_->treeView()->childViews().at(0));
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->text(), u"onMine");
    EXPECT_NE(hint.find("press Enter"), std::string::npos) << hint;
}
