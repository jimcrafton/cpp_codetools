#pragma once

#include <newui/piecetree.h>
#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/displayunit.h>
#include <newui/subview.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace newui
{
    class PopupFrame;
    class TextControl;
}

namespace CodeToolsVsix
{
    // One completion choice, as a language gives it.
    struct CompletionItem
    {
        std::string name;     // what is inserted (UTF-8)
        std::string kind;     // method, message, function, field, local, class, enum, member, keyword, ... (picks the icon)
        std::string detail;   // its type or signature, shown dimmed
    };

    // The rows of a completion list: icon, name and dimmed detail, the selected row highlighted. Clicking a row fires
    // onChosen. Owned by the popup it sits in.
    class CompletionList : public newui::SubView
    {
    public:
        CompletionList();

        void setRows(std::vector<CompletionItem> rows, std::size_t selected);
        // Moves the selection by `delta` rows, stopping at the ends, and scrolls to it.
        void moveSelection(long delta);
        std::size_t selected() const { return selected_; }
        const std::vector<CompletionItem>& rows() const { return rows_; }

        float rowHeight() const;
        // The width that shows the widest row's name and detail, within kMinWidth..kMaxWidth.
        float preferredWidth() const;

        typedef newui::Delegate<CompletionList, std::size_t> ChosenDelegate;
        ChosenDelegate onChosen;

        static constexpr std::size_t kVisibleRows = 10;

        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

        // The icon resource for a kind ("" for none).
        static std::string iconFor(const std::string& kind);

    private:
        static constexpr newui::DisplayValue kRowHeight{ 20.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kInset{ 4.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kIconSize{ 14.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kGap{ 16.0f, newui::DisplayUnit::Dip };   // between name and detail
        static constexpr newui::DisplayValue kMinWidth{ 200.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kMaxWidth{ 560.0f, newui::DisplayUnit::Dip };

        newui::SyncReturn handleMouseDown(newui::View& sender, const newui::Point& pt, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleMouseWheel(newui::View& sender, const newui::Point& pt, float delta);
        void scrollToSelection();

        std::vector<CompletionItem> rows_;
        std::size_t selected_ = 0;
        std::size_t first_ = 0;   // the top row shown
    };

    // One overload of a call, as a language gives it.
    struct SignatureItem
    {
        std::string text;                  // "int area(int width, int height)" (UTF-8)
        std::size_t parameterStart = 0;    // the parameter being typed, in bytes of text
        std::size_t parameterLength = 0;   // 0: none
    };

    // Signature help: one overload at a time, the parameter being typed in bold, with "1 of 3" before it when there are
    // more. Long ones wrap after a parameter. Owned by the popup it sits in.
    class SignatureTip : public newui::SubView
    {
    public:
        SignatureTip();

        void setItems(std::vector<SignatureItem> items, std::size_t selected);
        // The next (+1) or previous (-1) overload, around the ends.
        void cycle(long delta);
        std::size_t selected() const { return selected_; }
        const std::vector<SignatureItem>& items() const { return items_; }
        // What shows the selected overload, at most kMaxWidth wide.
        newui::Size preferredSize() const;

        void paint(BLContext& ctx) override;
        // One item: the selected overload; its kind is "signature", its detail the parameter in bold.
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

        // Where a signature may break: the pieces of `item` in order, each ending after a ", " (the last at the end). The
        // parameter being typed is a piece of its own, without its comma.
        struct Piece
        {
            std::string text;
            bool current = false;
        };
        static std::vector<Piece> pieces(const SignatureItem& item);

    private:
        static constexpr newui::DisplayValue kLineHeight{ 18.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kInset{ 6.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kMaxWidth{ 640.0f, newui::DisplayUnit::Dip };

        struct Placed
        {
            Piece piece;
            bool dim = false;   // the count
            float x = 0.0f;
            std::size_t line = 0;
        };
        // The selected overload laid out; `size` is what it takes.
        std::vector<Placed> placed(newui::Size& size) const;

        std::vector<SignatureItem> items_;
        std::size_t selected_ = 0;
    };

    // A completion list under a text control's caret, the same for every language: a language asks show() with what
    // fits at a position; this narrows the list to what is typed after it, takes Up, Down, Page Up/Down, Enter, Tab
    // and Escape while it is open, and replaces the typed word with the row chosen (one undo step). It closes when
    // the caret leaves the word, nothing fits, a character that can't be in a name is typed, or the text loses the
    // focus. Owned by the text control (createOwned).
    //
    // Signature help is shown here too, above the caret, beside an open list or alone: Up and Down go through the overloads
    // (when no list is open), Escape closes it (after the list). The language says when the caret has left the call:
    // onSignatureCaretMoved asks it.
    class CompletionController : public newui::Controller
    {
    public:
        explicit CompletionController(newui::TextControl& text);

        // Lists `items` for the word that starts at UTF-16 offset `start` and runs to the caret. Nothing is shown when
        // none of them fits what is typed there already.
        void show(std::size_t start, std::vector<CompletionItem> items);
        void close();
        bool isOpen() const;
        // Replaces the typed word with the selected row. False when nothing is open.
        bool accept();

        // What is listed now, in order, and which is selected (tests).
        std::vector<std::string> listedNames() const;
        std::size_t selectedIndex() const;

        // Whether `c` can be part of a word that completion replaces (letters, digits, _, and the : of a bob keyword
        // selector).
        static bool isWordChar(wchar_t c);
        // The UTF-16 offset where the word ending at `caret` starts.
        static std::size_t wordStart(const std::wstring& text, std::size_t caret);
        static std::size_t wordStart(const newui::text::PieceTree& text, std::size_t caret);
        // Whether the character at `offset` (or the one before it on its line, for one typed a moment ago and not
        // colored yet) is in a comment or a string, by the editor's colors: no list opens there on its own.
        static bool inCommentOrString(const newui::TextControl& text, std::size_t offset);
        // One row per name, in first-seen order; the first one's detail, with "(+N overloads)" when more had that name
        // (overloads, a class and its constructors).
        static std::vector<CompletionItem> mergedByName(std::vector<CompletionItem> items);
        // How well `name` fits `typed`, best first: 1 the same, 2 the same in another case, 3 starts with it, 4 starts
        // with it in another case, 5 its word starts spell it (cwt: costWithTax:, gfn: get_file_name), 6 contains it,
        // 7 has its letters in order; 0 not at all. Anything fits nothing typed (1).
        static int fit(const std::string& name, const std::string& typed);
        // Whether the typed characters (lower case) are found in order in `name`, each at a word start or right after
        // the one before (fit 5).
        static bool spellsWordStarts(const std::string& name, const std::string& lowerName, const std::string& lowerTyped);
        // Which of `items` fit `typed`, best fit first: by fit(), then shorter names (closer to done) for a start or word
        // starts, then the language's order.
        static std::vector<std::size_t> matching(const std::vector<CompletionItem>& items, const std::wstring& typed);

        // Shows a call's overloads. `open` is the offset of its ( and `argument` that of the argument at the caret, both
        // handed back below. The overload shown stays when it is still among them. No items: a tip for the same call stays
        // as it is, one for another call closes.
        void showSignatures(std::size_t open, std::size_t argument, std::vector<SignatureItem> items);
        void closeSignatures();
        bool signaturesOpen() const;
        std::size_t signatureOpen() const { return signatureOpen_; }
        std::size_t signatureArgument() const { return signatureArgument_; }

        // The caret moved (or text was typed) while signature help is open. The language closes it when the caret has left
        // the call, and asks again when it is in another argument.
        typedef newui::Delegate<CompletionController> SignatureCaretDelegate;
        SignatureCaretDelegate onSignatureCaretMoved;

        // Fired after a row was inserted.
        typedef newui::Delegate<CompletionController, const CompletionItem&> AcceptedDelegate;
        AcceptedDelegate onAccepted;

    protected:
        void beforeDestruction() override;

    private:
        newui::SyncReturn handleKey(newui::TextControl& sender, std::uint32_t keyMask, std::uint32_t key);
        newui::SyncReturn handleChar(newui::TextControl& sender, wchar_t c);
        // Narrows the list to the word as it is now, or closes it.
        void refresh();
        void place();
        bool ensurePopup();
        bool ensureTip();
        void placeTip();
        // A popup owned by this that holds `content`; null (and `content` freed) when the text has no window.
        newui::PopupFrame* createPopup(newui::SubView* content);

        newui::TextControl& text_;
        newui::PopupFrame* popup_ = nullptr;   // owned by this; built on first show()
        CompletionList* list_ = nullptr;       // in popup_
        std::vector<CompletionItem> items_;
        std::vector<std::size_t> shown_;       // indices into items_
        std::size_t start_ = 0;
        float anchorX_ = 0.0f;   // the caret's document x when shown
        bool open_ = false;

        newui::PopupFrame* tipPopup_ = nullptr;   // owned by this; built on first showSignatures()
        SignatureTip* tip_ = nullptr;             // in tipPopup_
        std::size_t signatureOpen_ = 0;
        std::size_t signatureArgument_ = 0;
        bool tipOpen_ = false;
        bool caretPosted_ = false;   // onSignatureCaretMoved is queued
    };
}
