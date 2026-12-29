#pragma once

#include "IdeContext.h"

#include <SymbolQueries.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace newui
{
    class SubView;
}

namespace CodeToolsVsix
{
    class CppEditor;
    class InlineEditField;
}

namespace codetools
{
    class LanguageController;
    class ReferencesModel;
    class ReferencesPanel;

    // Find All References (Shift+F12) and Rename (F2) for every language with a LanguageController: the References panel,
    // stepping through it (F8, Shift+F8), and the box over the name being renamed. A rename is one class edit: one undo step
    // over all its files (ClassEdits). MCP and Python come in through references() and rename().
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ReferencesController : public newui::Controller
    {
    public:
        static constexpr float kBoxPadding = 3.0f;    // the box's edge around the name
        static constexpr float kMinBoxHeight = 22.0f;

        // Adds the panel and the commands. The languages are the window's, like this.
        void bind(IdeContext& context, std::vector<LanguageController*> languages);
        void shutdown();

        // The commands, on the selected tab's caret. False when there is no language for it.
        bool findReferences();
        bool beginRename();
        // To the next (+1) or previous use in the panel.
        void step(int direction);

        // The language of a file, open or not; null when none has it.
        LanguageController* languageFor(const std::string& path) const;
        // A file's text now: its editor's, else the disk's.
        std::string textOf(const std::string& path) const;
        // The selected tab's text and caret; false, off for a large file (said), or when no language has it.
        bool placeAtCaret(CodeToolsVsix::SymbolPlace& place) const;
        CodeToolsVsix::CppEditor* activeEditor() const;   // null when no language has the selected tab

        // For Find in Files, whose matches the panel shows too: its model, its place in the dock, and Escape in its list.
        ReferencesModel& model() { return *model_; }
        void showPanel();
        // Puts a view above the panel; the dock panel's body owns it.
        void addAbove(newui::SubView* view);
        newui::Delegate<ReferencesController> onEscape;

        // Applies a rename worked out: one undo step. False with why: a file changed since, or refused it.
        bool apply(const CodeToolsVsix::SymbolRename& rename, std::string& error);

    protected:
        void beforeDestruction() override;

    private:
        void open(const CodeToolsVsix::SymbolUsePlace* use);
        void showBox(const CodeToolsVsix::SymbolPlace& place, const CodeToolsVsix::RenameStart& start);
        void closeBox();
        newui::Rect boxRect() const;
        // Works the rename out for what was typed, then applies it or shows it in the panel.
        void commit(const std::string& newName, bool preview);
        void renamed(const CodeToolsVsix::SymbolRename& rename, bool preview);
        void refused(const CodeToolsVsix::RenameRefusal& refusal, const std::string& typed);
        void say(const std::string& message) const;
        // The last rename's compile check ended: says what it found (the rename stays).
        void reportChecks();

        IdeContext* context_ = nullptr;
        std::vector<LanguageController*> languages_;
        ReferencesModel* model_ = nullptr;    // owned (createOwned)
        ReferencesPanel* panel_ = nullptr;    // the dock panel's; null once it is gone
        std::uint64_t checked_ = 0;           // the rename's class edit while its checks run; 0 none
        std::string checkedName_;             // what it did: "rename to size"
        unsigned question_ = 0;               // the last asked: older answers are dropped

        // The rename under way. The box is a child of the editor's text; both are null when it goes.
        CodeToolsVsix::CppEditor* editor_ = nullptr;
        CodeToolsVsix::InlineEditField* box_ = nullptr;
        CodeToolsVsix::SymbolPlace renaming_;
        std::size_t nameAt_ = 0;              // UTF-16 offset of the name in the editor
        std::size_t nameLength_ = 0;
        bool preview_ = false;                // Shift+Enter
        std::vector<newui::ScopedConnection> boxConnections_;
    };
}
