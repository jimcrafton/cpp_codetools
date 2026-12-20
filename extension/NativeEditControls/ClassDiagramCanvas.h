#pragma once

// The class diagram's drawing surface (docs/class-view-plan.md §3.2, CL-2): boxes with folding access bands, edges
// with worded badges, zoom and scroll, selection, keyboard, drag and drop from the Symbols view.

#include "ClassDiagramModel.h"
#include "HoverTooltip.h"

#include <newui/delegate.h>
#include <newui/font.h>
#include <newui/subview.h>

#include <cstddef>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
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
        HoverTooltip rowTooltip_;
        static constexpr float kTooltipOffset = 18.0f;
        newui::SyncReturn handleDoubleClick(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleWheel(newui::View&, const newui::Point& point, float delta);
        newui::SyncReturn handleKeyDown(newui::View&, std::uint32_t keys, int, int, std::uint32_t vk);
        newui::SyncReturn handleModelChanged(newui::Model&);

        void showContextMenu(const Hit& hit);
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

        enum class Drag { None, Box, Pan };
        Drag drag_ = Drag::None;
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
