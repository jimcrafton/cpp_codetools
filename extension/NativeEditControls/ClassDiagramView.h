#pragma once

// A class diagram tab's content (docs/class-view-plan.md §3.2, CL-2): the canvas and a status line, from
// classdiagram.newui. Its classes come from the explorer's ClassViewModel and follow it live.

#include "ClassDiagramCanvas.h"

#include <newui/controls.h>
#include <newui/delegate.h>
#include <newui/dialogs.h>
#include <newui/subview.h>

#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Base: newui::SubView. Owner: the view create() adds it to (the editor's RootView).
    class ClassDiagramView : public newui::SubView
    {
    public:
        // A new view filling `host`, its content loaded; null when classdiagram.newui can't be loaded.
        static ClassDiagramView* create(newui::View& host);

        bool load(const std::wstring& path, std::string& error);
        // A new document at `path` that isn't on disk yet, from `text`; it is dirty until saved.
        bool loadNew(const std::wstring& path, const std::string& text, std::string& error);
        bool isNew() const { return isNew_; }
        bool isUntouchedNew() const { return isNew_ && model().edits() == 0; }
        bool save(const std::wstring& path, std::string& error);
        const std::wstring& path() const { return path_; }

        ClassDiagramCanvas& canvas() const { return *canvas_; }
        ClassDiagramModel& model() const { return canvas_->model(); }

        // Where the classes come from. The view counts as one of its users until either goes.
        void setSource(ClassViewModel* source);

        // A declaration to show (see ClassDiagramCanvas::onOpenLocation).
        newui::Delegate<ClassDiagramView, const std::string&, std::size_t, bool> onOpenLocation;
        // Dirty or clean.
        newui::Delegate<ClassDiagramView> onStateChanged;
        // Zoom and scroll live in the private workspace state, by path(): a query when a file is loaded (found is
        // false when the workspace has none), and a notice whenever they change.
        newui::Delegate<ClassDiagramView, classmodel::DiagramView&, bool&> onViewWanted;
        newui::Delegate<ClassDiagramView> onViewChanged;
        // Ctrl+Z on the canvas: undo the last class edit.
        newui::Delegate<ClassDiagramView> onUndoWanted;
        // Member edits (CL-3b), as the canvas asks for them (see ClassDiagramCanvas).
        newui::Delegate<ClassDiagramView, const MemberEditRequest&> onMemberEdit;
        // Query (request, error): the edit made now, its refusal in `error` (CL-3d's in-place edits).
        newui::Delegate<ClassDiagramView, const MemberEditRequest&, std::string&> onMemberEditNow;
        newui::Delegate<ClassDiagramView, const std::string&, const ClassEditBackend*&> onBackendWanted;
        newui::Delegate<ClassDiagramView, const std::string&, const std::string&, MemberText, std::string&> onMemberTextWanted;

    protected:
        void beforeDestruction() override;

    private:
        bool setup();
        void refreshStatus();
        void findByName(const std::string& id);
        newui::SyncReturn handleModelChanged(newui::Model&);

        ClassDiagramCanvas* canvas_ = nullptr;
        newui::Label* count_ = nullptr;
        newui::Label* note_ = nullptr;
        ClassViewModel* source_ = nullptr;
        std::wstring path_;
        bool wasDirty_ = false;
        bool isNew_ = false;
    };

    // "Find by Name...": a class for a box whose class is gone. Modal, on the caller's stack.
    // @ui role=dialog: runs the dialog on the stack and keeps its controls while open
    class FindClassDialog : public newui::Dialog
    {
    public:
        FindClassDialog(const ClassSnapshot& snapshot, const std::string& missingName);

        // The class chosen, once showModal() returned Ok.
        const std::string& chosenId() const { return chosenId_; }

    private:
        void refresh();
        void accept();

        const ClassSnapshot& snapshot_;
        std::vector<std::string> ids_;   // listed, in order
        std::string chosenId_;
        newui::TextField* name_ = nullptr;
        newui::ListView* list_ = nullptr;
        newui::Button* use_ = nullptr;

        static constexpr std::size_t kMaxListed = 200;
    };
}
