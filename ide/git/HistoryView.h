#pragma once

#include "HistoryModel.h"

#include <NativeEditor.h>

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/items.h>
#include <newui/subview.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace newui
{
    class Button;
    class DropDownList;
    class Label;
    class ListView;
    class SegmentedControl;
    class StringListModel;
    class TextField;
}

namespace codetools
{
    // A commit, or a run of them: its part of the graph, its branches and tags, the text and the date.
    class HistoryListItem : public newui::ListItem
    {
    public:
        static constexpr float kLane = 13.0f;
        static constexpr float kEdge = 10.0f;          // the first lane's middle
        static constexpr float kGap = 6.0f;
        static constexpr float kLabelPad = 7.0f;
        static constexpr float kMostLabel = 190.0f;    // wide
        static constexpr float kMostGraph = 0.35f;     // of the row
        static constexpr std::size_t kColors = 8;
        static constexpr float kSelectedLeft = 4.0f;   // from the graph to the highlight

        HistoryListItem() = default;
        void paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller) override;

        static float graphWidth(const HistoryModel& model, float rowWidth);
        // Where each of the commit's labels is, from the row's left edge.
        static std::vector<std::pair<float, float>> labelSpans(const HistoryModel& model, std::size_t row, float rowWidth);

    private:
        void paintGraph(BLContext& ctx, const newui::Rect& bounds, const HistoryModel& model, std::size_t row);
    };

    // Base: newui::ListController. Owner: the list view.
    class HistoryListController : public newui::ListController
    {
    public:
        explicit HistoryListController(const HistoryModel& model) : history_(&model) {}
        const HistoryModel* history() const { return history_; }
        void forget() { history_ = nullptr; }

        newui::ListItem* createItem(std::size_t index) override;
        void releaseItem(newui::Item* item) override;

    private:
        const HistoryModel* history_;
        std::vector<std::unique_ptr<HistoryListItem>> pool_;
    };

    // The History tab (githistory.newui): the graph, and beside it the commit that is selected. It says what the user asks for;
    // HistoryController does it. Base: newui::SubView. Owner: its editor's root view.
    class HistoryView : public newui::SubView
    {
    public:
        HistoryView();
        // Once, before it is shown.
        void bind(HistoryModel& model);

        enum class Action
        {
            ShowChanges,   // of the file that is selected, else the first
            Compare,       // with what is checked out
            Branch,        // from the commit
            Graph,         // the commit among the repository's (a file's history)
            FileHistory,   // of the file that is selected
            CopyId,
            Menu,          // at the point
            FileMenu       // the same, for the file
        };
        // Posted: outside the views' own events. The point is on the screen.
        newui::Delegate<HistoryView, Action, const newui::Point&> onAction;
        newui::Delegate<HistoryView, bool> onFoldChosen;   // by the user

        std::size_t selectedFile() const;
        const HistoryModel* model() const { return model_; }

        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        template <typename T>
        T* need(const char* name);
        void ask(Action action, const newui::Point& at = newui::Point());
        void refresh();
        void refreshDetails();
        void refreshFiles();
        std::optional<std::size_t> rowAt(float y) const;
        void pickBranch(const std::string& name);

        HistoryModel* model_ = nullptr;   // null once it is gone
        bool filling_ = false;            // the views follow the model: not the user
        HistoryListController* rows_ = nullptr;      // the list's
        newui::StringListModel* rowCount_ = nullptr; // the same
        // In the loaded child.
        newui::SegmentedControl* folds_ = nullptr;
        newui::DropDownList* branches_ = nullptr;
        newui::TextField* find_ = nullptr;
        newui::Label* about_ = nullptr;
        newui::ListView* list_ = nullptr;
        newui::Label* subject_ = nullptr;
        newui::Label* facts_ = nullptr;
        newui::Label* author_ = nullptr;
        newui::Label* where_ = nullptr;
        std::vector<newui::Label*> parents_;         // links
        newui::Label* fileCount_ = nullptr;
        newui::ListView* files_ = nullptr;
        std::vector<newui::Button*> buttons_;
        std::vector<std::string> branchNames_;       // the drop-down's, after "All branches"
    };

    // The tab around a HistoryView. A NativeEditor (owned by its DocumentTabs tab); its RootView owns the view. Nothing in it is saved.
    class HistoryEditor : public CodeToolsVsix::NativeEditor
    {
    public:
        explicit HistoryEditor(HWND parent);

        HistoryView* view() const;   // null when it failed to load or the root is going

        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override { return false; }
        bool isNewDocument() const override { return true; }   // no file: not in the session, nor asked about
        bool isUntouchedNewDocument() const override { return true; }
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;
    };
}
