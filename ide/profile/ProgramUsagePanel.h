#pragma once

#include "UsageGraph.h"

#include <newui/controllers.h>
#include <newui/items.h>
#include <newui/subview.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace newui
{
    class Label;
    class ListView;
}

namespace codetools
{
    // A process in the table: name, pid, cores, memory.
    class ProcessListItem : public newui::ListItem
    {
    public:
        // The columns after the name, as wide as their headings in programusagepanel.newui.
        static constexpr float kPidWidth = 60.0f;
        static constexpr float kCoresWidth = 50.0f;
        static constexpr float kMemoryWidth = 76.0f;
        static constexpr float kEdge = 6.0f;

        ProcessListItem() = default;
        void paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller) override;
    };

    // The table's rows, for its items to paint. Base: newui::ListController. Owner: the list view.
    class ProcessListController : public newui::ListController
    {
    public:
        void setProcesses(std::vector<profile::UsagePoint::Process> processes) { processes_ = std::move(processes); }
        const std::vector<profile::UsagePoint::Process>& processes() const { return processes_; }

        newui::ListItem* createItem(std::size_t index) override;
        void releaseItem(newui::Item* item) override;

    private:
        std::vector<profile::UsagePoint::Process> processes_;
        std::vector<std::unique_ptr<ProcessListItem>> pool_;   // painted with, then handed back
    };

    // What the Performance panel shows (programusagepanel.newui): the program, its CPU above its memory over the same time, the latest
    // numbers, and its processes. While it is hidden nothing is worked out or drawn.
    // Base: newui::SubView. Owner: the dock panel's body (addChild).
    class ProgramUsagePanel : public newui::SubView
    {
    public:
        explicit ProgramUsagePanel(ProgramUsageModel& model);

        // A mark on a graph was clicked.
        newui::Delegate<ProgramUsagePanel, const ProgramUsageModel::Mark&> onMarkClicked;

        void paint(BLContext& ctx) override;

    protected:
        void beforeDestruction() override;

    private:
        template <typename T>
        T* need(const char* name);
        void enlarge(const char* label, float size, bool bold);   // `size` for a UI font of 12
        UsageGraph* addGraph(const char* place, UsageGraph::Value value, bool timeAxis);
        bool shown() const;   // it and everything it is in
        void refresh();

        ProgramUsageModel* model_;   // null once it is gone
        bool stale_ = false;         // the model changed while this was hidden
        ProcessListController* rows_ = nullptr;   // the list's
        UsageGraph* cpuGraph_ = nullptr;
        UsageGraph* memoryGraph_ = nullptr;
        // In the loaded child.
        newui::Label* program_ = nullptr;
        newui::Label* summary_ = nullptr;
        newui::Label* counts_ = nullptr;
        newui::Label* cores_ = nullptr;
        newui::Label* ofCores_ = nullptr;
        newui::Label* memory_ = nullptr;
        newui::Label* workingSet_ = nullptr;
        newui::ListView* list_ = nullptr;
    };
}
