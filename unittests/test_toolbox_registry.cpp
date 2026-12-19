#include "../extension/NativeEditControls/ToolboxRegistry.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/layout.h>
#include <newui/reflection.h>
#include <newui/splitter.h>
#include <newui/subview.h>
#include <newui/controls.h>

#include <gtest/gtest.h>

#include <memory>

// registerReflectionData() is already run once globally for this whole
// binary by test_component_editor.cpp's own ::testing::Environment - no
// separate registration needed here (same convention test_workspace.cpp's
// own comment documents).

TEST(ToolboxRegistry, CategoriesAreInMainDcHtmlsOwnDisplayOrder) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    ASSERT_EQ(categories.size(), 7u);
    EXPECT_EQ(categories[0].displayName, "Containers");
    EXPECT_EQ(categories[1].displayName, "Basic");
    EXPECT_EQ(categories[2].displayName, "Text & Input");
    EXPECT_EQ(categories[3].displayName, "Data");
    EXPECT_EQ(categories[4].displayName, "Menu & Toolbar");
    EXPECT_EQ(categories[5].displayName, "Controllers");
    EXPECT_EQ(categories[6].displayName, "Models");
}


namespace {
    bool hasEntry(const CodeToolsVsix::ToolboxCategory& category, const std::string& name) {
        for (const auto& entry : category.entries) {
            if (entry.displayName == name) {
                return true;
            }
        }
        return false;
    }

    const CodeToolsVsix::ToolboxEntry* findEntry(const CodeToolsVsix::ToolboxCategory& category, const std::string& name) {
        for (const auto& entry : category.entries) {
            if (entry.displayName == name) {
                return &entry;
            }
        }
        return nullptr;
    }
}

TEST(ToolboxRegistry, ContainersIncludesTheTwoFlexLayoutEntriesPlusRealClasses) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const auto& containers = categories[0];

    EXPECT_TRUE(hasEntry(containers, "FlexLayout (Vertical)"));
    EXPECT_TRUE(hasEntry(containers, "FlexLayout (Horizontal)"));
    EXPECT_TRUE(hasEntry(containers, "SubView"));
    EXPECT_TRUE(hasEntry(containers, "ScrollView"));
    EXPECT_TRUE(hasEntry(containers, "TabControl"));
}

TEST(ToolboxRegistry, BasicIncludesTheRealTaggedClasses) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const auto& basic = categories[1];

    EXPECT_TRUE(hasEntry(basic, "Button"));
    EXPECT_TRUE(hasEntry(basic, "Label"));
    EXPECT_TRUE(hasEntry(basic, "Toggle"));
    EXPECT_TRUE(hasEntry(basic, "Image"));
}

TEST(ToolboxRegistry, FlexLayoutVerticalFactoryBuildsARealAttachableSubViewWithThatOrientation) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const auto& containers = categories[0];

    const CodeToolsVsix::ToolboxEntry* flexVertical = nullptr;
    for (const auto& entry : containers.entries) {
        if (entry.displayName == "FlexLayout (Vertical)") {
            flexVertical = &entry;
        }
    }
    ASSERT_NE(flexVertical, nullptr);

    newui::SubView* created = flexVertical->factory();
    ASSERT_NE(created, nullptr);
    auto* flexLayout = dynamic_cast<newui::FlexLayout*>(created->layout());
    ASSERT_NE(flexLayout, nullptr);
    EXPECT_EQ(flexLayout->orientation(), newui::Orientation::Vertical);
    delete created;
}

TEST(ToolboxRegistry, ButtonFactoryBuildsARealButtonInstance) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const auto& basic = categories[1];

    const CodeToolsVsix::ToolboxEntry* buttonEntry = nullptr;
    for (const auto& entry : basic.entries) {
        if (entry.displayName == "Button") {
            buttonEntry = &entry;
        }
    }
    ASSERT_NE(buttonEntry, nullptr);

    newui::SubView* created = buttonEntry->factory();
    ASSERT_NE(created, nullptr);
    EXPECT_NE(dynamic_cast<newui::Button*>(created), nullptr);
    delete created;
}

TEST(ToolboxRegistry, ANewListViewAndDropDownListComeUpWithPlaceholderRows) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const CodeToolsVsix::ToolboxEntry* listEntry = nullptr;
    const CodeToolsVsix::ToolboxEntry* dropDownEntry = nullptr;
    for (const auto& category : categories) {
        if (const auto* e = findEntry(category, "ListView")) { listEntry = e; }
        if (const auto* e = findEntry(category, "DropDownList")) { dropDownEntry = e; }
    }
    ASSERT_NE(listEntry, nullptr);
    ASSERT_NE(dropDownEntry, nullptr);

    auto* list = dynamic_cast<newui::ListView*>(listEntry->factory());
    ASSERT_NE(list, nullptr);
    auto* listModel = dynamic_cast<newui::StringListModel*>(list->model());
    ASSERT_NE(listModel, nullptr);
    EXPECT_EQ(listModel->items().size(), 3u);
    EXPECT_EQ(list->controller().itemCount(), 3u);
    list->destroy();
    delete list;

    auto* dropDown = dynamic_cast<newui::DropDownList*>(dropDownEntry->factory());
    ASSERT_NE(dropDown, nullptr);
    EXPECT_NE(dynamic_cast<newui::StringListModel*>(dropDown->model()), nullptr);
    dropDown->destroy();
    delete dropDown;
}

TEST(ToolboxRegistry, ANewTreeViewComesUpWithThreeFlatPlaceholderRows) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const CodeToolsVsix::ToolboxEntry* treeEntry = nullptr;
    for (const auto& category : categories) {
        if (const auto* e = findEntry(category, "TreeView")) { treeEntry = e; }
    }
    ASSERT_NE(treeEntry, nullptr);

    auto* tree = dynamic_cast<newui::TreeView*>(treeEntry->factory());
    ASSERT_NE(tree, nullptr);
    auto* treeModel = dynamic_cast<newui::StringTreeModel*>(tree->model());
    ASSERT_NE(treeModel, nullptr);
    ASSERT_EQ(treeModel->rows().size(), 3u);
    for (const newui::TreeRow& row : treeModel->rows()) {
        EXPECT_EQ(row.depth, 0u);
    }
    EXPECT_EQ(tree->controller().visibleCount(), 3u);
    tree->destroy();
    delete tree;
}

TEST(ToolboxRegistry, SplitterIsInContainersAndItsFactoryBuildsARealSplitter) {
    const auto& containers = CodeToolsVsix::ToolboxRegistry::categories()[0];

    const CodeToolsVsix::ToolboxEntry* splitterEntry = findEntry(containers, "Splitter");
    ASSERT_NE(splitterEntry, nullptr);
    EXPECT_FALSE(splitterEntry->iconResourceName.empty());
    EXPECT_FALSE(newui::Bundle::instance().resourcePath(splitterEntry->iconResourceName).empty())
        << "iconResourceName '" << splitterEntry->iconResourceName << "' doesn't resolve to a real file";

    newui::SubView* created = splitterEntry->factory();
    ASSERT_NE(created, nullptr);
    EXPECT_NE(dynamic_cast<newui::Splitter*>(created), nullptr);
    delete created;
}

// Real files under extension/NativeEditControls/Resources/Images/, not
// just a non-empty string - a typo'd/renamed filename in
// ToolboxRegistry.cpp's own toolboxIconFor() table would otherwise pass
// silently (Bundle::resourcePath() just returns "" for a missing file,
// no throw) and only be noticed by actually looking at the running app.
TEST(ToolboxRegistry, RealTaggedClassesHaveAResolvableIcon) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const newui::Bundle& bundle = newui::Bundle::instance();

    const CodeToolsVsix::ToolboxEntry* button = findEntry(categories[1], "Button");
    ASSERT_NE(button, nullptr);
    EXPECT_FALSE(button->iconResourceName.empty());
    EXPECT_FALSE(bundle.resourcePath(button->iconResourceName).empty())
        << "iconResourceName '" << button->iconResourceName << "' doesn't resolve to a real file";

    const CodeToolsVsix::ToolboxEntry* subView = findEntry(categories[0], "SubView");
    ASSERT_NE(subView, nullptr);
    EXPECT_FALSE(subView->iconResourceName.empty());
    EXPECT_FALSE(bundle.resourcePath(subView->iconResourceName).empty())
        << "iconResourceName '" << subView->iconResourceName << "' doesn't resolve to a real file";
}

TEST(ToolboxRegistry, FlexLayoutEntriesEachHaveTheirOwnDistinctResolvableIcon) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const newui::Bundle& bundle = newui::Bundle::instance();

    const CodeToolsVsix::ToolboxEntry* vertical = findEntry(categories[0], "FlexLayout (Vertical)");
    const CodeToolsVsix::ToolboxEntry* horizontal = findEntry(categories[0], "FlexLayout (Horizontal)");
    ASSERT_NE(vertical, nullptr);
    ASSERT_NE(horizontal, nullptr);

    EXPECT_FALSE(bundle.resourcePath(vertical->iconResourceName).empty());
    EXPECT_FALSE(bundle.resourcePath(horizontal->iconResourceName).empty());
    EXPECT_NE(vertical->iconResourceName, horizontal->iconResourceName);
}

TEST(ToolboxRegistry, MenuItemIsDeliberatelyNotIncludedInMenuAndToolbar) {
    // Real gap, not an oversight - see designer-plan.md's/ToolboxRegistry's
    // own class comment: MenuItem needs to be dropped onto an existing
    // MenuBar/submenu specifically, which doesn't fit "double-click
    // appends to rootViewProxy() directly" at all.
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    const auto& menuAndToolbar = categories[4];
    EXPECT_FALSE(hasEntry(menuAndToolbar, "MenuItem"));
}

TEST(ToolboxRegistryIsContainer, TrueForAViewWithARealLayoutAttached) {
    auto* view = new newui::SubView();
    view->setLayout(std::make_unique<newui::AnchorLayout>());
    EXPECT_TRUE(CodeToolsVsix::ToolboxRegistry::isContainer(view));
    delete view;
}

TEST(ToolboxRegistryIsContainer, FalseForABareViewWithNoLayout) {
    // Deliberate, temporary - see ToolboxRegistry.h's own comment: this is expected to change
    // once a Properties-panel feature lets a Layout be added/changed/removed on a view.
    auto* view = new newui::SubView();
    EXPECT_FALSE(CodeToolsVsix::ToolboxRegistry::isContainer(view));
    delete view;
}

TEST(ToolboxRegistryIsContainer, FalseForNullptr) {
    EXPECT_FALSE(CodeToolsVsix::ToolboxRegistry::isContainer(nullptr));
}

TEST(ToolboxRegistryIsContainer, FalseForAControlWithInternalPartsAndForTheInternalPartsThemselves) {
    auto* tabs = new newui::TabControl();
    auto* page = new newui::SubView();
    page->setLayout(std::make_unique<newui::AnchorLayout>());
    tabs->addTab("One", page);

    EXPECT_FALSE(CodeToolsVsix::ToolboxRegistry::isContainer(tabs));  // owns its child list
    auto* pagesArea = static_cast<newui::SubView*>(page->parent());
    EXPECT_FALSE(CodeToolsVsix::ToolboxRegistry::isContainer(pagesArea));  // Internal, though it has a Layout
    EXPECT_TRUE(CodeToolsVsix::ToolboxRegistry::isContainer(page));  // the user-facing drop target

    tabs->destroy();
    delete tabs;
}

// The non-visual categories list concrete controllers and models, each built unowned by its componentFactory, with
// an icon; none is a view.
TEST(ToolboxRegistry, ControllersAndModelsAreNonVisualEntriesThatBuildTheirClass) {
    const auto& categories = CodeToolsVsix::ToolboxRegistry::categories();
    ASSERT_EQ(categories.size(), 7u);
    for (const std::string expected : { "ListController", "TreeController", "TableController" }) {
        EXPECT_TRUE(hasEntry(categories[5], expected)) << expected;
    }
    for (const std::string expected : { "StringListModel", "StringTreeModel" }) {
        EXPECT_TRUE(hasEntry(categories[6], expected)) << expected;
    }
    for (std::size_t c : { std::size_t(5), std::size_t(6) }) {
        for (const auto& entry : categories[c].entries) {
            ASSERT_TRUE(entry.isComponent()) << entry.displayName;
            EXPECT_FALSE(entry.iconResourceName.empty()) << entry.displayName;
            newui::Component* made = entry.componentFactory();
            ASSERT_NE(made, nullptr) << entry.displayName;
            EXPECT_EQ(made->owner(), nullptr);
            EXPECT_EQ(dynamic_cast<newui::View*>(made), nullptr);
            EXPECT_EQ(newui::reflection::classinfo(typeid(*made))->name(), entry.displayName);
            made->free();
        }
    }
}
