// The debug dock's models and DebugPanels, headless (no window).
#include "../extension/NativeEditControls/DebugPanels.h"

#include <newui/utils.h>

#include <gtest/gtest.h>

#include <fstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using namespace CodeToolsVsix;

namespace {

std::uint32_t lineOf(const std::string& marker) {
    std::ifstream in(DEBUG_FIXTURE_SOURCE);
    std::string text;
    std::uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

std::string cell(newui::TableModel& model, std::size_t row, std::size_t column) {
    std::any v = model.value(std::make_pair(row, column));
    const std::string* s = std::any_cast<std::string>(&v);
    return s != nullptr ? *s : std::string("<none>");
}

std::string treeText(newui::TreeModel& model, const std::vector<std::size_t>& path) {
    std::any v = model.value(path);
    const std::string* s = std::any_cast<std::string>(&v);
    return s != nullptr ? *s : std::string("<none>");
}

// Runs the fixture to a breakpoint on `line` and returns once the controller has reported it.
bool runTo(DebugController& c, std::uint32_t line, std::vector<DebugController::Report>& reports) {
    c.toggleBreakpoint(DEBUG_FIXTURE_SOURCE, line);
    c.setChangedHandler([&](const DebugController::Report& r) { reports.push_back(r); });
    if (!c.start(DEBUG_FIXTURE_EXE).ok) {
        return false;
    }
    for (int i = 0; i < 300 && (reports.empty() || reports.back().current.line != line); ++i) {
        c.poll();
        ::Sleep(25);
    }
    return !reports.empty() && reports.back().current.line == line;
}

} // namespace

TEST(StackTableModel, ShowsMarkerFunctionLocationAndModule) {
    dbg::StackFrame top;
    top.index = 0;
    top.function = "compute";
    top.module = "target";
    top.where.file = "C:/src/target.cpp";
    top.where.line = 9;
    dbg::StackFrame outer;
    outer.index = 1;
    outer.function = "BaseThreadInitThunk";
    outer.module = "KERNEL32";

    StackTableModel model;
    int changes = 0;
    model.onChanged.add([&](newui::Model&) {
        ++changes;
        return newui::SyncReturn::Handled;
    });
    model.set({top, outer});

    EXPECT_EQ(changes, 1);
    EXPECT_EQ(model.rowCount(), 2u);
    EXPECT_EQ(model.columnCount(), 4u);
    EXPECT_EQ(cell(model, 0, 0), "=>");
    EXPECT_EQ(cell(model, 1, 0), "");
    EXPECT_EQ(cell(model, 0, 1), "compute");
    EXPECT_EQ(cell(model, 0, 2), "target.cpp:9");
    EXPECT_EQ(cell(model, 1, 2), "no source");
    EXPECT_EQ(cell(model, 1, 3), "KERNEL32");
    EXPECT_EQ(model.columnTitle(1), "Function");
    EXPECT_EQ(cell(model, 5, 0), "<none>");   // past the end
}

// Runs of frames that are not the user's are one row, which opens; the selected frame is never hidden.
TEST(StackTableModel, ExternalFramesAreBehindOneRow) {
    std::vector<dbg::StackFrame> frames(5);
    const char* const names[] = {"bobContractFailed", "half:", "main", "bobMain", "BaseThreadInitThunk"};
    for (std::uint32_t i = 0; i < 5; ++i) {
        frames[i].index = i;
        frames[i].function = names[i];
        frames[i].external = i == 0 || i > 2;
    }
    StackTableModel model;
    model.set(frames, 1);
    ASSERT_EQ(model.rowCount(), 4u);
    EXPECT_EQ(cell(model, 0, 1), "External code (1 frame)");
    EXPECT_EQ(cell(model, 1, 1), "half:");
    EXPECT_EQ(cell(model, 3, 1), "External code (2 frames)");
    EXPECT_EQ(model.frameAt(3), nullptr);
    EXPECT_EQ(model.rowOf(1).value_or(99), 1u);
    EXPECT_FALSE(model.rowOf(4).has_value());

    model.toggleGroup(3);
    ASSERT_EQ(model.rowCount(), 6u);
    EXPECT_TRUE(model.groupOpen(3));
    EXPECT_EQ(cell(model, 5, 1), "BaseThreadInitThunk");
    model.set(frames, 1, false);   // the same stop, reported again
    EXPECT_EQ(model.rowCount(), 6u);
    model.toggleGroup(3);
    EXPECT_EQ(model.rowCount(), 4u);

    model.set(frames, 4);   // the user picked one of them
    EXPECT_TRUE(model.rowOf(4).has_value());
    model.set(frames, 1);
    EXPECT_EQ(model.rowCount(), 4u);
    model.setShowExternal(true);
    EXPECT_EQ(model.rowCount(), 5u);
    EXPECT_EQ(cell(model, 0, 1), "bobContractFailed");
}

TEST(BreakpointTableModel, SaysHowItWasPlaced) {
    dbg::BreakpointInfo bp;
    bp.requested.file = "C:/src/app.bob";
    bp.requested.line = 9;
    bp.bound.file = bp.requested.file;
    bp.bound.line = 11;
    bp.pending = false;
    bp.addresses = {1, 2, 3};
    bp.enabled = false;
    BreakpointTableModel model;
    model.set({bp});
    EXPECT_EQ(cell(model, 0, 0), "(off) app.bob:9");
    EXPECT_EQ(cell(model, 0, 2), "app.bob:11, 3 addresses");
    bp.note = "matched by file name only";
    model.set({bp});
    EXPECT_EQ(cell(model, 0, 2), "app.bob:11, 3 addresses (matched by file name only)");
}

TEST(BreakpointTableModel, ShowsPendingConditionAndBoundLocation) {
    dbg::BreakpointInfo bound;
    bound.requested.file = "C:/src/target.cpp";
    bound.requested.line = 9;
    bound.bound = bound.requested;
    bound.pending = false;
    dbg::BreakpointInfo pending;
    pending.requested.file = "C:/src/lib.cpp";
    pending.requested.line = 40;
    pending.condition = "a == 3";
    pending.pending = true;

    BreakpointTableModel model;
    model.set({bound, pending});
    EXPECT_EQ(model.rowCount(), 2u);
    EXPECT_EQ(cell(model, 0, 0), "target.cpp:9");
    EXPECT_EQ(cell(model, 0, 1), "none");
    EXPECT_EQ(cell(model, 0, 2), "target.cpp:9");
    EXPECT_EQ(cell(model, 1, 1), "a == 3");
    EXPECT_EQ(cell(model, 1, 2), "pending");
}

TEST(VariableTreeModel, RowTextShowsNameValueTypeAndChangeMarker) {
    DebugController::VarNode node;
    node.var.name = "sum";
    node.var.value = "7";
    node.var.type = "int";
    EXPECT_EQ(VariableTreeModel::rowText(node), "sum = 7   (int)");
    node.changed = true;
    EXPECT_EQ(VariableTreeModel::rowText(node), "* sum = 7   (int)");
    node.changed = false;
    node.var.value.clear();
    node.error = "no symbol";
    EXPECT_EQ(VariableTreeModel::rowText(node), "sum = <no symbol>");   // an error row drops the type
}

TEST(VariableTreeModel, UnloadedNodeOffersAPlaceholderUntilExpanded) {
    DebugController c;
    std::vector<DebugController::Report> reports;
    // The step after `Player p{...}` has run, so p exists.
    ASSERT_TRUE(runTo(c, lineOf("MARK_LOCALS"), reports));

    VariableTreeModel model(c, false);
    EXPECT_EQ(model.childCount({}), c.locals().size());
    ASSERT_FALSE(c.locals().empty());

    std::size_t pIndex = c.locals().size();
    for (std::size_t i = 0; i < c.locals().size(); ++i) {
        if (c.locals()[i].var.name == "p") {
            pIndex = i;
        }
    }
    ASSERT_LT(pIndex, c.locals().size());
    EXPECT_EQ(model.childCount({pIndex}), 1u);          // placeholder
    EXPECT_EQ(treeText(model, {pIndex, 0}), "...");

    ASSERT_TRUE(c.expand(false, {pIndex}));
    EXPECT_GT(model.childCount({pIndex}), 0u);
    EXPECT_NE(treeText(model, {pIndex, 0}), "...");
    EXPECT_NE(treeText(model, {pIndex}).find("p"), std::string::npos) << treeText(model, {pIndex});
    c.stop();
}

TEST(DebugPanels, HasTheFiveTabsAndTakesAReport) {
    DebugController c;
    DebugPanels panels(c);
    ASSERT_NE(panels.tabs(), nullptr);
    EXPECT_EQ(panels.tabs()->tabCount(), 5u);

    std::vector<DebugController::Report> reports;
    ASSERT_TRUE(runTo(c, lineOf("MARK_LOCALS"), reports));
    panels.update(reports.back());   // must not throw or recurse into selectFrame
    EXPECT_EQ(c.selectedFrame(), 0u);
    panels.setConsole("hello");

    auto* status = dynamic_cast<newui::TextField*>(panels.view()->findView("debugStatus"));
    ASSERT_NE(status, nullptr);
    const std::string paused = newui::utf16ToUtf8(status->text());
    EXPECT_EQ(paused.find("Paused"), 0u) << paused;
    EXPECT_NE(paused.find("compute  target.cpp:" + std::to_string(lineOf("MARK_LOCALS"))), std::string::npos) << paused;
    // The stack stays while it runs; where it last stopped isn't where it is.
    DebugController::Report running = reports.back();
    running.state = dbg::SessionState::Running;
    running.newStop = false;
    ASSERT_FALSE(running.stack.empty());
    panels.update(running);
    EXPECT_EQ(newui::utf16ToUtf8(status->text()), "Running");
    c.stop();
}
