#pragma once

#include "MergeResultModel.h"

#include <NativeEditor.h>

#include <git/merge.h>

#include <lex/highlight.h>

#include <newui/delegate.h>
#include <newui/subview.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class ScrollView;
    class SegmentedControl;
    class TextFoldingControl;
}

namespace CodeToolsVsix
{
    class HighlightController;
}

namespace codetools
{
    // A merge as read, on a thread.
    struct MergeData
    {
        struct Colored
        {
            std::size_t line = 0;   // 0-based, in the file
            std::size_t column = 0;
            std::size_t length = 0;
            lex::StyleId style = lex::StyleId::Default;
        };
        git::Merge merge;
        std::array<std::vector<Colored>, 3> colors;   // by git::MergeSide
        std::wstring current;                         // the file's text it was read from
        std::wstring mineLabel;                       // for the marker lines
        std::wstring theirsLabel;
        std::string note;                             // why there is none

        void read(const std::string& mine, const std::string& base, const std::string& theirs, const lex::Language* language);
    };

    // What the two sides are called.
    struct MergeNames
    {
        std::string mine;        // "Mine: main  Its last commit"
        std::string theirs;
        std::string shortMine;   // "Mine"
        std::string shortTheirs;
        bool operator==(const MergeNames& other) const
        {
            return mine == other.mine && theirs == other.theirs && shortMine == other.shortMine && shortTheirs == other.shortTheirs;
        }
    };

    // A file's merge: mine and theirs to take from, the result to edit, and if wanted the text before both changes
    // (mergeeditor.newui). MergeController fills it and does what it asks for. Base: newui::SubView. Owner: its editor's root view.
    class MergeView : public newui::SubView
    {
    public:
        MergeView();

        void setFile(const std::string& relative, const std::string& appearanceLanguage);
        const std::string& relative() const { return relative_; }   // as git names it
        void setNames(MergeNames names);
        void setData(std::shared_ptr<const MergeData> data);
        const std::shared_ptr<const MergeData>& data() const { return data_; }

        MergeResultModel& result() const { return *model_; }
        std::wstring savedText() const;
        bool isChanged() const;
        // The file has savedText() now: `current` is all of it, as it was written.
        void saved(std::wstring current);
        // The file's text, as last read or written.
        const std::wstring& current() const { return current_; }

        // For a file that isn't git's: what the button says that saves and settles it, and whether Claude can be asked.
        void setPurpose(const std::string& button, bool ask);

        // What there is to say instead of how far it is, and the button to go on with; until something changes. Empty: none.
        void setNext(const std::string& text, const std::string& button);
        bool hasNext() const { return !next_.empty(); }
        // Claude is at this part; kNoPart: at none.
        static constexpr std::size_t kNoPart = static_cast<std::size_t>(-1);
        void setWaiting(std::size_t part);

        void step(int direction);
        std::size_t conflictCount() const { return conflicts_.size(); }
        bool undo();
        bool redo();
        newui::TextFoldingControl& resultText() const;

        newui::Delegate<MergeView, bool&> onSave;           // a query: whether it was
        newui::Delegate<MergeView> onStage;                 // save it and stage it; or what setNext() has
        newui::Delegate<MergeView, std::size_t> onAsk;      // Claude, about this part
        newui::Delegate<MergeView, const std::string&> onSay;
        newui::Delegate<MergeView, bool> onLayoutChosen;    // the result in the middle, by the user
        newui::Delegate<MergeView> onStateChanged;          // changed or not, undo and redo

        // The conflicts: kind "open" or "settled", text what its head says, detail its lines in the result.
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        enum PaneIndex : std::size_t
        {
            kMine,
            kBefore,
            kTheirs,
            kResult,
            kPanes
        };
        struct Pane
        {
            newui::SubView* side = nullptr;
            newui::ScrollView* scroll = nullptr;
            newui::TextFoldingControl* text = nullptr;
            git::MergePane content;   // not the result's
        };
        enum class HeadAction
        {
            Swap,
            StartOver,
            LeaveEmpty,
            Ask
        };
        static constexpr float kAnchor = 60.0f;       // from the top: the line there stays beside its other versions
        static constexpr float kPaneGap = 3.0f;
        static constexpr float kWordMargin = 30.0f;   // right of a changed word that is scrolled to
        static constexpr float kBeforeWord = 60.0f;   // of the text before it

        template <typename T>
        T* need(const std::string& name);
        void hookPane(PaneIndex index, const char* name);
        void applyLook();
        void arrange();
        void fillSides();
        void colorSide(PaneIndex index);
        void showSides();    // what is taken
        void showResult();
        void showCurrent();  // the conflict at the caret, and how far it is
        void changed();
        void act(std::size_t part, HeadAction action);
        std::vector<std::pair<std::string, HeadAction>> headActions(std::size_t part) const;
        std::string headText(std::size_t part) const;
        bool twice(std::size_t part) const;   // it has similar lines of both sides
        git::MergeSide sideOf(PaneIndex index) const;
        std::size_t currentConflict() const;   // in conflicts_
        void goTo(std::size_t conflict);
        void goToPart(std::size_t part);
        void showWords(std::size_t part);
        void setScroll(Pane& pane, float top);
        void follow(PaneIndex from);
        float topOf(const Pane& pane, std::size_t part) const;
        void later(std::function<void()> work);

        std::string relative_;
        std::string language_;
        MergeNames names_;
        std::shared_ptr<const MergeData> data_;
        std::wstring current_;
        std::vector<std::size_t> conflicts_;   // the parts that are
        std::string next_;
        std::string nextButton_;
        std::string stageText_ = "Save and Stage";
        bool offersClaude_ = true;
        std::size_t waiting_ = kNoPart;
        std::size_t shownCurrent_ = kNoPart;
        std::size_t shownLines_ = 0;           // of the result, when its marks were set
        std::vector<std::size_t> shownHeads_;
        std::vector<MergeResultModel::Place> shown_;   // what the marks say
        bool marksWanted_ = true;
        bool following_ = false;
        bool filling_ = false;
        bool lookPending_ = false;
        bool settingLayout_ = false;
        MergeResultModel* model_ = nullptr;    // the result control's
        std::unique_ptr<CodeToolsVsix::HighlightController> highlight_;
        // In the loaded child.
        newui::Label* text_ = nullptr;
        newui::Button* previous_ = nullptr;
        newui::Button* nextConflict_ = nullptr;
        newui::Button* undo_ = nullptr;
        newui::Button* before_ = nullptr;
        newui::SegmentedControl* layout_ = nullptr;
        newui::Button* save_ = nullptr;
        newui::Button* stage_ = nullptr;
        std::array<Pane, kPanes> panes_;
    };

    // The tab around a MergeView. A NativeEditor (owned by its DocumentTabs tab); its RootView owns the view. Saving it writes the
    // file the merge is of.
    class MergeEditor : public CodeToolsVsix::NativeEditor
    {
    public:
        explicit MergeEditor(HWND parent);

        MergeView* view() const;   // null when it failed to load or the root is going

        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override;
        bool isNewDocument() const override { return true; }   // not a file of its own: not in the session
        bool isUntouchedNewDocument() const override { return !isDirty(); }
        bool canUndo() const override;
        bool canRedo() const override;
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;
        bool documentText(std::wstring& out) const override;
    };
}
