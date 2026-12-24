#pragma once

// A name or type edited in place over a row (CL-3c): F2 rename and a field's type in the class views. Enter or
// clicking away commits, Escape cancels; with completions on, a list under the text offers what the host suggests
// (Up/Down pick, Tab or Enter take one).

#include <newui/delegate.h>
#include <newui/subview.h>

#include <cstddef>
#include <string>
#include <vector>

namespace newui
{
    class Label;
    class ListView;
    class TextField;
}

namespace CodeToolsVsix
{
    // Base: newui::SubView. Owner: the view it edits over (addChild, made on first use); it owns its text field and
    // list (children).
    class InlineEditField : public newui::SubView
    {
    public:
        InlineEditField();

        // What leaving the field (a click elsewhere) does. With Cancels, so does Enter with nothing typed.
        enum class Leaving { Commits, Cancels };

        // Shows over `rect` (the parent's coordinates) with `text` selected and takes the keyboard. `commitsUnchanged`:
        // Enter or clicking away commits the text as it is too (a name offered for a new class). With completions on,
        // the list shows at once.
        void begin(const newui::Rect& rect, const std::string& text, bool completes, bool commitsUnchanged = false,
                   Leaving leaving = Leaving::Commits);
        // The row it is over moved.
        void moveTo(const newui::Rect& rect);
        // A refusal under the field (CL-3d): the edit stays open; typing clears it. "" hides it.
        void showError(const std::string& message);
        std::string error() const;
        void cancel();
        bool editing() const { return editing_; }
        newui::TextField* field() const { return field_; }
        newui::ListView* completions() const { return list_; }

        // The text, on Enter or focus leaving; not fired when unchanged or empty.
        newui::Delegate<InlineEditField, const std::string&> onCommitted;
        // What to offer for the text typed so far (filled into the vector).
        newui::Delegate<InlineEditField, const std::string&, std::vector<std::string>&> onCompletionsWanted;
        // Escape ended it, or leaving it with Leaving::Cancels (nothing committed).
        newui::Delegate<InlineEditField> onCancelled;

        static constexpr std::size_t kMaxCompletions = 8;
        static constexpr float kRowHeight = 20.0f;
        static constexpr float kMinWidth = 140.0f;
        static constexpr float kErrorCharWidth = 6.5f;   // the error line's width estimate

    protected:
        void beforeDestruction() override;

    private:
        void commit();
        void leave();
        void end();
        void refreshCompletions();
        void takeCompletion();
        void moveCompletion(int step);
        void place();
        void setOver(const newui::Rect& rect);

        newui::TextField* field_ = nullptr;
        newui::ListView* list_ = nullptr;
        newui::Label* error_ = nullptr;   // a child: the refusal under the field
        newui::Rect over_;
        std::string original_;
        std::vector<std::string> offered_;
        bool editing_ = false;
        bool completes_ = false;
        bool filling_ = false;   // setting the text from a completion
        bool commitsUnchanged_ = false;
        Leaving leaving_ = Leaving::Commits;
    };
}
