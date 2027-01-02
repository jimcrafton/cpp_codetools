#include "ProgramUsagePanel.h"

#include "UsageText.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/runloop.h>
#include <newui/uicolormanager.h>

#include <stdexcept>
#include <thread>

namespace codetools
{
    namespace
    {
        constexpr const char* kNothing = "-";
    }

    void ProcessListItem::paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller)
    {
        newui::Item::paint(ctx, rect);
        const auto* list = dynamic_cast<const ProcessListController*>(&controller);
        const newui::Font font = newui::FontManager::uiFont();
        const BLFont* face = font.blFont();
        if (list == nullptr || index >= list->processes().size() || face == nullptr || !face->is_valid())
        {
            return;
        }
        const profile::UsagePoint::Process& process = list->processes()[index];
        const BLFontMetrics& metrics = face->metrics();
        const double y = rect.top() + (rect.size().height - metrics.ascent - metrics.descent) * 0.5 + metrics.ascent;
        const double right = rect.left() + rect.size().width - kEdge;
        const newui::UIColorRole role = isSelected() ? newui::UIColorRole::HighlightText : newui::UIColorRole::ControlText;
        ctx.save();
        ctx.set_fill_style(newui::UIColorManager::colorFor(role).toBLRgba32());
        const auto number = [&](const std::string& text, double end) {
            newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(end - font.measureText(text).width, y)), *face, text);
        };
        number(bytesText(process.privateBytes), right);
        number(coresText(process.cores), right - kMemoryWidth);
        number(std::to_string(process.pid), right - kMemoryWidth - kCoresWidth);
        const double nameWidth = rect.size().width - 2.0 * kEdge - kMemoryWidth - kCoresWidth - kPidWidth;
        ctx.clip_to_rect(BLRect(rect.left() + kEdge, rect.top(), nameWidth > 0.0 ? nameWidth : 0.0, rect.size().height));
        newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(rect.left() + kEdge, y)), *face, process.name);
        ctx.restore();
    }

    newui::ListItem* ProcessListController::createItem(std::size_t)
    {
        if (pool_.empty())
        {
            return new ProcessListItem();
        }
        newui::ListItem* item = pool_.back().release();
        pool_.pop_back();
        return item;
    }

    void ProcessListController::releaseItem(newui::Item* item)
    {
        if (auto* row = dynamic_cast<ProcessListItem*>(item))
        {
            pool_.emplace_back(row);   // the base's pool holds another class
            return;
        }
        newui::ListController::releaseItem(item);
    }

    template <typename T>
    T* ProgramUsagePanel::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("ProgramUsagePanel: programusagepanel.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    ProgramUsagePanel::ProgramUsagePanel(ProgramUsageModel& model) : model_(&model)
    {
        setName("programUsagePanelView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("programusagepanel"));
        if (content == nullptr)
        {
            throw std::runtime_error("ProgramUsagePanel: programusagepanel.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        program_ = need<newui::Label>("usageProgram");
        summary_ = need<newui::Label>("usageSummary");
        counts_ = need<newui::Label>("usageCounts");
        cores_ = need<newui::Label>("usageCores");
        ofCores_ = need<newui::Label>("usageOfCores");
        memory_ = need<newui::Label>("usageMemory");
        workingSet_ = need<newui::Label>("usageWorkingSet");
        list_ = need<newui::ListView>("usageProcesses");
        rows_ = new ProcessListController();
        list_->setController(rows_);
        list_->setModel(new newui::StringListModel());   // adopted
        enlarge("usageProgram", 13.0f, true);
        enlarge("usageCpuTitle", 12.0f, true);
        enlarge("usageMemoryTitle", 12.0f, true);
        enlarge("usageCores", 20.0f, false);
        enlarge("usageMemory", 20.0f, false);
        ofCores_->setText("cores in use, of " + std::to_string(std::thread::hardware_concurrency()));
        cpuGraph_ = addGraph("usageCpuPlace", UsageGraph::Value::Cores, false);
        cpuGraph_->setName("usageCpuGraph");
        memoryGraph_ = addGraph("usageMemoryPlace", UsageGraph::Value::PrivateBytes, true);
        memoryGraph_->setName("usageMemoryGraph");

        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        refresh();
    }

    void ProgramUsagePanel::enlarge(const char* label, float size, bool bold)
    {
        newui::Font font(std::string(), size);   // no name: the UI font, at its scale
        font.setBold(bold);
        need<newui::Label>(label)->style().setFont(font);
    }

    UsageGraph* ProgramUsagePanel::addGraph(const char* place, UsageGraph::Value value, bool timeAxis)
    {
        auto* graph = new UsageGraph(*model_, value, timeAxis);
        graph->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        need<newui::SubView>(place)->addChild(graph);
        connect(graph->onPointer, [this](UsageGraph&, const std::optional<profile::Clock::time_point>& time) {
            cpuGraph_->setCrosshair(time);
            memoryGraph_->setCrosshair(time);
            return newui::SyncReturn::Handled;
        });
        connect(graph->onMarkClicked, [this](UsageGraph&, const ProgramUsageModel::Mark& mark) {
            onMarkClicked(*this, mark);
            return newui::SyncReturn::Handled;
        });
        return graph;
    }

    void ProgramUsagePanel::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    bool ProgramUsagePanel::shown() const
    {
        for (const newui::View* view = this; view != nullptr; view = view->parent())
        {
            if (!view->isVisible())
            {
                return false;
            }
        }
        return rootView() != nullptr;
    }

    void ProgramUsagePanel::paint(BLContext& ctx)
    {
        newui::SubView::paint(ctx);
        if (stale_)
        {
            stale_ = false;   // once: shown again after changes it left out
            newui::RunLoop::current().post(this, [this]() { refresh(); });   // views aren't changed while painting
        }
    }

    void ProgramUsagePanel::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        if (!shown())
        {
            stale_ = true;
            return;
        }
        stale_ = false;
        const std::optional<profile::UsagePoint>& latest = model_->latest();
        program_->setText(model_->state() == ProgramUsageModel::State::None ? "No program" : model_->name());
        summary_->setText(model_->summary());
        counts_->setText(latest && latest->counts ? countsText(*latest->counts) : std::string());
        cores_->setText(latest ? coresText(latest->cores) : kNothing);
        memory_->setText(latest ? bytesText(latest->privateBytes) : kNothing);
        workingSet_->setText("Peak " + (latest ? bytesText(model_->history().peakPrivateBytes()) : std::string(kNothing)) + ", working set " +
                             (latest ? bytesText(latest->workingSet) : std::string(kNothing)));

        std::vector<profile::UsagePoint::Process> processes;
        if (latest && model_->state() == ProgramUsageModel::State::Running)
        {
            processes = latest->processes;
        }
        auto* texts = static_cast<newui::StringListModel*>(list_->model());
        texts->items().clear();
        for (const profile::UsagePoint::Process& process : processes)
        {
            texts->items().push_back(process.name + " " + std::to_string(process.pid) + " " + coresText(process.cores) + " " +
                                     bytesText(process.privateBytes));
        }
        rows_->setProcesses(std::move(processes));
        texts->onChanged(*texts);
        cpuGraph_->redraw();
        memoryGraph_->redraw();
    }
}
