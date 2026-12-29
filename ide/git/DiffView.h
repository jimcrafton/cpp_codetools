#pragma once

#include "DiffText.h"

#include <NativeEditor.h>

#include <newui/delegate.h>
#include <newui/subview.h>

#include <cstddef>
#include <memory>
#include <string>

namespace newui
{
    class Button;
    class Label;
    class ScrollView;
    class TextControl;
}

namespace codetools
{
    enum class DiffKind
    {
        Committed,   // the last commit and the file as it is now
        Unstaged,    // the staging area and the file
        Staged,      // the last commit and the staging area
        Compared     // two commits: a DiffPair says which
    };

    struct DiffPair
    {
        std::string oldRelative;   // the file's name in `from`
        std::string from;          // commits; empty: the file isn't in it
        std::string to;
        std::string title;
    };

    // Two versions of a file as one text that is only read (gitdiff.newui). It says what the user wants; GitDiffController does it
    // and fills it. Base: newui::SubView. Owner: its editor's root view.
    class DiffView : public newui::SubView
    {
    public:
        DiffView();

        // What it is about; set once.
        void setSource(const std::string& relative, DiffKind kind);
        void setCompared(const std::string& relative, DiffPair pair);
        const DiffPair& pair() const { return pair_; }
        bool filled() const { return filled_; }
        const std::string& relative() const { return relative_; }   // as git names it
        DiffKind kind() const { return kind_; }

        // `note` stands in for a diff with nothing in it, or that can't be shown. The caret stays with the change it was at.
        void setDiff(DiffText diff, const std::string& note);
        const DiffText& diff() const { return diff_; }
        std::size_t currentChange() const;   // at the caret; DiffText::kNoChange without any
        void step(int direction);
        std::wstring text() const;

        newui::Delegate<DiffView> onStage;      // the change at the caret: stage it, or take it out of the staging area
        newui::Delegate<DiffView, std::size_t> onOpen;   // the file, at a line (1-based)

        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    private:
        template <typename T>
        T* need(const char* name);
        void goTo(std::size_t change);
        void applyColors();
        std::size_t openLine() const;

        std::string relative_;
        DiffKind kind_ = DiffKind::Committed;
        DiffPair pair_;
        DiffText diff_;
        bool filled_ = false;
        // In the loaded child.
        newui::Label* title_ = nullptr;
        newui::Button* stage_ = nullptr;
        newui::Button* previous_ = nullptr;
        newui::Button* next_ = nullptr;
        newui::ScrollView* scroll_ = nullptr;
        newui::TextControl* text_ = nullptr;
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
