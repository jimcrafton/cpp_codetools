// The History tab's rows (ide/git/HistoryModel).
#include <git/HistoryModel.h>

#include "../3rdparty/newui/unittests/testowner.h"

#include <gtest/gtest.h>

using codetools::HistoryModel;

namespace
{
    constexpr std::int64_t kNow = 1798500000;   // Dec 2026

    // main: a - b - c - m - e, work: b - w - x, merged by m. Newest first.
    git::History sample()
    {
        git::History history;
        const auto add = [&history](const char* id, std::vector<std::string> parents, const char* subject, const char* email = "other@example.invalid") {
            git::Commit commit;
            commit.id = id;
            commit.parents = std::move(parents);
            commit.subject = subject;
            commit.author = "Other";
            commit.email = email;
            commit.time = kNow;
            history.commits.push_back(std::move(commit));
        };
        add("e", { "m" }, "Last", "me@example.invalid");
        add("m", { "c", "x" }, "Merge work");
        add("x", { "w" }, "Work two");
        add("w", { "b" }, "Work one");
        add("c", { "b" }, "Main three");
        add("b", { "a" }, "Main two");
        add("a", {}, "Main one");
        const auto ref = [&history](const char* name, git::Ref::Kind kind, const char* commit) {
            git::Ref one;
            one.name = name;
            one.kind = kind;
            one.commit = commit;
            one.current = one.name == "main";
            history.refs.push_back(one);
        };
        ref("main", git::Ref::Kind::Branch, "e");
        ref("work", git::Ref::Kind::Branch, "x");
        ref("origin/work", git::Ref::Kind::RemoteBranch, "x");
        ref("origin/main", git::Ref::Kind::RemoteBranch, "m");
        ref("v1", git::Ref::Kind::Tag, "a");
        history.main = "main";
        history.head = "e";
        history.userEmail = "me@example.invalid";
        return history;
    }

    std::string lit(const HistoryModel& model)
    {
        std::string ids;
        for (std::size_t row = 0; row < model.size(); ++row)
        {
            ids += model.isFaded(row) ? "" : model.commitOf(row).id;
        }
        return ids;
    }
}

TEST(HistoryModel, PicksABranchAndSaysWhatBecameOfIt)
{
    TestOwner owner;
    auto* model = owner.make<HistoryModel>();
    model->setFolded(false);
    model->set(sample(), kNow);
    ASSERT_EQ(model->size(), 7u);
    EXPECT_EQ(lit(*model), "emxwcba");
    EXPECT_EQ(model->branchNames(), (std::vector<std::string>{ "main", "work", "origin/work", "origin/main" }));
    EXPECT_EQ(model->selected(), 0u);
    EXPECT_EQ(model->authorOf(0), "You");
    EXPECT_EQ(model->authorOf(1), "Other");
    model->setBranch("work");
    EXPECT_EQ(lit(*model), "mxw");
    EXPECT_EQ(model->about().rfind("work: 2 commits, in main since ", 0), 0u) << model->about();
    EXPECT_NE(model->about().find("(Merge work)"), std::string::npos) << model->about();
    model->setBranch("main");
    EXPECT_EQ(lit(*model).size(), 7u) << "all of it is in main";
    model->setBranch("no such");
    EXPECT_EQ(model->branch(), "");
}

TEST(HistoryModel, ARemoteBranchAtTheSameCommitHasNoLabelOfItsOwn)
{
    TestOwner owner;
    auto* model = owner.make<HistoryModel>();
    model->set(sample(), kNow);
    const auto names = [model](const char* id) {
        std::string all;
        for (const HistoryModel::Label& label : model->labelsOf(model->graph().indexOf(id)))
        {
            all += label.name + (label.tag ? " tag" : "") + (label.current ? " current" : "") + ";";
        }
        return all;
    };
    EXPECT_EQ(names("x"), "work;");
    EXPECT_EQ(names("e"), "main current;");
    EXPECT_EQ(names("m"), "origin/main;");
    EXPECT_EQ(names("a"), "v1 tag;");
    EXPECT_EQ(names("b"), "");
}

TEST(HistoryModel, FindsAndGoesRound)
{
    TestOwner owner;
    auto* model = owner.make<HistoryModel>();
    model->setFolded(false);
    model->set(sample(), kNow);
    model->setFind("WORK");
    EXPECT_EQ(lit(*model), "mxw");
    EXPECT_EQ(model->about(), "3 commits have \"WORK\"");
    EXPECT_EQ(model->commitOf(model->nextLit(0, 1)).id, "m");
    const std::size_t last = model->nextLit(0, -1);
    EXPECT_EQ(model->commitOf(last).id, "w");
    EXPECT_EQ(model->commitOf(model->nextLit(last, 1)).id, "m");
    model->setFind("nothing has this");
    EXPECT_EQ(model->nextLit(3, 1), 3u);
    EXPECT_EQ(model->about(), "No commit has \"nothing has this\"");
}

TEST(HistoryModel, KeepsWhatIsSelectedWhenItIsReadAgain)
{
    TestOwner owner;
    auto* model = owner.make<HistoryModel>();
    git::History shorter = sample();
    shorter.commits.erase(shorter.commits.begin());   // before e was made
    shorter.refs[0].commit = "m";
    shorter.head = "m";
    model->set(shorter, kNow);
    std::size_t selections = 0;
    model->onSelected.add([&selections](HistoryModel&) {
        ++selections;
        return newui::SyncReturn::Ignored;
    });
    model->select(model->graph().indexOf("c"));
    model->setFiles(*model->selected(), { git::ComparedFile() });
    EXPECT_EQ(selections, 1u);
    model->set(sample(), kNow);
    ASSERT_TRUE(model->selected().has_value());
    EXPECT_EQ(model->history().commits[*model->selected()].id, "c");
    EXPECT_EQ(model->files().size(), 1u) << "the same commit: not read again";
    EXPECT_EQ(selections, 1u);
    model->setFiles(model->graph().indexOf("a"), {});
    EXPECT_EQ(model->files().size(), 1u) << "another's";
    model->setNote("No repository is open");
    EXPECT_FALSE(model->selected().has_value());
    EXPECT_EQ(model->about(), "No repository is open");
    EXPECT_EQ(model->size(), 0u);
}

TEST(HistoryModel, SelectingInAFoldOpensIt)
{
    git::History history;
    for (int i = 9; i >= 0; --i)
    {
        git::Commit commit;
        commit.id = std::string(1, static_cast<char>('a' + i));
        if (i > 0)
        {
            commit.parents = { std::string(1, static_cast<char>('a' + i - 1)) };
        }
        commit.subject = "Commit " + std::to_string(i);
        commit.time = kNow;
        history.commits.push_back(std::move(commit));
    }
    git::Ref main;
    main.name = "main";
    main.commit = "j";
    history.refs = { main };
    history.main = "main";
    history.head = "j";
    TestOwner owner;
    auto* model = owner.make<HistoryModel>();
    model->set(history, kNow);
    ASSERT_LT(model->size(), 10u);
    model->select(model->graph().indexOf("e"));
    ASSERT_TRUE(model->selectedRow().has_value());
    EXPECT_FALSE(model->layout().rows[*model->selectedRow()].folded());
    EXPECT_EQ(model->commitOf(*model->selectedRow()).id, "e");
    const std::size_t rows = model->size();
    model->setFolded(false);
    EXPECT_EQ(model->size(), 10u);
    EXPECT_LE(rows, 10u);
    EXPECT_THROW(model->select(10), std::runtime_error);
}

TEST(HistoryModel, AFilesCommitsAreOneLine)
{
    git::History history = sample();
    history.commits = { history.commits[0], history.commits[2], history.commits[6] };   // e, x and a: none the parent of another
    history.refs.clear();
    history.main.clear();
    history.changes.resize(3);
    history.changes[1].oldPath = "old.cpp";
    TestOwner owner;
    auto* model = owner.make<HistoryModel>("new.cpp");
    model->setFolded(false);
    model->set(history, kNow);
    ASSERT_EQ(model->size(), 3u);
    EXPECT_EQ(model->layout().lanes, 1u);
    EXPECT_EQ(model->beforeIt(0), std::vector<std::string>{ "x" });
    EXPECT_TRUE(model->beforeIt(2).empty());
    EXPECT_EQ(model->textOf(1), "Work two  (was old.cpp)");
    EXPECT_EQ(model->dateOf(0).rfind("You, ", 0), 0u) << model->dateOf(0);
    EXPECT_EQ(model->about().rfind("new.cpp: 3 commits by 2 people since ", 0), 0u) << model->about();
    ASSERT_NE(model->change(), nullptr);
    model->set(git::History(), kNow);
    EXPECT_EQ(model->change(), nullptr);
    EXPECT_EQ(model->about(), "No commit has new.cpp");
}
