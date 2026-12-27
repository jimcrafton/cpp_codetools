// Toolbars (docs/feature-roadmap.md 39): commands to buttons, their state after invalidate(), contexts, rows.

#include "../ide/CommandsController.h"
#include "../ide/ToolbarTray.h"
#include "../ide/ToolbarsController.h"

#include <newui/controls.h>
#include <newui/menus.h>
#include <newui/rootview.h>

#include <gtest/gtest.h>

#include <memory>

using codetools::CommandsController;
using codetools::ToolbarItem;
using codetools::ToolbarSpec;
using codetools::ToolbarsController;
using codetools::ToolbarTray;

namespace {

class Toolbars : public ::testing::Test {
protected:
    Toolbars() {
        tray_ = new ToolbarTray();
        root_.addChild(tray_);
        commands_ = root_.createOwned<CommandsController>(root_);
        commands_->add(codetools::withIcon("Images/icons/toolbar/save.svg", {"file.save", [this]() { ++saved_; }, [this]() { return canSave_; }}));
        commands_->add({"view.grid", []() {}});
        codetools::Command toggle{"view.rulers", []() {}};
        toggle.checked = [this]() { return rulers_; };
        commands_->add(toggle);
        toolbars_ = root_.createOwned<ToolbarsController>(*commands_, *tray_);
    }
    ~Toolbars() override { root_.destroy(); }

    newui::ToolbarButton* button(const std::string& id) { return dynamic_cast<newui::ToolbarButton*>(root_.findView("toolbar.a." + id)); }
    ToolbarSpec spec(std::vector<ToolbarItem> items) {
        ToolbarSpec out;
        out.id = "a";
        out.title = "A";
        out.items = std::move(items);
        return out;
    }

    newui::RootView root_{nullptr, newui::Rect(0, 0, 800, 600), "root"};
    ToolbarTray* tray_ = nullptr;
    CommandsController* commands_ = nullptr;
    ToolbarsController* toolbars_ = nullptr;
    int saved_ = 0;
    bool canSave_ = false;
    bool rulers_ = true;
};

}  // namespace

TEST_F(Toolbars, ASpecBecomesButtonsAndUnknownCommandsAreReported) {
    const std::vector<std::string> missing = toolbars_->add(
        spec({ ToolbarItem::run("file.save"), ToolbarItem::separator(), ToolbarItem::run("view.grid"), ToolbarItem::run("no.such") }));
    EXPECT_EQ(missing, std::vector<std::string>{ "no.such" });
    ASSERT_NE(button("file.save"), nullptr);
    EXPECT_EQ(button("file.save")->icon(), "Images/icons/toolbar/save.svg");
    EXPECT_EQ(button("file.save")->text(), "");
    EXPECT_EQ(button("view.grid")->text(), "view.grid") << "no icon: its name";
    EXPECT_FALSE(button("file.save")->acceptsFocus());
    EXPECT_FALSE(tray_->clickTakesFocus());
}

TEST_F(Toolbars, StateIsReadAgainAfterInvalidate) {
    toolbars_->add(spec({ ToolbarItem::run("file.save"), ToolbarItem::run("view.rulers"), ToolbarItem::run("view.grid") }));
    EXPECT_FALSE(button("file.save")->isEnabled());
    EXPECT_TRUE(button("view.rulers")->isToggleButton());
    EXPECT_TRUE(button("view.rulers")->isChecked());
    EXPECT_FALSE(button("view.grid")->isToggleButton());
    canSave_ = true;
    rulers_ = false;
    EXPECT_FALSE(button("file.save")->isEnabled());
    commands_->invalidate();
    EXPECT_TRUE(button("file.save")->isEnabled());
    EXPECT_FALSE(button("view.rulers")->isChecked());
}

TEST_F(Toolbars, ShowsOnlyWhileItsContextHolds) {
    bool designer = false;
    ToolbarSpec contextual = spec({ ToolbarItem::run("file.save") });
    contextual.shown = [&designer]() { return designer; };
    toolbars_->add(contextual);
    EXPECT_FALSE(root_.findView("toolbar.a")->isVisible());
    designer = true;
    commands_->invalidate();
    EXPECT_TRUE(root_.findView("toolbar.a")->isVisible());
}

TEST_F(Toolbars, ATooltipIsTheMenuItemsNameAndKey) {
    auto* bar = new newui::MenuBar();
    root_.addChild(bar);
    auto* file = new newui::MenuItem("File");
    auto* save = new newui::MenuItem("Save...");
    save->setShortcutText("Ctrl+S");
    file->addChild(save);
    bar->setMenuItems({ file });
    EXPECT_TRUE(commands_->bindMenus(*bar, { { "File/Save...", "file.save" } }).empty());
    EXPECT_EQ(commands_->tooltip("file.save"), "Save (Ctrl+S)");
    EXPECT_EQ(commands_->tooltip("view.grid"), "view.grid");
}

TEST_F(Toolbars, AToolbarThatDoesNotFitGoesToAnotherRow) {
    toolbars_->add(spec({ ToolbarItem::run("file.save"), ToolbarItem::run("file.save"), ToolbarItem::run("file.save") }));
    ToolbarSpec second = spec({ ToolbarItem::run("file.save") });
    second.id = "b";
    toolbars_->add(second);
    tray_->setBounds(newui::Rect(0, 0, 400, 30));
    EXPECT_EQ(tray_->rowCount(), 1u);
    const float one = tray_->desiredSize().height;
    tray_->setBounds(newui::Rect(0, 0, 90, 30));
    EXPECT_EQ(tray_->rowCount(), 2u);
    EXPECT_EQ(tray_->desiredSize().height, one + ToolbarTray::kButtonSize + ToolbarTray::kPadding);
    EXPECT_GT(root_.findView("toolbar.b")->bounds().top(), root_.findView("toolbar.a")->bounds().top());
    tray_->setBounds(newui::Rect(0, 0, 400, 60));
    EXPECT_EQ(tray_->rowCount(), 1u);
}
