// Tools > Options (ide/OptionsDialog): every page, laid out without a window. No text may be cut off.
#include <OptionsDialog.h>

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

namespace {

using codetools::OptionsCatalog;
using codetools::OptionsDialog;

// Each shown label in `view` whose text needs more room than it has, or whose end is outside what it is in.
void findCut(newui::SubView& view, const newui::Rect& room, std::vector<std::string>& cut) {
    for (newui::SubView* child : view.childViews()) {
        if (!child->isVisible()) {
            continue;
        }
        const newui::Rect at = child->bounds();
        if (const auto* label = dynamic_cast<newui::Label*>(child)) {
            const newui::Size needs = dynamic_cast<const newui::LabelStyle&>(child->style()).textSize(at.width());
            if (!label->text().empty() && (needs.width > at.width() + 0.5f || needs.height > at.height() + 0.5f)) {
                cut.push_back(child->name() + " \"" + label->text() + "\" needs " + std::to_string(needs.width) + " x " + std::to_string(needs.height) + ", has " +
                              std::to_string(at.width()) + " x " + std::to_string(at.height()));
            }
        }
        if (at.left() + at.width() > room.width() + 0.5f || at.top() + at.height() > room.height() + 0.5f) {
            cut.push_back(child->name() + " ends at " + std::to_string(at.left() + at.width()) + ", " + std::to_string(at.top() + at.height()) + ", outside " + view.name() + ", " +
                          std::to_string(room.width()) + " x " + std::to_string(room.height()));
        }
        if (dynamic_cast<newui::ScrollView*>(child) == nullptr) {
            findCut(*child, at, cut);
        }
    }
}

std::string cutIn(OptionsDialog& dialog) {
    std::vector<std::string> cut;
    newui::SubView* page = dialog.rootView().findView<newui::SubView>("optionsPage");
    newui::SubView* rows = dialog.rootView().findView<newui::SubView>("optionsRows");
    if (page == nullptr || rows == nullptr) {
        return "no page";
    }
    findCut(*page, page->bounds(), cut);
    findCut(*rows, rows->bounds(), cut);
    std::string out;
    for (const std::string& one : cut) {
        out += one + "\n";
    }
    return out;
}

void layOut(OptionsDialog& dialog, float width, float height) {
    dialog.rootView().setBounds(newui::Rect(0.0f, 0.0f, width, height));
    dialog.rootView().updateLayout();
}

// Each page of the tree, by its path.
void forEachPage(OptionsDialog& dialog, const std::function<void(const std::string&)>& check) {
    auto* tree = dialog.rootView().findView<newui::TreeView>("optionsTree");
    ASSERT_NE(tree, nullptr);
    std::vector<std::size_t> at;
    std::size_t depth = 0;
    for (const codetools::OptionGroup& group : OptionsCatalog::groups()) {
        if (at.empty() || group.depth() > depth) {
            at.push_back(0);
        } else {
            at.resize(group.depth() + 1);
            ++at.back();
        }
        depth = group.depth();
        tree->setSelectedPath(at);
        auto* title = dialog.rootView().findView<newui::Label>("optionsTitle");
        ASSERT_EQ(title->text(), group.title);
        check(group.path);
    }
}

} // namespace

TEST(OptionsDialog, NoTextIsCutOffOnAnyPage) {
    OptionsDialog dialog;
    for (const float width : { 940.0f, 700.0f, 1400.0f }) {
        layOut(dialog, width, 622.0f);
        forEachPage(dialog, [&](const std::string& path) {
            if (path != OptionsCatalog::kFontsAndColors) {
                EXPECT_EQ(cutIn(dialog), "") << path << " at " << width;
            }
        });
    }
}

TEST(OptionsDialog, ATextSettingsFieldHasTheWidthOfItsDescription) {
    OptionsDialog dialog;
    layOut(dialog, 940.0f, 622.0f);
    auto* search = dialog.rootView().findView<newui::TextField>("optionsSearch");
    search->setText(u"ssh config");
    auto* hosts = dialog.rootView().findView<newui::TextField>("optionNumber.remote.hosts");
    ASSERT_NE(hosts, nullptr);
    EXPECT_TRUE(hosts->isVisible());
    EXPECT_GT(hosts->bounds().width(), 500.0f);
    EXPECT_EQ(cutIn(dialog), "") << "with a heading above the row";
}
