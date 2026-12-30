#pragma once

#include "DiffText.h"

#include <NativeEditor.h>

#include <newui/delegate.h>
#include <newui/subview.h>

#include <array>
#include <cstddef>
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
    class MinimapStrip;
}

namespace codetools
{
    enum class DiffKind
    {
        Committed,   // the last commit and the file as it is now
        Unstaged,    // the staging area and the file
        Staged,      // the last commit and the staging area
        Compared,    // two commits: a DiffPair says which
        Given        // two texts: a GivenSides has them
    };

    // Two texts to compare, and what the user may choose about them.
    struct GivenSides
    {
        std::string relative;   // the file they are of
        std::string title;
        std::string beforeTitle;
        std::string afterTitle;
        std::wstring before;
        std::wstring after;
        std::vector<std::string> choices;   // a button each, at most kChoices
    };

    struct DiffPair
    {
        std::string oldRelative;   // the file's name in `from`
        std::string from;          // commits; empty: the file isn't in it
        std::string to;
        std::string title;
    };

    // Two versions of a file, as one text or side by side, that is only read (gitdiff.newui). It says what the user wants; GitDiffController does it
    // and fills it. Base: newui::SubView. Owner: its editor's root view.
    class DiffView : public newui::SubView
    {
    public:
        DiffView();

        // What it is about; set once.
        void setSource(const std::string& relative, DiffKind kind);
        void setCompared(const std::string& relative, DiffPair pair);
        static constexpr std::size_t kChoices = 3;
        void setGiven(GivenSides given);   // setDiff() fills it
        const GivenSides& given() const { return given_; }
        const DiffPair& pair() const { return pair_; }
        bool filled() const { return filled_; }
        const std::string& relative() const { return relative_; }   // as git names it
        DiffKind kind() const { return kind_; }

        // `note` stands in for a diff with nothing in it, or that can't be shown. The caret stays with the change it was at.
        void setDiff(DiffTexts diff, const std::string& note);
        const DiffText& diff() const { return diff_.unified; }
        bool sideBySide() const;
        void copy();   // from the text used last
        // What the text is written in: its colors, and whose font (EditorAppearance).
        void setLook(const std::string& appearanceLanguage);
        std::size_t currentChange() const;   // at the caret; DiffText::kNoChange without any
        void step(int direction);
        std::wstring text() const;

        newui::Delegate<DiffView> onLayoutChosen;   // unified or side by side, by the user
        newui::Delegate<DiffView> onStage;      // the change at the caret: stage it, or take it out of the staging area
        newui::Delegate<DiffView> onRevert;     // the same: make the file have the old lines again
        newui::Delegate<DiffView, std::size_t> onChoice;   // one of the given choices
        newui::Delegate<DiffView, std::size_t> onOpen;   // the file, at a line (1-based)

        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        static constexpr float kStripWidth = 14.0f;
        static constexpr std::size_t kShortCommit = 8;   // characters
        struct Pane
        {
            newui::ScrollView* scroll = nullptr;
            newui::TextFoldingControl* text = nullptr;
            const DiffText* diff = nullptr;   // in diff_
        };
        enum PaneIndex : std::size_t
        {
            kUnified,
            kOld,
            kNew
        };

        template <typename T>
        T* need(const char* name);
        void goTo(std::size_t change);
        void applyLook();
        void hook(std::size_t index, const char* scroll, const char* text, const DiffText& diff);
        void showLayout();
        void fill();   // the texts that are shown
        void setScroll(Pane& pane, float top);
        void follow(const Pane& from, Pane& to);   // scrolled to the same row
        void applyColors(Pane& pane);
        void colorStrip();
        void useCaret(std::size_t index);
        void showCurrent();   // the change at the caret, beside the text and in the strip
        std::size_t openLine() const;

        std::string relative_;
        DiffKind kind_ = DiffKind::Committed;
        DiffPair pair_;
        GivenSides given_;
        DiffTexts diff_;
        bool filled_ = false;
        std::string language_;
        bool lookPending_ = false;
        bool settingLayout_ = false;   // not the user's choice
        std::size_t used_ = kUnified;   // the pane the caret was moved in last
        std::size_t row_ = 0;           // that caret's: the same in both of two panes
        bool filling_ = false;
        bool following_ = false;
        // In the loaded child.
        newui::Label* title_ = nullptr;
        newui::Button* stage_ = nullptr;
        newui::Button* revert_ = nullptr;
        std::array<newui::Button*, kChoices> choices_{};
        newui::Button* previous_ = nullptr;
        newui::Button* next_ = nullptr;
        newui::SegmentedControl* layout_ = nullptr;
        std::array<Pane, 3> panes_;
        CodeToolsVsix::MinimapStrip* strip_ = nullptr;
    };

    // The tab around a DiffView. A NativeEditor (owned by its DocumentTabs tab); its RootView owns the view. Nothing in it is saved.
    class DiffEditor : public CodeToolsVsix::NativeEditor
    {
    public:
        explicit DiffEditor(HWND parent);

        DiffView* view() const;   // null when it failed to load or the root is going

        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override { return false; }
        bool isNewDocument() const override { return true; }   // no file: not in the session, nor asked about
        bool isUntouchedNewDocument() const override { return true; }
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;
        bool documentText(std::wstring& out) const override;
    };
}
