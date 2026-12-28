// Toolbars (docs/feature-roadmap.md 39): commands to buttons, their state after invalidate(), contexts, rows.

#include "../ide/CommandsController.h"
#include "../ide/ToolbarTray.h"
#include "../ide/ToolbarsController.h"

#include <newui/controls.h>
#include <newui/menus.h>
#include <newui/models.h>
#include <newui/rootview.h>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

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

TEST_F(Toolbars, AListShowsAndPicksItsOwnersRow) {
    std::vector<std::string> rows{ "Debug", "Release" };
    std::optional<std::size_t> selected;
    bool enabled = false;
    int picks = 0;
    codetools::ToolbarDropDown presets;
    presets.name = "presets";
    presets.tooltip = "Preset";
    presets.width = 120.0f;
    presets.rows = [&]() { return rows; };
    presets.selected = [&]() { return selected; };
    presets.pick = [&](std::size_t row) {
        selected = row;
        ++picks;
    };
    presets.enabled = [&]() { return enabled; };
    toolbars_->add(spec({ ToolbarItem::list(presets), ToolbarItem::run("file.save") }));
    auto* list = dynamic_cast<newui::DropDownList*>(root_.findView("presets"));
    ASSERT_NE(list, nullptr);
    EXPECT_TRUE(list->clickTakesFocus()) << "its arrow keys and Escape";
    EXPECT_FALSE(button("file.save")->clickTakesFocus());
    EXPECT_FALSE(list->isEnabled());
    EXPECT_EQ(list->selectedIndex(), std::nullopt);

    selected = 0;
    enabled = true;
    commands_->invalidate();
    EXPECT_TRUE(list->isEnabled());
    EXPECT_EQ(list->selectedIndex(), std::optional<std::size_t>(0));
    EXPECT_EQ(picks, 0) << "shown, not picked";
    std::string tooltip;
    tray_->onTooltipWanted.syncCallFirst(*tray_, *list, tooltip);
    EXPECT_EQ(tooltip, "Preset: Debug");

    list->setSelectedIndex(1);
    EXPECT_EQ(picks, 1);
    EXPECT_EQ(selected, std::optional<std::size_t>(1));

    rows = { "Release" };
    selected = 0;
    commands_->invalidate();
    EXPECT_EQ(list->model()->size(), 1u);
    EXPECT_EQ(list->selectedIndex(), std::optional<std::size_t>(0));
    EXPECT_EQ(picks, 1);
}

TEST_F(Toolbars, ATooltipCanSayWhatTheCommandDoesNow) {
    bool active = false;
    commands_->add(codetools::withTooltip([&active]() { return std::string(active ? "Continue" : "Start"); }, {"debug.continue", []() {}}));
    EXPECT_EQ(commands_->tooltip("debug.continue"), "Start");
    active = true;
    EXPECT_EQ(commands_->tooltip("debug.continue"), "Continue");
}

TEST_F(Toolbars, AReadoutShowsItsTextAtOneWidthAndItsAlarm) {
    std::string text = "Usage";
    bool alarm = false;
    codetools::ToolbarReadout usage;
    usage.widest = "5h 100%";
    usage.text = [&text]() { return text; };
    usage.alarm = [&alarm]() { return alarm; };
    EXPECT_TRUE(toolbars_->add(spec({ ToolbarItem::readout("view.grid", usage) })).empty());
    newui::ToolbarButton* shown = button("view.grid");
    ASSERT_NE(shown, nullptr);
    EXPECT_EQ(shown->text(), "Usage");
    const float width = shown->desiredSize().width;
    const std::string role = shown->textRole();
    text = "5h 93%";
    alarm = true;
    commands_->invalidate();
    EXPECT_EQ(shown->text(), "5h 93%");
    EXPECT_EQ(shown->textRole(), "ErrorText");
    EXPECT_EQ(shown->desiredSize().width, width);
    alarm = false;
    commands_->invalidate();
    EXPECT_EQ(shown->textRole(), role);
}

TEST(ToolbarLayoutText, RoundTripsAndLeavesOutWhatItCannotRead) {
    const codetools::ToolbarLayout layout = codetools::ToolbarLayout::parse("build text, debug hidden,, later-one text hidden, build, a\"b, standard wide");
    EXPECT_EQ(layout.format(), "build text, debug hidden, later-one text hidden, standard");
    EXPECT_EQ(codetools::ToolbarLayout::parse(layout.format()).format(), layout.format());
    EXPECT_TRUE(codetools::ToolbarLayout::parse("").entries.empty());
}

TEST_F(Toolbars, TheUsersLayoutHidesOrdersAndNamesAndResets) {
    toolbars_->add(spec({ ToolbarItem::run("file.save") }));
    ToolbarSpec second = spec({ ToolbarItem::run("view.rulers") });
    second.id = "b";
    second.title = "B";
    toolbars_->add(second);
    tray_->setBounds(newui::Rect(0, 0, 600, 30));
    int changes = 0;
    toolbars_->onLayoutChanged.add([&changes](ToolbarsController&) {
        ++changes;
        return newui::SyncReturn::Handled;
    });
    newui::View* a = root_.findView("toolbar.a");
    newui::View* b = root_.findView("toolbar.b");
    EXPECT_EQ(toolbars_->layout(), "");
    EXPECT_FALSE(commands_->enabled("toolbars.reset"));
    EXPECT_EQ(commands_->checked("toolbars.show.b"), std::optional<bool>(true));

    commands_->run("toolbars.show.b");
    EXPECT_FALSE(b->isVisible());
    EXPECT_EQ(changes, 1);
    EXPECT_EQ(toolbars_->layout(), "a, b hidden");
    EXPECT_TRUE(commands_->enabled("toolbars.reset"));
    commands_->run("toolbars.show.a");
    EXPECT_FALSE(tray_->isVisible()) << "nothing to show";

    toolbars_->setLayout("b, gone hidden, a text");
    EXPECT_EQ(changes, 2) << "not the user's change";
    EXPECT_TRUE(tray_->isVisible());
    EXPECT_LT(b->bounds().left(), a->bounds().left());
    EXPECT_EQ(button("file.save")->text(), "file.save");
    EXPECT_GT(button("file.save")->desiredSize().width, ToolbarTray::kButtonSize);
    EXPECT_EQ(toolbars_->layout(), "b, gone hidden, a text") << "a toolbar this version doesn't have is kept";

    commands_->run("toolbars.reset");
    EXPECT_EQ(changes, 3);
    EXPECT_EQ(toolbars_->layout(), "");
    EXPECT_LT(a->bounds().left(), b->bounds().left());
    EXPECT_EQ(button("file.save")->text(), "");
    EXPECT_EQ(button("file.save")->desiredSize().width, ToolbarTray::kButtonSize);
}

TEST_F(Toolbars, AToolbarWiderThanARowKeepsWhatFitsAndAButtonForTheRest) {
    toolbars_->add(spec({ ToolbarItem::run("file.save"), ToolbarItem::separator(), ToolbarItem::run("view.rulers"), ToolbarItem::run("view.grid") }));
    const newui::View* overflow = root_.findView("toolbar.a.overflow");
    ASSERT_NE(overflow, nullptr);
    tray_->setBounds(newui::Rect(0, 0, 600, 30));
    EXPECT_FALSE(overflow->isVisible());
    EXPECT_TRUE(button("view.grid")->isVisible());

    tray_->setBounds(newui::Rect(0, 0, 80, 30));
    EXPECT_TRUE(overflow->isVisible());
    EXPECT_TRUE(button("file.save")->isVisible());
    EXPECT_FALSE(button("view.rulers")->isVisible());
    EXPECT_FALSE(button("view.grid")->isVisible());
    EXPECT_LE(overflow->bounds().right(), 80.0f);
    EXPECT_GE(overflow->bounds().left(), root_.findView("toolbar.a")->bounds().right());
    EXPECT_EQ(tray_->rowCount(), 1u);

    tray_->setBounds(newui::Rect(0, 0, 600, 30));
    EXPECT_FALSE(overflow->isVisible());
    EXPECT_TRUE(button("view.rulers")->isVisible());
    EXPECT_TRUE(button("view.grid")->isVisible());
}
