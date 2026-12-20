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

        // Shows over `rect` (the parent's coordinates) with `text` selected and takes the keyboard.
        void begin(const newui::Rect& rect, const std::string& text, bool completes);
        void cancel();
        bool editing() const { return editing_; }
        newui::TextField* field() const { return field_; }
        newui::ListView* completions() const { return list_; }

        // The text, on Enter or focus leaving; not fired when unchanged or empty.
        newui::Delegate<InlineEditField, const std::string&> onCommitted;
        // What to offer for the text typed so far (filled into the vector).
        newui::Delegate<InlineEditField, const std::string&, std::vector<std::string>&> onCompletionsWanted;

        static constexpr std::size_t kMaxCompletions = 8;
        static constexpr float kRowHeight = 20.0f;
        static constexpr float kMinWidth = 140.0f;

    protected:
        void beforeDestruction() override;

    private:
        void commit();
        void end();
        void refreshCompletions();
        void takeCompletion();
        void moveCompletion(int step);
        void place();

        newui::TextField* field_ = nullptr;
        newui::ListView* list_ = nullptr;
        newui::Rect over_;
        std::string original_;
        std::vector<std::string> offered_;
        bool editing_ = false;
        bool completes_ = false;
        bool filling_ = false;   // setting the text from a completion
    };
}
