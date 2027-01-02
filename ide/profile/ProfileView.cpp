#include "ProfileView.h"

#include "CallBands.h"
#include "CodeMapCanvas.h"
#include "FlameCanvas.h"
#include "ProfileTimeline.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/segmentedcontrol.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <filesystem>
#include <set>
#include <stdexcept>

namespace codetools
{
    using profile::Profile;

    namespace
    {
        constexpr float kShareWidth = 62.0f;
        constexpr float kSamplesWidth = 72.0f;
        constexpr float kPlaceShare = 0.35f;

        // A call tree's row, faint when it has few samples.
        class CallItem : public newui::TreeItem
        {
        public:
            void paint(BLContext& ctx, const newui::Rect& rect, const std::vector<std::size_t>& path, newui::TreeController& controller) override
            {
                const auto* model = dynamic_cast<const ProfileTreeModel*>(controller.model());
                setEnabled(isEnabled() && (isSelected() || model == nullptr || model->samplesAt(path) >= ProfileView::kFewSamples));
                newui::TreeItem::paint(ctx, rect, path, controller);
            }
        };

        // Base: newui::TreeController. Owner: the tree view.
        class CallTreeController : public newui::TreeController
        {
        public:
            newui::TreeItem* createItem(const std::vector<std::size_t>&) override { return new CallItem(); }
            void releaseItem(newui::Item* item) override { const std::unique_ptr<newui::Item> done(item); }   // the base's pool holds another class
        };
    }

    void ProfileRowsModel::setRows(std::vector<ProfileRow> rows)
    {
        rows_ = std::move(rows);
        onChanged(*this);
    }

    std::any ProfileRowsModel::value(const std::any& key)
    {
        const auto* index = std::any_cast<std::size_t>(&key);
        if (index == nullptr || *index >= rows_.size())
        {
            return std::any();
        }
        const ProfileRow& row = rows_[*index];
        std::string text;
        for (const std::string& number : row.numbers)
        {
            text += number + "\t";
        }
        return text + row.name + (row.place.empty() ? "" : "\t" + row.place);
    }

    void ProfileListItem::paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller)
    {
        newui::Item::paint(ctx, rect);
        const auto* list = dynamic_cast<const ProfileListController*>(&controller);
        const auto* model = dynamic_cast<const ProfileRowsModel*>(controller.model());
        const newui::Font font = newui::FontManager::uiFont();
        const BLFont* face = font.blFont();
        if (list == nullptr || model == nullptr || index >= model->rows().size() || face == nullptr || !face->is_valid())
        {
            return;
        }
        const ProfileRow& row = model->rows()[index];
        const BLFontMetrics& metrics = face->metrics();
        const double y = rect.top() + (rect.size().height - metrics.ascent - metrics.descent) * 0.5 + metrics.ascent;
        const auto color = [&](newui::UIColorRole role) {
            return newui::UIColorManager::colorFor(isSelected() ? newui::UIColorRole::HighlightText : role).toBLRgba32();
        };
        const newui::UIColorRole textRole = row.faint ? newui::UIColorRole::DisabledText : newui::UIColorRole::ControlText;
        // Text in its column only.
        const auto cell = [&](const std::string& text, double left, double width, bool atRight) {
            if (width <= 0.0)
            {
                return;
            }
            ctx.save();
            ctx.clip_to_rect(BLRect(left, rect.top(), width, rect.size().height));
            const double x = atRight ? left + width - font.measureText(text).width : left;
            newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(x, y)), *face, text);
            ctx.restore();
        };
        ctx.save();
        ctx.set_fill_style(color(textRole));
        double left = rect.left();
        for (std::size_t i = 0; i < row.numbers.size() && i < list->numberWidths().size(); ++i)
        {
            cell(row.numbers[i], left, list->numberWidths()[i] - kEdge, true);
            left += list->numberWidths()[i];
        }
        const double end = rect.left() + rect.size().width;
        const double place = (end - left) * list->placeShare();
        const double name = left + kEdge + (row.inner || row.arrow != ProfileRow::Arrow::None ? kArrow : 0.0f);
        if (row.arrow != ProfileRow::Arrow::None)
        {
            constexpr double kHalf = 3.5;
            const double x = left + kEdge + kHalf;
            const double middle = rect.top() + rect.size().height * 0.5;
            if (row.arrow == ProfileRow::Arrow::Open)
            {
                ctx.fill_triangle(x - kHalf, middle - kHalf * 0.5, x + kHalf, middle - kHalf * 0.5, x, middle + kHalf * 0.7);
            }
            else
            {
                ctx.fill_triangle(x - kHalf * 0.5, middle - kHalf, x + kHalf * 0.7, middle, x - kHalf * 0.5, middle + kHalf);
            }
        }
        cell(row.name, name, end - place - kEdge - name, false);
        ctx.set_fill_style(color(row.faint ? newui::UIColorRole::DisabledText : newui::UIColorRole::MutedText));
        cell(row.place, end - place + kEdge, place - 2.0 * kEdge, false);
        ctx.restore();
    }

    float ProfileListController::nameLeft() const
    {
        float left = 0.0f;
        for (const float width : numberWidths_)
        {
            left += width;
        }
        return left;
    }

    newui::ListItem* ProfileListController::createItem(std::size_t)
    {
        if (pool_.empty())
        {
            return new ProfileListItem();
        }
        newui::ListItem* item = pool_.back().release();
        pool_.pop_back();
        return item;
    }

    void ProfileListController::releaseItem(newui::Item* item)
    {
        if (auto* row = dynamic_cast<ProfileListItem*>(item))
        {
            pool_.emplace_back(row);   // the base's pool holds another class
            return;
        }
        newui::ListController::releaseItem(item);
    }

    template <typename T>
    T* ProfileView::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("ProfileView: profileview.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    ProfileView::List ProfileView::makeList(const char* name, std::vector<float> numberWidths, float placeShare)
    {
        List list;
        list.view = need<newui::ListView>(name);
        list.controller = new ProfileListController(std::move(numberWidths), placeShare);
        list.rows = new ProfileRowsModel();
        list.view->setController(list.controller);   // both adopted
        list.view->setModel(list.rows);
        return list;
    }

    ProfileView::ProfileView() : model_(createOwned<ProfileModel>())
    {
        setName("profileView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("profileview"));
        if (content == nullptr)
        {
            throw std::runtime_error("ProfileView: profileview.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        summary_ = need<newui::Label>("profileSummary");
        note_ = need<newui::Label>("profileNote");
        message_ = need<newui::Label>("profileMessage");
        hide_ = need<newui::Button>("profileHideSystem");
        open_ = need<newui::Button>("profileOpenSource");
        picked_ = need<newui::Label>("profilePicked");
        numbers_ = need<newui::Label>("profilePickedNumbers");
        place_ = need<newui::Label>("profilePickedPlace");
        tree_ = need<newui::TreeView>("profileTree");
        functions_ = makeList("profileFunctions", { kShareWidth, kShareWidth, kSamplesWidth }, kPlaceShare);
        callers_ = makeList("profileCallers", { kShareWidth, kSamplesWidth }, 0.0f);
        callees_ = makeList("profileCallees", { kShareWidth, kSamplesWidth }, 0.0f);
        loops_ = makeList("profileLoops", { kShareWidth }, kPlaceShare);
        treeModel_ = new ProfileTreeModel(*model_);
        tree_->setController(new CallTreeController());   // both adopted
        tree_->setModel(treeModel_);

        timeRange_ = need<newui::Label>("profileTimeRange");
        allTime_ = need<newui::Button>("profileAllTime");
        addPictures();

        connect(model_->onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(hide_->onCheckedChanged, [this](newui::Button& button) {
            if (!filling_)
            {
                model_->setHideSystem(button.isChecked());
            }
            return newui::SyncReturn::Handled;
        });
        auto* search = need<newui::TextField>("profileSearch");
        connect(search->model().onChanged, [this, search](newui::Model&) {
            model_->setSearch(newui::utf16ToUtf8(search->text()));
            return newui::SyncReturn::Ignored;
        });
        headings_ = { { { need<newui::ToolbarButton>("profileByOwn"), "Own" },
                        { need<newui::ToolbarButton>("profileByTotal"), "Total" },
                        { need<newui::ToolbarButton>("profileByName"), "Function" },
                        { need<newui::ToolbarButton>("profileByPlace"), "Source" } } };
        for (std::size_t i = 0; i < headings_.size(); ++i)
        {
            connect(headings_[i].first->onClick, [this, i](newui::Control&) {
                model_->sortBy(static_cast<ProfileModel::Sort>(i));
                return newui::SyncReturn::Handled;
            });
        }
        connect(open_->onClick, [this](newui::Control&) {
            if (model_->picked())
            {
                openSource(*model_->picked());
            }
            return newui::SyncReturn::Handled;
        });

        connect(functions_.view->onSelectionChanged, [this](newui::ListView& list) {
            const std::optional<std::size_t> at = list.selectedIndex();
            if (!filling_ && at && *at < functions_.rows->rows().size())
            {
                const ProfileRow& row = functions_.rows->rows()[*at];
                model_->pick(row.function, row.arrow != ProfileRow::Arrow::None);
            }
            return newui::SyncReturn::Handled;
        });
        const auto openSelected = [this]() {
            const std::optional<std::size_t> at = functions_.view->selectedIndex();
            if (at && *at < functions_.rows->rows().size())
            {
                openSource(functions_.rows->rows()[*at].function);
            }
        };
        connect(functions_.view->onMouseDblClick, [this, openSelected](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(functions_, at);
            const bool onArrow = row && functions_.rows->rows()[*row].arrow != ProfileRow::Arrow::None &&
                                 at.x < functions_.controller->nameLeft() + ProfileListItem::kEdge + ProfileListItem::kArrow && at.x >= functions_.controller->nameLeft();
            if (!onArrow)
            {
                openSelected();
            }
            return newui::SyncReturn::Ignored;
        });
        connect(functions_.view->onKeyDown, [this, openSelected](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            const std::optional<std::size_t> row = functions_.view->selectedIndex();
            if (row && (key == newui::vkLeftArrow || key == newui::vkRightArrow))
            {
                openTemplate(*row, key == newui::vkRightArrow);
                return newui::SyncReturn::Handled;
            }
            if (key != newui::vkReturn)
            {
                return newui::SyncReturn::Ignored;
            }
            openSelected();
            return newui::SyncReturn::Handled;
        });
        connect(functions_.view->onMouseUp, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(functions_, at);
            const float left = functions_.controller->nameLeft();
            if (row && at.x >= left && at.x < left + ProfileListItem::kEdge + ProfileListItem::kArrow)
            {
                openTemplate(*row, functions_.rows->rows()[*row].arrow == ProfileRow::Arrow::Closed);
            }
            return newui::SyncReturn::Ignored;
        });
        connect(picked_->onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            tip_->over(*picked_, at, picked_->text());   // the label shows only its start when it is long
            return newui::SyncReturn::Ignored;
        });
        connect(picked_->onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
        hookTips(functions_);
        hookTips(callers_);
        hookTips(callees_);
        hookRelations(callers_);
        hookRelations(callees_);
        hookClicks(loops_, [this](std::size_t row) {
            const ProfilePlace place = model_->picked() ? model_->placeOf(*model_->picked()) : ProfilePlace();
            if (place.known() && row < model_->loops().size())
            {
                onOpenLine(*this, model_->shown()->files[place.file], model_->loops()[row].line);
            }
        });
        connect(loops_.view->onMouseMove, [this](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(loops_, at);
            const std::vector<HotLoop>& loops = model_->loops();
            tip_->over(*loops_.view, at, !row || *row >= loops.size() ? std::string()
                : loops[*row].text + "\n" + model_->shareText(loops[*row].samples) + " (" + std::to_string(loops[*row].samples) + " samples), with what it calls");
            return newui::SyncReturn::Ignored;
        });
        connect(loops_.view->onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
        connect(loops_.view->onScrollOffsetChanged, [this](newui::View&, const newui::Point& offset) {
            loops_.scrolled = offset.y;
            return newui::SyncReturn::Ignored;
        });

        const auto treeFunction = [this]() -> std::optional<std::uint32_t> {
            const std::optional<std::vector<std::size_t>> path = tree_->selectedPath();
            const std::uint32_t node = path ? treeModel_->nodeAt(*path) : Profile::kNone;
            return node == Profile::kNone ? std::nullopt : std::optional<std::uint32_t>(model_->numbers()->tree->nodes()[node].function);
        };
        connect(tree_->onSelectionChanged, [this, treeFunction](newui::TreeView&) {
            const std::optional<std::uint32_t> function = treeFunction();
            if (!filling_ && function)
            {
                model_->pick(*function);
            }
            return newui::SyncReturn::Handled;
        });
        connect(tree_->onMouseDblClick, [this, treeFunction](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            if (const std::optional<std::uint32_t> function = treeFunction())
            {
                openSource(*function);
            }
            return newui::SyncReturn::Ignored;
        });
        connect(tree_->onKeyDown, [this, treeFunction](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            const std::optional<std::uint32_t> function = treeFunction();
            if (key != newui::vkReturn || !function)
            {
                return newui::SyncReturn::Ignored;
            }
            openSource(*function);
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void ProfileView::addPictures()
    {
        timeline_ = new ProfileTimeline(*model_);
        need<newui::ScrollView>("profileTimelineScroll")->addChild(timeline_);
        auto* flame = new FlameCanvas(*model_);
        need<newui::ScrollView>("profileFlameScroll")->addChild(flame);
        auto* legend = new ProfileLegend(*model_);
        legend->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        auto* legendPlace = need<newui::SubView>("profileLegendPlace");
        legendPlace->addChild(legend);
        auto* bands = new CallBands(*model_);
        bands->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        need<newui::SubView>("profileBandsPlace")->addChild(bands);

        connect(allTime_->onClick, [this](newui::Control&) {
            model_->selectAllTime();
            return newui::SyncReturn::Handled;
        });
        connect(timeline_->onEscape, [this](ProfileTimeline&) {
            model_->selectAllTime();
            return newui::SyncReturn::Handled;
        });
        connect(flame->onEscape, [this](FlameCanvas&) {
            model_->selectAllTime();
            return newui::SyncReturn::Handled;
        });
        connect(bands->onEscape, [this](CallBands&) {
            model_->selectAllTime();
            return newui::SyncReturn::Handled;
        });
        for (newui::SubView* list : { static_cast<newui::SubView*>(functions_.view), static_cast<newui::SubView*>(tree_), static_cast<newui::SubView*>(loops_.view),
                                      static_cast<newui::SubView*>(callers_.view), static_cast<newui::SubView*>(callees_.view) })
        {
            connect(list->onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
                if (key != newui::vkEscape)
                {
                    return newui::SyncReturn::Ignored;
                }
                model_->selectAllTime();
                return newui::SyncReturn::Handled;
            });
        }
        connect(flame->onOpenSource, [this](FlameCanvas&, std::uint32_t function) {
            openSource(function);
            return newui::SyncReturn::Handled;
        });
        auto* map = new CodeMapCanvas(*model_);
        map->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        need<newui::SubView>("profileMapPlace")->addChild(map);
        auto* mapLegend = new CodeMapLegend(*model_);
        mapLegend->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        legendPlace->addChild(mapLegend);
        connect(map->onEscape, [this](CodeMapCanvas&) {
            model_->selectAllTime();
            return newui::SyncReturn::Handled;
        });
        connect(map->onOpenFile, [this](CodeMapCanvas&, const MapFile& file) {
            openFile(file);
            return newui::SyncReturn::Handled;
        });
        auto* size = need<newui::SegmentedControl>("profileMapSize");
        connect(size->onSelectionChanged, [map](newui::SegmentedControl& control) {
            map->setSize(control.selectedIndex() == 1 ? MapSize::Samples : MapSize::Lines);
            return newui::SyncReturn::Handled;
        });
        connect(need<newui::Button>("profileAllFiles")->onClick, [this](newui::Control&) {
            model_->setFile(std::nullopt);
            return newui::SyncReturn::Handled;
        });
        connect(need<newui::SegmentedControl>("profileCallsAs")->onSelectionChanged, [this](newui::SegmentedControl& control) {
            model_->setMapShown(control.selectedIndex() == 2);
            return newui::SyncReturn::Ignored;
        });
        hookChoice("profileCallsAs", { { need<newui::SubView>("profileTreeScroll"), {} },
                                       { need<newui::SubView>("profileFlameScroll"), { legend } },
                                       { need<newui::SubView>("profileMapPlace"), { mapLegend, size } } });
        hookChoice("profileCallersAs", { { need<newui::SubView>("profileBandsPlace"), {} }, { need<newui::SubView>("profileLists"), {} } });
    }

    void ProfileView::hookChoice(const char* control, std::vector<Choice> choices)
    {
        auto* chosen = need<newui::SegmentedControl>(control);
        const auto show = [chosen, choices = std::move(choices)]() {
            std::set<newui::SubView*> around;
            const auto set = [&around](newui::SubView* view, bool visible) {
                view->setVisible(visible);
                if (auto* parent = dynamic_cast<newui::SubView*>(view->parent()))
                {
                    around.insert(parent);
                }
            };
            for (std::size_t i = 0; i < choices.size(); ++i)
            {
                set(choices[i].view, chosen->selectedIndex() == i);
                for (newui::SubView* with : choices[i].with)
                {
                    set(with, chosen->selectedIndex() == i);
                }
            }
            for (newui::SubView* parent : around)
            {
                parent->updateLayout();
            }
        };
        connect(chosen->onSelectionChanged, [show](newui::SegmentedControl&) {
            show();
            return newui::SyncReturn::Handled;
        });
        show();
    }

    void ProfileView::hookTips(List& list)
    {
        connect(list.view->onScrollOffsetChanged, [this, &list](newui::View&, const newui::Point& offset) {
            if (list.scrolled != offset.y)
            {
                list.scrolled = offset.y;
                tip_->hide();
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list.view->onMouseMove, [this, &list](newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t) {
            const std::optional<std::size_t> row = rowAt(list, at);
            std::string text;
            if (row)
            {
                const std::uint32_t function = list.rows->rows()[*row].function;
                const std::string place = model_->placeText(function);
                const bool all = list.rows->rows()[*row].arrow != ProfileRow::Arrow::None;
                text = (all ? list.rows->rows()[*row].name + ", most of it in\n" : "") + model_->nameOf(function) + "\n" + model_->moduleOf(function) + (place.empty() ? "" : ", " + place);
            }
            tip_->over(*list.view, at, text);
            return newui::SyncReturn::Ignored;
        });
        connect(list.view->onMouseDown, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
        connect(list.view->onMouseLeft, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip_->hide();
            return newui::SyncReturn::Ignored;
        });
    }

    std::optional<std::size_t> ProfileView::rowAt(const List& list, const newui::Point& at) const
    {
        const float y = at.y + list.scrolled;
        const std::size_t row = y < 0.0f ? list.rows->rows().size() : static_cast<std::size_t>(y / list.controller->resolvedItemHeight());
        return row < list.rows->rows().size() ? std::optional<std::size_t>(row) : std::nullopt;
    }

    void ProfileView::openTemplate(std::size_t row, bool open)
    {
        if (row < functions_.rows->rows().size() && functions_.rows->rows()[row].arrow != ProfileRow::Arrow::None)
        {
            // The rows change: not inside their event.
            newui::RunLoop::current().post(this, [this, group = functions_.rows->rows()[row].group, open]() { model_->setOpen(group, open); });
        }
    }

    void ProfileView::hookRelations(List& list)
    {
        hookClicks(list, [this, &list](std::size_t row) { model_->pick(list.rows->rows()[row].function); });
    }

    void ProfileView::hookClicks(List& list, std::function<void(std::size_t)> go)
    {
        const auto later = [this, &list, go = std::move(go)]() {
            if (list.view->selectedIndex())
            {
                // Its own rows change, or the tab: not inside its event.
                newui::RunLoop::current().post(this, [&list, go, row = *list.view->selectedIndex()]() {
                    if (row < list.rows->rows().size())
                    {
                        go(row);
                    }
                });
            }
        };
        connect(list.view->onMouseDblClick, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            doubleClicked_ = true;   // the first click went there already
            return newui::SyncReturn::Ignored;
        });
        connect(list.view->onMouseUp, [this, later](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            if (!doubleClicked_)
            {
                later();   // the press selected the row
            }
            doubleClicked_ = false;
            return newui::SyncReturn::Ignored;
        });
        connect(list.view->onKeyDown, [later](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            if (key != newui::vkReturn)
            {
                return newui::SyncReturn::Ignored;
            }
            later();
            return newui::SyncReturn::Handled;
        });
    }

    void ProfileView::beforeDestruction()
    {
        tip_->hide();
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void ProfileView::openSource(std::uint32_t function)
    {
        tip_->hide();
        const ProfilePlace place = model_->placeOf(function);
        if (place.known())
        {
            // The new tab hides this one: not inside its event.
            newui::RunLoop::current().post(this, [this, file = model_->shown()->files[place.file], line = place.line]() { onOpenSource(*this, file, line); });
        }
    }

    void ProfileView::openFile(const MapFile& file)
    {
        tip_->hide();
        const std::uint32_t line = model_->hottestLineOf(file.file);
        // The new tab hides this one: not inside its event.
        newui::RunLoop::current().post(this, [this, file, line]() {
            if (line != 0)
            {
                onOpenSource(*this, model_->shown()->files[file.file], line);
            }
            else
            {
                onOpenLine(*this, { file.path, {} }, 1);
            }
        });
    }

    void ProfileView::showFile()
    {
        auto* box = need<newui::SubView>("profileFileBox");
        if (model_->file())
        {
            const std::string name = std::filesystem::u8path(model_->file()->path).filename().u8string();
            need<newui::Label>("profileOnlyFile")->setText((model_->rows().empty() ? "No functions found in " : "Only functions of ") + name);
        }
        if (box->isVisible() != model_->file().has_value())
        {
            box->setVisible(model_->file().has_value());
            need<newui::SubView>("profileHot")->updateLayout();
        }
    }

    void ProfileView::refresh()
    {
        filling_ = true;
        showState();
        if (model_->numbers())
        {
            const bool other = shownNumbers_ != model_->numbersId();
            shownNumbers_ = model_->numbersId();
            if (other || shownRows_ != model_->rowsId())
            {
                showFunctions();
                showFile();
            }
            if (other)
            {
                showTree();
            }
            showDetails();
        }
        filling_ = false;
    }

    void ProfileView::showState()
    {
        const bool ready = model_->state() == ProfileModel::State::Ready;
        need<newui::SubView>("profileHeader")->setVisible(ready);
        need<newui::SubView>("profileBody")->setVisible(ready);
        showTimeline();
        message_->setVisible(!ready);
        message_->setText(model_->state() == ProfileModel::State::Failed ? "This profile can't be opened: " + model_->error() : "Reading the profile...");
        summary_->setText(model_->summary());
        const std::string note = model_->note();
        note_->setText(note.empty() ? "" : "Note: " + note);
        note_->setVisible(ready && !note.empty());
        hide_->setChecked(model_->hideSystem());
        for (std::size_t i = 0; i < headings_.size(); ++i)
        {
            const bool sorted = static_cast<std::size_t>(model_->sort()) == i;
            headings_[i].first->setText(headings_[i].second + std::string(!sorted ? "" : model_->descending() ? " \xE2\x86\x93" : " \xE2\x86\x91"));
        }
        need<newui::SubView>("profileContent")->updateLayout();
    }

    void ProfileView::showTimeline()
    {
        constexpr float kHeader = 26.0f;
        auto* box = need<newui::SubView>("profileTimelineBox");
        box->setVisible(model_->state() == ProfileModel::State::Ready && !model_->lanes().empty());
        box->setDesiredSize(newui::Size(0.0f, kHeader + timeline_->wantedHeight()));
        const std::string range = timeline_->rangeText();
        timeRange_->setText(range.empty() ? "Threads, busiest first. Drag to look at a part of the time." : "Only " + range);
        allTime_->setVisible(model_->timeSelected());
        need<newui::SubView>("profileTimelineHeader")->updateLayout();
    }

    void ProfileView::showFunctions()
    {
        shownRows_ = model_->rowsId();
        std::vector<ProfileRow> rows;
        rows.reserve(model_->rows().size());
        for (const ProfileFunctionRow& row : model_->rows())
        {
            const std::string place = model_->placeText(row.function);
            ProfileRow made{ row.function, { model_->shareText(row.own), model_->shareText(row.total), std::to_string(row.own) }, model_->nameOf(row.function),
                             place.empty() ? model_->moduleOf(row.function) : place, row.total < kFewSamples };
            made.group = row.group;
            made.inner = row.group != Profile::kNone && row.instances == 0;
            if (row.instances != 0)
            {
                made.name = model_->templateName(row.group) + " (" + std::to_string(row.instances) + " instances)";
                made.arrow = row.open ? ProfileRow::Arrow::Open : ProfileRow::Arrow::Closed;
            }
            rows.push_back(std::move(made));
        }
        functions_.view->clearSelection();
        functions_.rows->setRows(std::move(rows));
    }

    void ProfileView::showTree()
    {
        tree_->clearSelection();
        std::set<std::vector<std::size_t>> open;
        for (std::vector<std::size_t> path = treeModel_->hottestPath(); !path.empty(); path.pop_back())
        {
            open.insert(path);
        }
        tree_->controller().setExpandedPaths(std::move(open));
        treeModel_->refresh();
    }

    std::vector<ProfileRow> ProfileView::rowsOf(const std::vector<profile::Relation>& relations) const
    {
        std::vector<ProfileRow> rows;
        for (const profile::Relation& relation : relations)
        {
            rows.push_back({ relation.function, { model_->shareText(relation.samples), std::to_string(relation.samples) }, model_->nameOf(relation.function), {},
                             relation.samples < kFewSamples });
        }
        return rows;
    }

    void ProfileView::showDetails()
    {
        const std::optional<std::uint32_t> picked = model_->picked();
        std::optional<std::size_t> selected;
        // Of a template's row and an instance's the one that was picked; the template's when the instance isn't shown.
        std::optional<std::size_t> around;
        for (std::size_t i = 0; picked && i < functions_.rows->rows().size() && !selected; ++i)
        {
            const ProfileRow& row = functions_.rows->rows()[i];
            const bool all = row.arrow != ProfileRow::Arrow::None;
            if (row.function == *picked && all == model_->pickedAll())
            {
                selected = i;
            }
            else if (all && model_->sameTemplate(*picked, row.function))
            {
                around = i;
            }
            else if (row.function == *picked)
            {
                around = i;
            }
        }
        selected = selected ? selected : around;
        const bool all = selected && functions_.rows->rows()[*selected].arrow != ProfileRow::Arrow::None;
        if (functions_.view->selectedIndex() != selected)
        {
            functions_.view->setSelectedIndex(selected);
        }
        callers_.view->clearSelection();
        callees_.view->clearSelection();
        callers_.rows->setRows(rowsOf(model_->callers()));
        callees_.rows->setRows(rowsOf(model_->callees()));
        const profile::FunctionRow* row = picked ? model_->rowOf(*picked) : nullptr;
        const std::string twins = picked ? model_->twinsText(*picked) : std::string();
        picked_->setText(row == nullptr ? "No samples here" : model_->nameOf(*picked) + (twins.empty() ? "" : " (" + twins + ")") +
                                                         (!all ? "" : (functions_.rows->rows()[*selected].function == *picked ? "\nThe hottest of " : "\nOne of ") +
                                                                           functions_.rows->rows()[*selected].name));
        numbers_->setText(row == nullptr ? "" : "Own " + model_->shareText(row->own) + " (" + std::to_string(row->own) + " samples), total " +
                                                    model_->shareText(row->total) + " (" + std::to_string(row->total) + ")");
        const std::string place = picked ? model_->placeText(*picked) : std::string();
        place_->setText(row == nullptr ? "" : model_->moduleOf(*picked) + (place.empty() ? "" : ", " + place));
        open_->setEnabled(row != nullptr && !place.empty());
        showLoops();
    }

    void ProfileView::showLoops()
    {
        constexpr std::size_t kMostRows = 4;   // the others scroll
        constexpr float kTitle = 22.0f;
        std::vector<ProfileRow> rows;
        for (const HotLoop& loop : model_->loops())
        {
            rows.push_back({ 0, { model_->shareText(loop.samples) }, loop.text,
                             loop.endLine == loop.line ? "line " + std::to_string(loop.line) : "lines " + std::to_string(loop.line) + "-" + std::to_string(loop.endLine),
                             loop.samples < kFewSamples });
        }
        auto* box = need<newui::SubView>("profileLoopsBox");
        const std::size_t shown = rows.size() < kMostRows ? rows.size() : kMostRows;
        loops_.view->clearSelection();
        loops_.rows->setRows(std::move(rows));
        box->setVisible(shown != 0);
        box->setDesiredSize(newui::Size(0.0f, kTitle + loops_.controller->resolvedItemHeight() * static_cast<float>(shown) + 2.0f));
        need<newui::SubView>("profileDetails")->updateLayout();
    }

    void ProfileView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        for (const auto& [list, kind] : { std::pair<const List*, const char*>{ &functions_, "function" }, { &callers_, "caller" }, { &callees_, "callee" }, { &loops_, "loop" } })
        {
            const newui::Point origin = rootToLocal(list->view->localToRoot(newui::Point(0.0f, 0.0f)));
            const float height = list->controller->resolvedItemHeight();
            const float width = list->view->bounds().size().width;
            const std::optional<std::size_t> selected = list->view->selectedIndex();
            for (std::size_t i = 0; i < list->rows->rows().size(); ++i)
            {
                const ProfileRow& row = list->rows->rows()[i];
                newui::AutomationItem item;
                item.kind = kind;
                item.text = row.name;
                for (const std::string& number : row.numbers)
                {
                    item.detail += number + " ";
                }
                item.detail += row.place;
                item.muted = row.faint;
                item.selected = selected == i;
                item.folded = row.arrow == ProfileRow::Arrow::Closed;
                item.bounds = newui::Rect(origin.x, origin.y + height * static_cast<float>(i) - list->scrolled, width, height);
                out.push_back(std::move(item));
            }
        }
    }

    ProfileEditor::ProfileEditor(HWND parent)
    {
        constexpr float kInitialSize = 1000.0f;   // its splitters shrink their panes for good to fit a smaller one
        auto root = std::make_unique<newui::RootView>(parent, CodeToolsVsix::NativeEditManager::moduleHandle(),
                                                      newui::Rect(0.0f, 0.0f, kInitialSize, kInitialSize), "profileRoot");
        root->setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* view = new ProfileView();
        view->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        root->addChild(view);
        if (!root->initialize())
        {
            return;   // no RootView: windowHandle() reports the failure
        }
        setRootView(std::move(root));
    }

    ProfileView* ProfileEditor::view() const
    {
        newui::RootView* root = getRootView();
        return root != nullptr ? dynamic_cast<ProfileView*>(root->findView("profileView")) : nullptr;
    }

    bool ProfileEditor::load(const wchar_t* filePath, std::size_t filePathLength)
    {
        ProfileView* shown = view();
        if (shown == nullptr)
        {
            return false;
        }
        path_.assign(filePath, filePathLength);
        shown->model().load(path_);
        return true;
    }

    bool ProfileEditor::save(const wchar_t*, std::size_t)
    {
        return true;   // nothing in it changes
    }

    bool ProfileEditor::execCommand(EditorCommand, std::uint32_t, const EditorCommandArgs*)
    {
        return false;
    }
}
