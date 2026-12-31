#pragma once

// The class diagram's drawing surface (docs/class-view-plan.md §3.2, CL-2): boxes with folding access bands, edges
// with worded badges, zoom and scroll, selection, keyboard, drag and drop from the Symbols view.

#include "ClassDiagramModel.h"
#include "ClassEditBackend.h"
#include "HoverTooltip.h"

#include <newui/delegate.h>
#include <newui/font.h>
#include <newui/runloop.h>
#include <newui/subview.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace newui { class MenuItem; }

namespace CodeToolsVsix
{
    class InlineEditField;
    struct MemberEditAction;

    // Base: newui::SubView. Owner: the view it is added to (ClassDiagramView's canvas host, addChild). It owns its
    // model (createOwned).
    class ClassDiagramCanvas : public newui::SubView
    {
    public:
        ClassDiagramCanvas();

        ClassDiagramModel& model() const { return *model_; }

        // A row or box asks for its declaration: `activate` (double-click, Enter) opens it; otherwise (a selection
        // with Follow caret on) only an editor already open on it moves its caret.
        newui::Delegate<ClassDiagramCanvas, const std::string&, std::size_t, bool> onOpenLocation;
        // "Find by Name..." on a box whose class wasn't found: its id.
        newui::Delegate<ClassDiagramCanvas, const std::string&> onFindByName;
        // Ctrl+Z: undo the last class edit (CL-3a).
        newui::Delegate<ClassDiagramCanvas> onUndoWanted;
        // Member edits (CL-3b): what the user asked for, by ids; the host plans it with the class's language back end.
        newui::Delegate<ClassDiagramCanvas, const MemberEditRequest&> onMemberEdit;
        // The back end for a language (what a member offers, why it can't be edited); null when there is none.
        newui::Delegate<ClassDiagramCanvas, const std::string&, const ClassEditBackend*&> onBackendWanted;
        // The comment above a member (class id, member id, text), to edit it.
        newui::Delegate<ClassDiagramCanvas, const std::string&, const std::string&, MemberText, std::string&> onMemberTextWanted;
        // The in-place editor of F2 and Change Type (null until first used).
        InlineEditField* inlineEditor() const { return inline_; }

        // CL-3d. Add Class in place: a dashed box at `at` (diagram units; none: beside the selection, else in view) with
        // its name selected for typing, in the namespace of the classes around it. Enter or clicking away writes it;
        // Escape on a box never named removes it.
        void beginAddClass(std::optional<newui::Point> at = std::nullopt);
        bool drafting() const { return draft_.active; }
        // Query (request, error): the edit made now; `error` stays "" when it was applied. What the in-place editors use,
        // so a refusal leaves them open with the reason under them. Unanswered: onMemberEdit, and they close.
        newui::Delegate<ClassDiagramCanvas, const MemberEditRequest&, std::string&> onMemberEditNow;
        // Draft and template geometry (diagram units).
        static constexpr float kDraftWidth = 200.0f;
        static constexpr float kDraftHeight = 58.0f;
        static constexpr float kScopeHeight = 16.0f;
        static constexpr float kButtonWidth = 22.0f;   // the <> buttons
        static constexpr float kChipsHeight = 22.0f;   // the selected method's parameter strip

        void setFollowsCaret(bool follow) { followsCaret_ = follow; }

        // Selection: a box, or one of its rows (band and row index); npos for the header.
        static constexpr std::size_t npos = static_cast<std::size_t>(-1);
        void select(const std::string& id, std::size_t band = npos, std::size_t row = npos);
        const std::string& selectedBox() const { return selectedId_; }

        // Diagram units <-> this view's coordinates.
        newui::Point toDiagram(const newui::Point& local) const;
        newui::Rect toLocal(const newui::Rect& diagram) const;
        float zoom() const { return static_cast<float>(model_->document().view.zoom); }
        void setZoom(float zoom, const newui::Point& anchor);

        // Below this zoom a box shows its name only.
        static constexpr float kNamesOnlyBelow = 0.6f;
        static constexpr float kMinZoom = 0.2f;
        static constexpr float kMaxZoom = 3.0f;
        static constexpr float kWheelStep = 0.5f;   // pixels scrolled per wheel delta unit (120 a notch)

        void repaint();
        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        // Where something clickable was painted (diagram units), rebuilt every paint: the <> buttons, a template
        // parameter, a type, a parameter chip's parts, a namespace.
        struct Spot
        {
            enum class Kind { TemplateButton, TemplateParameter, MemberTemplate, Type, ChipType, ChipName, ChipRemove, ChipAdd, Scope, Badge };
            Kind kind = Kind::Type;
            newui::Rect rect;
            std::string box;
            std::string member;
            std::string text;     // the parameter's name, the type, the namespace
            std::size_t index = 0;
            bool isField = false;
        };
        mutable std::vector<Spot> spots_;
        void addSpot(Spot::Kind kind, const newui::Rect& rect, const std::string& box, const std::string& member,
                     const std::string& text, std::size_t index = 0, bool isField = false) const;
        static const char* spotWord(Spot::Kind kind);
        bool clickSpot(const newui::Point& local);
        bool activateSpot(const Spot& s);
        Spot pendingType_;            // a type pressed on the selected row: edited if the press ends without a drag
        bool pendingTypeSet_ = false;
        newui::RunLoop::TimerHandle typeTimer_ = newui::RunLoop::kInvalidTimerHandle;
        void cancelTypeClick();
        bool editable(const std::string& boxId) const;   // a class whose language has a back end
        bool supports(const std::string& boxId, MemberEditRequest::Op op) const;   // and that back end knows the edit

        // Add Class in place.
        struct Draft
        {
            bool active = false;
            newui::Point at;
            std::string scope;
            std::string besideId;   // the class it was made beside (its folder, naming and target)
        };
        Draft draft_;
        newui::Rect draftBounds() const;
        newui::Rect draftName() const;
        newui::Rect draftScope() const;
        std::string scopeNear(const newui::Point& at, std::string& nearId) const;
        void paintDraft(BLContext& ctx) const;
        void cancelDraft();

        // The selected method's parameters (its chips), as the header writes them.
        struct Parameter
        {
            std::string type;
            std::string name;
            std::string defaultValue;
            std::string written;
        };
        std::vector<Parameter> chips_;
        std::string chipsFor_;   // the method they were read for
        void readChips();
        void paintChips(BLContext& ctx) const;
        static Parameter splitParameter(const std::string& written);

        // The in-place edits: what the editor is for, and where, so a refusal can show it again.
        enum class Inline { Member, DraftName, DraftScope, TemplateParameter, Type, ParameterType, ParameterName, ParameterAdd, Scope,
                            RelationKey, RelationName };
        Inline inlineKind_ = Inline::Member;
        std::string inlineBox_;
        std::string inlineMember_;
        std::string inlineText_;   // the template parameter renamed; the type edited
        std::size_t inlineIndex_ = 0;
        newui::Rect inlineOver_;   // diagram units
        void ensureInline();
        void beginInlineAt(Inline kind, const newui::Rect& over, const std::string& text, bool completes, bool commitsUnchanged = false);
        void inlineCommitted(const std::string& text);
        void inlineCancelled();
        // The edit made now (onMemberEditNow); a refusal opens the editor again with `text` and the reason.
        void tryEdit(const MemberEditRequest& request, const std::string& text);
        std::vector<std::string> typeOffers(const std::string& typed) const;
        void showTemplateMenu(const std::string& boxId);
        std::string pendingParameter_;   // a template parameter just added: its name is edited once it shows
        std::string pendingBox_;         // in that class (qualified name: the id changes)
        std::string freeLetter(const std::string& boxId, bool value, const std::string& memberId = std::string()) const;
        newui::Point lastMenuAt_;        // where the background menu was asked for (diagram units)

        struct Hit
        {
            enum class Kind { None, Header, Band, Row } kind = Kind::None;
            std::string id;
            std::size_t band = npos;
            std::size_t row = npos;
        };
        Hit hitTest(const newui::Point& local) const;

        newui::SyncReturn handleMouseDown(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleMouseMove(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleMouseUp(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        // A row's problems (class edit checks) on hover.
        void showRowProblems(const newui::Point& point);
        HoverTooltip* rowTooltip_ = nullptr;   // ours
        static constexpr float kTooltipOffset = 18.0f;
        newui::SyncReturn handleDoubleClick(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleWheel(newui::View&, const newui::Point& point, float delta);
        newui::SyncReturn handleKeyDown(newui::View&, std::uint32_t keys, int, int, std::uint32_t vk);
        newui::SyncReturn handleModelChanged(newui::Model&);

        void showContextMenu(const Hit& hit);
        // Member edits.
        const ClassDiagramModel::Row* rowAt(const std::string& id, std::size_t band, std::size_t row) const;
        const ClassEditBackend* backendFor(const std::string& id) const;
        void requestEdit(MemberEditRequest request);
        void addMemberItems(newui::MenuItem& menu, const Hit& hit);
        void runAction(MemberEditAction action);
        // F2 and Change Type: the name or type edited over its row; false when the row isn't shown.
        bool beginInline(const MemberEditAction& action, const std::string& current);
        void renameSelected();
        InlineEditField* inline_ = nullptr;   // a child, made on first use
        MemberEditRequest inlineRequest_;
        void stepSelected(bool order, int step);   // Alt(+Shift)+Up/Down; -1: up
        void deleteSelectedRow();
        bool onPlus(const ClassDiagramModel::Band& band, const newui::Point& diagram) const;
        void updateDrop(const newui::Point& local);
        void finishRowDrag(bool shift);
        void endRowDrag();
        void paintDrop(BLContext& ctx) const;
        static constexpr float kPlusWidth = 20.0f;   // the band header's "+" (diagram units, at its right end)
        void openSelection(bool activate);
        void moveBetweenBoxes(int dx, int dy);
        void moveWithinBox(int step);
        void reveal(const newui::Rect& diagram);
        void scrollBy(float dx, float dy);

        // Paint parts, in diagram units (the context is scaled).
        void paintEdges(BLContext& ctx) const;
        void paintBox(BLContext& ctx, const ClassDiagramModel::Box& box, bool namesOnly) const;
        // Where an edge's label goes, in diagram units (the badge, the field's icon and name).
        newui::Rect edgeLabel(std::size_t index) const;
        newui::Point edgeEnd(const ClassDiagramModel::Box& box, const newui::Point& toward) const;

        ClassDiagramModel* model_ = nullptr;
        bool followsCaret_ = true;
        std::string selectedId_;
        std::size_t selectedBand_ = npos;
        std::size_t selectedRow_ = npos;

        // Relationships (CL-4): drawn from a box's edge (or its header dropped on another box), a member dropped on
        // another class, a field's badge (in its row or on its edge) opening the ownership menu.
        bool onEdge(const newui::Point& local, std::string& boxId) const;
        std::string boxUnder(const newui::Point& local, const std::string& except) const;   // a class box, "" for none
        void showRelationChooser(const std::string& from, const std::string& to);
        void showTransferChooser(const std::string& from, const std::string& member, const std::string& to);
        void showOwnershipMenu(const std::string& box, const std::string& member);
        bool showMenu(newui::MenuItem& menu, bool firstHighlighted);
        void paintLink(BLContext& ctx) const;
        // The "+" at the top-right corner (Add Class), in local units: it stays put while the diagram scrolls and zooms.
        newui::Rect addButton() const;
        void paintAddButton(BLContext& ctx) const;
        bool addHover_ = false;
        static constexpr float kAddButtonSize = 28.0f;
        static constexpr float kAddButtonMargin = 12.0f;
        newui::Rect choiceRect() const;   // where a chooser's name field opens: at the drop (diagram units)
        std::string relationDefaultName() const;   // the chosen relationship's field name, from the target's
        static constexpr float kEdgeGrip = 7.0f;   // diagram units outside a box's outline that start a relationship
        std::string linkFrom_;
        newui::Point linkAt_;                      // the pointer while drawing (local)
        std::string linkOver_;                     // the class box it would land on (or the dragged box's target)
        std::string dropBox_;                      // a member row dragged onto another class
        newui::Point dropPoint_;                   // where the last chooser was asked for (diagram units)
        std::string relationFrom_;                 // the chosen relationship being named
        std::string relationTo_;
        std::string relationKind_;
        std::string relationKey_;
        std::string pendingLinkFrom_;              // drawn to empty space: the new class gets the chooser once it shows
        std::string pendingLinkTo_;

        enum class Drag { None, Box, Pan, Row, Link };
        Drag drag_ = Drag::None;
        // A member row being dragged to another band (access) or place (order), and where it would land.
        struct RowDrag
        {
            std::string box;
            std::string member;
            bool isField = false;
            classmodel::Access access = classmodel::Access::Public;
            bool started = false;
        };
        RowDrag rowDrag_;
        struct DropAt
        {
            std::size_t band = npos;
            std::size_t row = npos;   // npos: the band as a whole
            bool after = false;
        };
        DropAt dropAt_;
        static constexpr float kRowDragStart = 16.0f;   // squared pixels moved before a press on a row drags it
        newui::Point dragStart_;
        newui::Point dragOrigin_;   // the box's top-left (Box) or the scroll (Pan) when the drag started

        newui::Font uiFont_;
        newui::Font boldFont_;
        newui::Font smallFont_;
        newui::Font monoFont_;
        newui::Font bigFont_;

        static constexpr float kFontSize = 12.0f;
        static constexpr float kSmallFontSize = 10.5f;
    };
}
