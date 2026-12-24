#include "DocumentHostController.h"

#include "../DocumentsController.h"
#include "DocumentLookup.h"
#include "TextEdits.h"

#include <DesignerEditor.h>
#include <DocumentTabs.h>
#include <NativeEditor.h>

#include <newui/controls.h>
#include <newui/utils.h>

#include <filesystem>

using namespace CodeToolsVsix;
using scripting::HostError;

namespace codetools
{
    namespace
    {
        std::wstring absolutePath(const std::string& path)
        {
            const std::wstring wide = newui::utf8ToWide(path);
            if (path.empty() || !std::filesystem::path(wide).is_absolute())
            {
                throw HostError("path must be absolute");
            }
            return wide;
        }

        // After the editor failed to open `path`: why.
        HostError couldNotOpen(const std::string& path)
        {
            std::error_code ec;
            const std::filesystem::file_status status = std::filesystem::status(newui::utf8ToWide(path), ec);
            if (status.type() == std::filesystem::file_type::not_found)
            {
                return HostError("no such file: " + path + " (new_file creates one)");
            }
            return HostError((std::filesystem::is_directory(status) ? "that is a folder: " : "could not open ") + path);
        }

        bool isDesigner(const std::wstring& path)
        {
            return DocumentsController::typeFor(path) == DocumentType::Designer;
        }
    }

    std::vector<scripting::DocumentInfo> DocumentHostController::documents()
    {
        DocumentTabs& tabs = context_->documents->tabs();
        std::vector<scripting::DocumentInfo> result;
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            NativeEditor* editor = tabs.editorAt(i);
            const std::wstring path = tabs.pathAt(i);
            result.push_back({newui::wideToUtf8(path), path == tabs.activePath(), editor != nullptr && editor->isDirty(), isDesigner(path)});
        }
        return result;
    }

    scripting::DocumentInfo DocumentHostController::open(const std::string& path, std::size_t line, std::size_t column)
    {
        const std::wstring wide = absolutePath(path);
        NativeEditor* editor = context_->documents->openAt(wide, line, column);
        if (editor == nullptr)
        {
            throw couldNotOpen(path);
        }
        return {newui::wideToUtf8(context_->documents->tabs().activePath()), true, editor->isDirty(), isDesigner(wide)};
    }

    NativeEditor& DocumentHostController::editorFor(const std::string& path)
    {
        const std::wstring wide = absolutePath(path);
        DocumentTabs& tabs = context_->documents->tabs();
        const std::size_t index = tabIndexOf(tabs, path);
        NativeEditor* editor = index != static_cast<std::size_t>(-1) ? tabs.editorAt(index) : context_->documents->open(wide);
        if (editor == nullptr)
        {
            throw couldNotOpen(path);
        }
        return *editor;
    }

    std::size_t DocumentHostController::openIndex(const std::string& path) const
    {
        const std::size_t index = tabIndexOf(context_->documents->tabs(), path);
        if (index == static_cast<std::size_t>(-1))
        {
            throw HostError(path + " is not open");
        }
        return index;
    }

    scripting::DocumentLines DocumentHostController::read(const std::string& path, long long startLine, std::optional<long long> endLine, bool numbered)
    {
        NativeEditor& editor = editorFor(path);
        std::wstring raw;
        if (!editor.documentText(raw))
        {
            throw HostError(path + " is not a text document");
        }
        const TextLines lines = readLines(raw, startLine, endLine, numbered);
        return {lines.lineCount, lines.startLine, lines.endLine, editor.isDirty(), newui::wideToUtf8(lines.text)};
    }

    scripting::DocumentEditResult DocumentHostController::edit(const std::string& path, const scripting::DocumentEdit& edit)
    {
        NativeEditor& editor = editorFor(path);
        if (dynamic_cast<DesignerEditor*>(&editor) != nullptr)
        {
            throw HostError(path + " is open in the Designer: use the designer_* tools");
        }
        scripting::DocumentEditResult result;
        if (!editor.documentText(result.before))
        {
            throw HostError(path + " is not a text document");
        }
        result.wasDirty = editor.isDirty();
        const TextReplacement plan = planEdit(result.before, edit);
        // Last first, so earlier offsets stay right.
        for (auto range = plan.ranges.rbegin(); range != plan.ranges.rend(); ++range)
        {
            if (!editor.replaceDocumentText(range->first, range->second, plan.newText))
            {
                throw HostError("the editor refused the edit (read-only?)");
            }
        }
        editor.documentText(result.after);

        // Show the (first) change: select its tab, move there and tint the new text.
        const std::vector<std::size_t> starts = lineStarts(result.after);
        const std::size_t first = plan.ranges.front().first;
        result.replacements = plan.ranges.size();
        result.startLine = lineOf(starts, first);
        result.endLine = lineOf(starts, first + (plan.newText.empty() ? 0 : plan.newText.size() - 1));
        result.lineCount = starts.size();
        if (NativeEditor* shown = context_->documents->openAt(newui::utf8ToWide(path), result.startLine, 1))
        {
            DocumentsController::highlight(*shown, result.startLine, result.endLine);
        }
        context_->documents->tabs().refreshTitles();
        return result;
    }

    std::string DocumentHostController::save(const std::string& path)
    {
        DocumentTabs& tabs = context_->documents->tabs();
        if (!path.empty())
        {
            tabs.tabControl()->selectTab(openIndex(path));
        }
        if (tabs.activeEditor() == nullptr)
        {
            throw HostError("no document is open");
        }
        const std::string asked = newui::wideToUtf8(tabs.activePath());
        if (!context_->documents->saveActive())
        {
            throw HostError("could not save " + asked);
        }
        return newui::wideToUtf8(tabs.activePath());   // a new document may have been given its name
    }

    void DocumentHostController::close(const std::string& path, bool discard)
    {
        const std::size_t index = openIndex(path);
        DocumentTabs& tabs = context_->documents->tabs();
        NativeEditor* editor = tabs.editorAt(index);
        if (editor != nullptr && editor->isDirty() && !discard)
        {
            throw HostError(path + " has unsaved edits: save it first, or pass discard");
        }
        tabs.close(index);
    }
}
