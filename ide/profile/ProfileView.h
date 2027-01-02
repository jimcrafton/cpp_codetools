#pragma once

#include "ProfileModel.h"
#include "ProfilePaint.h"

#include <NativeEditor.h>

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/items.h>
#include <newui/models.h>
#include <newui/subview.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class ListView;
    class SegmentedControl;
    class SubView;
    class ToolbarButton;
    class TreeView;
}

namespace codetools
{
    class CallBands;
    class FlameCanvas;
    class ProfileTimeline;

    // A function in one of the tab's lists: numbers, its name, where it is.
    struct ProfileRow
    {
        std::uint32_t function = 0;
        std::vector<std::string> numbers;
        std::string name;
        std::string place;
        bool faint = false;   // too few samples to say much
        enum class Arrow { None, Closed, Open };
        Arrow arrow = Arrow::None;   // before the name: its instances are, or can be, under it
        bool inner = false;          // one of those
        std::uint32_t group = profile::Profile::kNone;   // ProfileFunctionRow's
    };

    // The rows of one list. Base: newui::ListModel. Owner: the list view.
    class ProfileRowsModel : public newui::ListModel
    {
    public:
        void setRows(std::vector<ProfileRow> rows);
        const std::vector<ProfileRow>& rows() const { return rows_; }

        std::size_t size() const override { return rows_.size(); }
        bool empty() const override { return rows_.empty(); }
        std::any value(const std::any& key = std::any()) override;   // the row as text, with tabs

    private:
        std::vector<ProfileRow> rows_;
    };

    class ProfileListItem : public newui::ListItem
    {
    public:
        static constexpr float kEdge = 6.0f;
        static constexpr float kArrow = 14.0f;   // wide; instances are indented as much

        ProfileListItem() = default;
        void paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller) override;
    };

    // How the rows of one list are drawn. Base: newui::ListController. Owner: the list view.
    class ProfileListController : public newui::ListController
    {
    public:
        // As wide as the headings in profileview.newui. `placeShare`: of what the numbers leave; 0: without it.
        ProfileListController(std::vector<float> numberWidths, float placeShare) : numberWidths_(std::move(numberWidths)), placeShare_(placeShare) {}
        const std::vector<float>& numberWidths() const { return numberWidths_; }
        float placeShare() const { return placeShare_; }
        float nameLeft() const;

        newui::ListItem* createItem(std::size_t index) override;
        void releaseItem(newui::Item* item) override;

    private:
        std::vector<float> numberWidths_;
        float placeShare_;
        std::vector<std::unique_ptr<ProfileListItem>> pool_;   // painted with, then handed back
    };

    // A .ctprofile (profileview.newui): what was recorded, its threads over time, the functions the time went to, the call tree as rows or as
    // a flame graph, the source files as a map, and who called the picked function and what that called, as bands or as lists. Base: newui::SubView. Owner: its editor's root view.
    class ProfileView : public newui::SubView
    {
    public:
        static constexpr std::size_t kFewSamples = ProfileModel::kFewSamples;   // fewer are drawn faint

        ProfileView();

        ProfileModel& model() { return *model_; }

        // Go to a place in the source: the file as the profile has it, and the line.
        newui::Delegate<ProfileView, const profile::Profile::SourceFile&, std::size_t> onOpenSource;
        // The same for a line of the file as it is now.
        newui::Delegate<ProfileView, const profile::Profile::SourceFile&, std::size_t> onOpenLine;

        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        // One of the lists, in the loaded child.
        struct List
        {
            newui::ListView* view = nullptr;
            ProfileListController* controller = nullptr;   // the view's
            ProfileRowsModel* rows = nullptr;              // the same
            float scrolled = 0.0f;
        };

        template <typename T>
        T* need(const char* name);
        List makeList(const char* name, std::vector<float> numberWidths, float placeShare);
        void hookTips(List& list);
        void hookRelations(List& list);
        // `go` on a click of a row, and on Enter; later, as the list's rows may change.
        void hookClicks(List& list, std::function<void(std::size_t)> go);
        std::optional<std::size_t> rowAt(const List& list, const newui::Point& at) const;
        void openTemplate(std::size_t row, bool open);   // a row of functions_
        void showLoops();
        void addPictures();
        // What a segment of a control shows; the views are in the loaded child.
        struct Choice
        {
            newui::SubView* view = nullptr;
            std::vector<newui::SubView*> with;   // shown with it, elsewhere
        };
        void hookChoice(const char* control, std::vector<Choice> choices);
        void showFile();
        void refresh();
        void showState();
        void showTimeline();
        void showFunctions();
        void showTree();
        void showDetails();
        void openSource(std::uint32_t function);
        void openFile(const MapFile& file);   // at its hottest line
        std::vector<ProfileRow> rowsOf(const std::vector<profile::Relation>& relations) const;

        ProfileModel* model_;                  // owned (createOwned)
        ProfileTreeModel* treeModel_ = nullptr;   // the tree view's
        List functions_;
        List callers_;
        List callees_;
        List loops_;                           // ProfileModel::loops()
        bool filling_ = false;                 // the views are being set from the model
        bool doubleClicked_ = false;           // its second click goes nowhere
        std::size_t shownNumbers_ = 0;         // ProfileModel::numbersId()
        std::size_t shownRows_ = 0;            // ProfileModel::rowsId()
        // In the loaded child.
        newui::Label* summary_ = nullptr;
        newui::Label* note_ = nullptr;
        newui::Label* message_ = nullptr;
        newui::Button* hide_ = nullptr;
        newui::Button* open_ = nullptr;
        newui::Label* picked_ = nullptr;
        newui::Label* numbers_ = nullptr;
        newui::Label* place_ = nullptr;
        newui::TreeView* tree_ = nullptr;
        newui::Label* timeRange_ = nullptr;
        newui::Button* allTime_ = nullptr;
        ProfileTimeline* timeline_ = nullptr;  // the scroll view's
        ProfileTip* tip_ = createOwned<ProfileTip>();      // for the lists
        std::array<std::pair<newui::ToolbarButton*, const char*>, 4> headings_{};   // by ProfileModel::Sort, with their texts
    };

    // The tab around a ProfileView. A NativeEditor (owned by its DocumentTabs tab); its RootView owns the view. The file is only read.
    class ProfileEditor : public CodeToolsVsix::NativeEditor
    {
    public:
        static constexpr const char* kExtension = ".ctprofile";

        explicit ProfileEditor(HWND parent);

        ProfileView* view() const;   // null when it failed to load or the root is going

        // Always true: the tab says so when the file is damaged.
        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override { return false; }
        std::wstring currentPath() const override { return path_; }
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;

    private:
        std::wstring path_;
    };
}
