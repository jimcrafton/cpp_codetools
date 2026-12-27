// QuickPickModel: what a quick pick shows while its items arrive.

#include "../ide/QuickPickModel.h"

#include <gtest/gtest.h>

#include "../3rdparty/newui/unittests/testowner.h"

using codetools::QuickPickItem;
using codetools::QuickPickModel;

namespace {

std::vector<QuickPickItem> named(const std::vector<std::string>& names) {
    std::vector<QuickPickItem> out;
    for (const std::string& name : names) {
        QuickPickItem item;
        item.text = name;
        out.push_back(item);
    }
    return out;
}

std::string rows(const QuickPickModel& model) {
    std::string out;
    for (std::size_t i = 0; i < model.rows().size(); ++i) {
        out += (out.empty() ? "" : " ") + model.item(i)->text + (model.selected() == i ? "*" : "");
    }
    return out;
}

class QuickPick : public ::testing::Test {
protected:
    TestOwner owner_;
    QuickPickModel* model_ = owner_.make<QuickPickModel>();
};

}  // namespace

TEST_F(QuickPick, ShowsItemsInTheirOrderUntilSomethingIsTyped) {
    model_->reset("pick");
    model_->add(named({ "beta", "alphabet", "alpha" }));
    EXPECT_EQ(rows(*model_), "beta* alphabet alpha");
    EXPECT_FALSE(model_->touched());
    model_->setQuery("alpha");
    EXPECT_EQ(rows(*model_), "alpha* alphabet");
    model_->setQuery("alphab");
    EXPECT_EQ(rows(*model_), "alphabet*");
    model_->setQuery("a");
    EXPECT_EQ(model_->matchCount(), 3u);
}

TEST_F(QuickPick, ItemsThatComeLaterDontMoveTheSelection) {
    model_->reset("");
    model_->add(named({ "areaOfShape", "areas" }));
    model_->setQuery("area");
    model_->moveSelection(1);
    const std::string chosen = model_->selectedItem()->text;
    model_->add(named({ "area" }));
    EXPECT_EQ(model_->item(0)->text, "area");
    EXPECT_EQ(model_->selectedItem()->text, chosen);
}

TEST_F(QuickPick, TheSelectionStaysWhenBetterItemsFillTheList) {
    model_->reset("");
    model_->add(named({ "xaxbxc" }));
    model_->setQuery("abc");
    model_->add(named(std::vector<std::string>(QuickPickModel::kMaxRows + 5, "abc")));
    EXPECT_EQ(model_->rows().size(), QuickPickModel::kMaxRows);
    EXPECT_EQ(model_->selectedItem()->text, "xaxbxc");
    EXPECT_NE(model_->footer().find("more..."), std::string::npos) << model_->footer();
}

TEST_F(QuickPick, StepsGoAroundAndPagesStop) {
    model_->reset("");
    model_->add(named({ "a", "b", "c" }));
    model_->moveSelection(-1);
    EXPECT_EQ(rows(*model_), "a b c*");
    model_->moveSelection(1);
    EXPECT_EQ(rows(*model_), "a* b c");
    model_->moveSelection(10);
    EXPECT_EQ(rows(*model_), "a b c*");
}

TEST_F(QuickPick, TheBottomLineSaysWhatIsGoingOn) {
    model_->reset("");
    model_->setBusy(true);
    EXPECT_EQ(model_->footer(), "Looking...");
    model_->setNote("The C++ files are still being read");
    EXPECT_EQ(model_->footer(), "The C++ files are still being read");
    model_->setNote("");
    model_->setBusy(false);
    EXPECT_EQ(model_->footer(), "Nothing to show");
    model_->add(named({ "a" }));
    EXPECT_EQ(model_->footer(), "");
    model_->setQuery("z");
    EXPECT_EQ(model_->footer(), "Nothing fits");
}
