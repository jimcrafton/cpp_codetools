// The text of a merge's result: what is taken, typed and undone (ide/git/MergeResultModel).
#include <git/MergeResultModel.h>

#include <newui/utils.h>

#include <gtest/gtest.h>

#include <random>

namespace {

using codetools::MergeResultModel;
using newui::text::TextRange;
using Side = git::MergeSide;

const std::wstring kBase = L"a\nb\nc\nd\ne\nf\ng\nh\n";
const std::wstring kMine = L"a\nB\nc\nd\nmine one;\nmine two;\nf\ng\nh\n";
const std::wstring kTheirs = L"a\nb\nc\nd\ntheirs;\nf\ng\nH\n";
const std::wstring kFile = L"a\nB\nc\nd\n<<<<<<< HEAD\nmine one;\nmine two;\n=======\ntheirs;\n>>>>>>> x\nf\ng\nH\n";
constexpr std::size_t kConflict = 3;   // . m . C . t

// A TextModel is a Model: a test's own, freed at the end.
class MergeResult : public ::testing::Test {
protected:
    void SetUp() override {
        model_ = new MergeResultModel();
        model_->load(git::readMerge(kMine, kBase, kTheirs, kFile));
        ASSERT_EQ(model_->places().size(), 6u);
        ASSERT_TRUE(model_->isConflict(kConflict));
        refused_ = model_->onRefused.add([this](MergeResultModel&, const std::string&) {
            ++refusals_;
            return newui::SyncReturn::Handled;
        });
    }
    void TearDown() override {
        refused_.disconnect();
        model_->free();
    }
    std::wstring saved() const { return model_->savedText(L"HEAD", L"x"); }
    std::wstring with(const std::wstring& conflict) const { return L"a\nB\nc\nd\n" + conflict + L"f\ng\nH\n"; }

    MergeResultModel* model_ = nullptr;
    newui::Connection refused_;
    std::size_t refusals_ = 0;
};

}  // namespace

TEST_F(MergeResult, StartsAsTheFileIs) {
    EXPECT_EQ(saved(), kFile);
    EXPECT_EQ(model_->shownText(), with(L""));
    EXPECT_EQ(model_->openCount(), 1u);
    EXPECT_TRUE(model_->isClean());
    EXPECT_FALSE(model_->canUndo());
}

TEST_F(MergeResult, TakenSidesAndLinesGoBackWithUndo) {
    model_->takeSide(kConflict, Side::Theirs);
    EXPECT_EQ(saved(), with(L"theirs;\n"));
    EXPECT_EQ(model_->openCount(), 0u);
    model_->takeLine(kConflict, {Side::Mine, 1});
    model_->takeLine(kConflict, {Side::Mine, 0});
    EXPECT_EQ(saved(), with(L"theirs;\nmine one;\nmine two;\n"));
    model_->swapSides(kConflict);
    EXPECT_EQ(saved(), with(L"mine one;\nmine two;\ntheirs;\n"));
    model_->takeSide(kConflict, Side::Mine);   // all of it is in: out
    EXPECT_EQ(saved(), with(L"theirs;\n"));
    for (std::size_t i = 0; i < 5; ++i) {
        ASSERT_TRUE(model_->undo());
    }
    EXPECT_EQ(saved(), kFile);
    EXPECT_EQ(model_->openCount(), 1u);
    EXPECT_TRUE(model_->isClean());
    for (std::size_t i = 0; i < 4; ++i) {
        ASSERT_TRUE(model_->redo());
    }
    EXPECT_EQ(saved(), with(L"mine one;\nmine two;\ntheirs;\n"));
    EXPECT_EQ(model_->places()[kConflict].picks.front().side, Side::Mine);
}

TEST_F(MergeResult, LeftEmptyIsADecisionAndAnUndoStep) {
    model_->leaveEmpty(kConflict);
    EXPECT_EQ(saved(), with(L""));
    EXPECT_EQ(model_->openCount(), 0u);
    ASSERT_TRUE(model_->undo());
    EXPECT_EQ(saved(), kFile);
}

TEST_F(MergeResult, TypedTextIsNotThrownAway) {
    model_->takeSide(kConflict, Side::Theirs);
    const std::size_t at = model_->places()[kConflict].start;
    model_->insert(at + 6, u" and mine");
    EXPECT_EQ(saved(), with(L"theirs and mine;\n"));
    EXPECT_TRUE(model_->places()[kConflict].edited);
    model_->takeSide(kConflict, Side::Mine);
    EXPECT_EQ(refusals_, 1u);
    EXPECT_EQ(saved(), with(L"theirs and mine;\n"));
    model_->startOver(kConflict);
    EXPECT_EQ(saved(), kFile);
    ASSERT_TRUE(model_->undo());
    EXPECT_EQ(saved(), with(L"theirs and mine;\n"));
    EXPECT_TRUE(model_->places()[kConflict].edited);
    model_->remove(TextRange(at + 6, 9));
    EXPECT_FALSE(model_->places()[kConflict].edited) << "as taken again";
}

TEST_F(MergeResult, TheHeadRowCantBeEdited) {
    const std::size_t head = model_->firstOffset(kConflict);
    const std::wstring before = model_->shownText();
    model_->insert(head, u"x");
    model_->remove(TextRange(head, 1));
    model_->remove(TextRange(head - 1, 1));                // the break before it
    model_->remove(TextRange(0, model_->length()));
    model_->setText(u"x");
    EXPECT_EQ(refusals_, 5u);
    EXPECT_EQ(model_->shownText(), before);
    EXPECT_FALSE(model_->canUndo());
    model_->remove(TextRange(head - 2, 2));                // the whole line before it
    EXPECT_EQ(refusals_, 5u);
    EXPECT_EQ(model_->savedText(L"HEAD", L"x"), L"a\nB\nc\n" + kFile.substr(kFile.find(L"<<<")));
}

TEST_F(MergeResult, AChangeOfOneSideCanBeTakenOut) {
    model_->toggle(1);
    EXPECT_EQ(model_->shownText(), L"a\nb\nc\nd\nf\ng\nH\n");
    model_->toggle(5);
    EXPECT_EQ(model_->shownText(), L"a\nb\nc\nd\nf\ng\nh\n");
    model_->toggle(1);
    EXPECT_EQ(model_->shownText(), L"a\nB\nc\nd\nf\ng\nh\n");
    EXPECT_EQ(refusals_, 0u);
}

TEST_F(MergeResult, MarkersTypedInKeepItOpen) {
    model_->put(kConflict, {L"<<<<<<< a", L"1", L"=======", L"2", L">>>>>>> b"});
    EXPECT_TRUE(model_->isOpen(kConflict));
    model_->put(kConflict, {L"both;"});
    EXPECT_FALSE(model_->isOpen(kConflict));
    EXPECT_EQ(saved(), with(L"both;\n"));
}

// Whatever is done, undoing all of it gives the file back, and the places always fit the text.
TEST_F(MergeResult, UndoFitsAfterAnything) {
    std::mt19937 random(11);
    const auto pick = [&](std::size_t below) { return static_cast<std::size_t>(random() % below); };
    for (std::size_t round = 0; round < 200; ++round) {
        std::vector<std::wstring> texts = {saved()};
        for (std::size_t n = 0; n < 30; ++n) {
            const std::size_t steps = model_->undoStepCount();
            const std::size_t at = pick(model_->length() + 1);
            switch (pick(8)) {
                case 0: model_->takeSide(kConflict, pick(2) == 0 ? Side::Mine : Side::Theirs); break;
                case 1: model_->takeLine(kConflict, {Side::Mine, pick(2)}); break;
                case 2: model_->toggle(pick(2) == 0 ? 1 : 5); break;
                case 3: model_->startOver(kConflict); break;
                case 4: model_->insert(at, pick(3) == 0 ? u"\n" : u"xy"); break;
                case 5: model_->remove(TextRange(at, 1 + pick(4))); break;
                case 6: model_->replace(TextRange(at, pick(3)), u"q\n"); break;
                default: model_->undo(); break;
            }
            for (std::size_t i = 0; i < model_->places().size(); ++i) {
                ASSERT_LE(model_->firstOffset(i), model_->endOffset(i));
                if (model_->isConflict(i)) {
                    const std::size_t head = model_->firstOffset(i);
                    ASSERT_TRUE(model_->storage().at(head) == u'\n' && (head == 0 || model_->storage().at(head - 1) == u'\n'));
                }
            }
            const std::size_t now = model_->undoStepCount();
            if (now != steps) {
                texts.resize(now);
                texts.push_back(saved());
            } else {
                texts.back() = saved();
            }
        }
        while (model_->undo()) {
            texts.pop_back();
            ASSERT_EQ(saved(), texts.back()) << round;
        }
        ASSERT_EQ(saved(), kFile);
    }
}
