#pragma once

// A .ctdiagram document tab (docs/class-view-plan.md §3.2, CL-2).

#include "ClassDiagramView.h"
#include "NativeEditor.h"

#include <newui/delegate.h>

#include <string>

namespace CodeToolsVsix
{
    // A NativeEditor (owned by its DocumentTabs tab, like every editor); its RootView owns the ClassDiagramView.
    class ClassDiagramEditor : public NativeEditor
    {
    public:
        ClassDiagramEditor(HWND hwndParent, int x, int y, int width, int height);
        ~ClassDiagramEditor() override;

        // The view in this editor's root; null when it failed to load or the root is going.
        ClassDiagramView* view() const;

        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override;
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;
        std::wstring currentPath() const override;
        bool isNewDocument() const override;
        bool isUntouchedNewDocument() const override;
        // A new diagram at `path` (not written until saved), from .ctdiagram text.
        bool loadNew(const std::wstring& path, const std::string& text);
        bool documentText(std::wstring& out) const override;
        // The diagram's text with one part replaced (how Undo this turn restores it).
        bool replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text) override;

        static constexpr const wchar_t* kExtension = L".ctdiagram";

    };
}
