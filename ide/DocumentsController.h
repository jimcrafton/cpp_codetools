#pragma once

#include "IdeContext.h"

#include <DocumentTabs.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <string>

namespace newui
{
    class SubView;
}

namespace codetools
{
    // The open documents: one tab each, in the window's documentArea. Picks the editor for a file from its extension.
    class DocumentsController : public newui::Controller
    {
    public:
        explicit DocumentsController(newui::SubView& area);

        // Adds the file commands (file.openFile, file.save, file.closeTab).
        void bind(IdeContext& context);

        CodeToolsVsix::DocumentTabs& tabs() { return *tabs_; }

        static ::DocumentType typeFor(const std::wstring& path);
        // A new tab, or the one already showing the file; null (and a message) when it cannot be opened.
        CodeToolsVsix::NativeEditor* open(const std::wstring& path);
        // open(), with the caret at line:column (1-based).
        CodeToolsVsix::NativeEditor* openAt(const std::wstring& path, std::size_t line, std::size_t column);
        // Tints lines (a jump target) in an open C++ editor; "line:column:endLine:endColumn" when both columns are known.
        static void highlight(CodeToolsVsix::NativeEditor& editor, std::size_t line, std::size_t endLine, std::size_t column = 0, std::size_t endColumn = 0);
        bool saveActive();
        // Saves every tab with unsaved edits; false when any could not be saved.
        bool saveAll();
        // Closes every tab; the editors' windows are children of the frame's, so this runs while those still exist.
        void closeAll();

        // The C++ file in the selected tab changed.
        newui::Delegate<DocumentsController, const std::wstring&> onActiveSourceChanged;

    private:
        IdeContext* context_ = nullptr;
        CodeToolsVsix::DocumentTabs* tabs_ = nullptr;   // owned by the area's view tree
    };
}
