#pragma once
#include "DesignerView.h"
#include "NativeEditor.h"

#include <newui/delegate.h>

#include <functional>
#include <string>

namespace CodeToolsVsix
{
    // The NativeEditor host for the Designer: makes the DesignerView in its RootView and forwards the host's calls to it.
    // The view is owned by the RootView; it tells this host when it goes.
    class DesignerEditor : public NativeEditor
    {
    public:
        // ownBar false: the host has the Designer's toolbar (DesignerView::create).
        DesignerEditor(HWND hwndParent, int x, int y, int width, int height, bool ownBar = true);
        // Into an existing RootView (a document tab's); contentHost is the view the designer fills (root when null).
        DesignerEditor(newui::RootView* rootView, newui::SubView* contentHost = nullptr);
        ~DesignerEditor() override;

        // Null once the view has gone (its RootView was destroyed first).
        DesignerView* designer() const { return designer_; }

        void installDialogPrompts();
        using OpenLocationHandler = std::function<bool(const std::wstring& path, std::size_t line, std::size_t column)>;
        void setOpenLocationHandler(OpenLocationHandler handler) { openLocationHandler_ = std::move(handler); }

        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override;
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;
        bool canUndo() const override;
        bool canRedo() const override;
        std::wstring currentPath() const override;
        // The design as .newui text; a replacement is applied as one "Edit Source" step.
        bool documentText(std::wstring& out) const override;
        bool replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text) override;

    protected:
        void markDirty() override;

    private:
        void attach(newui::RootView& root, newui::SubView* contentHost, bool ownBar);

        DesignerView* designer_ = nullptr;
        OpenLocationHandler openLocationHandler_;
        // Disconnected as this host goes; a view that goes first clears them (its delegates tell their handles).
        newui::ScopedConnection freeingConnection_;
        newui::ScopedConnection stateConnection_;
        newui::ScopedConnection openLocationConnection_;
    };
}
