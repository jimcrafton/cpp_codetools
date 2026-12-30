#pragma once

#include <git/status.h>

#include <newui/delegate.h>
#include <newui/groupedlist.h>
#include <newui/subview.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class ListView;
    class TextControl;
    class Toggle;
}

namespace codetools
{
    class GitModel;

    // One row: a list's heading, or a file in it.
    struct ChangeRow
    {
        std::string heading;   // "" for a file
        std::string file;      // as git names it
        std::string oldFile;   // for a rename
        bool staged = false;
        git::FileState state = git::FileState::Modified;
        std::size_t conflicts = 0;   // with markers, in a file in conflict
        std::string text() const;   // as the list's model has it: "M  a.cpp   src"
        bool operator==(const ChangeRow& other) const
        {
            return heading == other.heading && file == other.file && oldFile == other.oldFile && staged == other.staged && state == other.state && conflicts == other.conflicts;
        }
    };

    class ChangeListItem : public newui::ListItem
    {
    public:
        ChangeListItem() = default;
        void paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller) override;
    };

    // The list's rows, for its items to paint. Base: newui::GroupedListController. Owner: the list view.
    class ChangesListController : public newui::GroupedListController
    {
    public:
        void setRows(std::vector<ChangeRow> rows);
        const std::vector<ChangeRow>& rows() const { return rows_; }

        newui::ListItem* createItem(std::size_t index) override;
        void releaseItem(newui::Item* item) override;

    private:
        std::vector<ChangeRow> rows_;
        std::vector<std::unique_ptr<ChangeListItem>> pool_;   // painted with, then handed back
    };

    // What the Changes panel shows (gitpanel.newui): what is staged, what isn't, and the message to commit with. It says what the
    // user asks for; ChangesController does it. Base: newui::SubView. Owner: the dock panel's body (addChild).
    class ChangesPanel : public newui::SubView
    {
    public:
        static constexpr std::size_t kFirstLine = 72;   // characters a commit's first line should fit in

        explicit ChangesPanel(GitModel& model);

        std::string message() const;   // UTF-8, without the blanks around it
        void setMessage(const std::string& message);
        bool amend() const;
        void setAmend(bool amend);
        void takeFocus();   // the keyboard to the message
        // Claude is writing the message.
        void setWriting(bool writing);
        std::optional<ChangeRow> selected() const;

        enum class Action
        {
            Diff,           // the selected file's
            Stage,          // it, or out of the staging area when it is there
            Discard,
            StageAll,
            UnstageAll,
            CommitStaged,
            CommitAll,
            WriteMessage,
            GiveUpMerge,
            AmendChanged,
            Menu            // the right button on a file
        };
        // Posted: outside the views' own events.
        newui::Delegate<ChangesPanel, Action> onAction;

        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        template <typename T>
        T* need(const char* name);
        void ask(Action action);
        void refresh();
        void refreshButtons();
        void refreshMerge();
        void countMessage();

        GitModel* model_;                          // null once it is gone
        ChangesListController* rows_ = nullptr;    // the list's
        // In the loaded child.
        newui::Label* hint_ = nullptr;
        newui::Label* count_ = nullptr;
        newui::Label* summary_ = nullptr;
        newui::TextControl* message_ = nullptr;
        newui::Toggle* amend_ = nullptr;
        newui::Button* write_ = nullptr;
        newui::Label* mergeText_ = nullptr;
        newui::Button* giveUp_ = nullptr;
        newui::Button* commitStaged_ = nullptr;
        newui::Button* commitAll_ = nullptr;
        newui::Button* stage_ = nullptr;
        newui::Button* discard_ = nullptr;
        newui::Button* stageAll_ = nullptr;
        newui::Button* unstageAll_ = nullptr;
        newui::ListView* list_ = nullptr;
        std::size_t selectedRow_ = 0;
        bool writing_ = false;
        std::string mergeMessage_;   // git's for the merge, put in the box when that was empty
    };
}
