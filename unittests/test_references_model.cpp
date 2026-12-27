// ReferencesModel with a search whose matches arrive while it runs (Find in Files).

#include "../ide/ReferencesModel.h"

#include <gtest/gtest.h>

#include "../3rdparty/newui/unittests/testowner.h"

using CodeToolsVsix::SymbolUsePlace;
using CodeToolsVsix::UseKind;
using codetools::ReferencesModel;

namespace {

SymbolUsePlace match(const std::string& file, std::size_t line) {
    SymbolUsePlace use;
    use.file = file;
    use.line = line;
    use.kind = UseKind::Match;
    return use;
}

ReferencesModel::Search textSearch(const std::string& name) {
    ReferencesModel::Search search;
    search.found.name = name;
    search.ofText = true;
    search.running = true;
    return search;
}

}  // namespace

TEST(ReferencesModel, MatchesStreamInAndTheOneSteppedToStays) {
    TestOwner owner;
    ReferencesModel* model = owner.make<ReferencesModel>();
    const std::uint64_t id = model->add(textSearch("\"x\""));
    model->append(id, { match("a", 1), match("a", 2) }, "1 file searched");
    model->step(1);
    model->step(1);
    model->append(id, { match("b", 1) }, "2 files searched");
    EXPECT_EQ(model->current(), std::optional<std::size_t>(1));
    EXPECT_EQ(model->summary(), "3 matches of \"x\" in 2 files so far. 2 files searched");
    EXPECT_EQ(model->step(1)->file, "b");
    model->finish(id, "9 files searched");
    EXPECT_EQ(model->summary(), "3 matches of \"x\" in 2 files. 9 files searched");
}

TEST(ReferencesModel, ASearchThatWasReplacedGetsNoMore) {
    TestOwner owner;
    ReferencesModel* model = owner.make<ReferencesModel>();
    const std::uint64_t first = model->add(textSearch("1"));
    const std::uint64_t second = model->add(textSearch("2"));
    model->append(first, { match("a", 1) }, "");
    EXPECT_TRUE(model->empty());
    model->setPinned(true);
    const std::uint64_t third = model->add(textSearch("3"));
    model->append(second, { match("a", 1) }, "");   // pinned: it goes on, not shown
    EXPECT_TRUE(model->empty());
    EXPECT_EQ(model->searches()[0].found.uses.size(), 1u);
    model->append(third, { match("b", 1) }, "");
    EXPECT_EQ(model->size(), 1u);
}
