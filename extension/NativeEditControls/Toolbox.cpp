#include "Toolbox.h"

#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <cctype>
#include <memory>
#include <stdexcept>
#include <string>

namespace CodeToolsVsix
{
    std::size_t ToolboxModel::childCount(const std::vector<std::size_t>& path) const
    {
        const auto& categories = ToolboxRegistry::categories();
        if (path.empty()) {
            return categories.size();
        }
        if (path.size() == 1 && path[0] < categories.size()) {
            return categories[path[0]].entries.size();
        }
        return 0;
    }

    std::any ToolboxModel::value(const std::any& key)
    {
        auto path = std::any_cast<std::vector<std::size_t>>(key);
        const auto& categories = ToolboxRegistry::categories();
        if (path.size() == 1 && path[0] < categories.size()) {
            return categories[path[0]].displayName;
        }
        if (path.size() == 2 && path[0] < categories.size() && path[1] < categories[path[0]].entries.size()) {
            return categories[path[0]].entries[path[1]].displayName;
        }
        return std::string();
    }

    namespace
    {
        const ToolboxEntry* entryAtPath(const std::vector<std::size_t>& path)
        {
            const auto& categories = ToolboxRegistry::categories();
            if (path.size() == 2 && path[0] < categories.size() && path[1] < categories[path[0]].entries.size()) {
                return &categories[path[0]].entries[path[1]];
            }
            return nullptr;
        }

        // Same BLFont/glyph-buffer/fill_utf8_text idiom items.cpp's own
        // file-local paintItemText() uses (not exported from there, so
        // reimplemented here rather than reaching into another
        // translation unit's anonymous namespace).
        void paintRowText(BLContext& ctx, const newui::Rect& rect, const std::string& text, BLRgba32 color)
        {
            if (text.empty() || rect.size().width <= 0.0f || rect.size().height <= 0.0f) {
                return;
            }

            newui::Font font = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
            BLFont* blFont = font.blFont();
            if (blFont == nullptr || !blFont->is_valid()) {
                return;
            }

            const BLFontMetrics& fontMetrics = blFont->metrics();
            double textHeight = fontMetrics.ascent + fontMetrics.descent;
            double y = rect.top() + (rect.size().height - textHeight) * 0.5 + fontMetrics.ascent;

            ctx.save();
            ctx.set_fill_style(color);
            ctx.fill_utf8_text(BLPoint(rect.left(), y), *blFont, text.c_str(), text.size());
            ctx.restore();
        }
    }

    void ToolboxItem::paint(BLContext& ctx, const newui::Rect& rect, const std::vector<std::size_t>& path,
        newui::TreeController& controller)
    {
        bool isHeader = (newui::treeDepthOf(path) == 0);

        // Headers never show the hover/selected flat-fill highlight
        // Item::paint() would otherwise draw - they're section labels,
        // not clickable rows, matching Main.dc.html's own ".tb-cat" (no
        // hover state at all) - forced false here before calling it,
        // overriding whatever TreeView's own generic hover/selection
        // tracking set (it has no idea this path is a "header", nothing
        // here stops a header from genuinely getting hovered/selected).
        // Still has to actually run Item::paint() either way, though,
        // even though the *visual* result is a no-op for a header -
        // clientBounds() below is only ever computed as paint()'s own
        // side effect (see its doc comment, items.h), so skipping the
        // call entirely (as an earlier version of this did) left it
        // permanently stale/zero for every header row - invisible text
        // drawn into a zero-sized rect, not a missing-text bug.
        if (isHeader) {
            setSelected(false);
            setHighlighted(false);
        }
        Item::paint(ctx, rect);

        newui::TreeModel* model = controller.model();
        std::any value = model != nullptr ? model->value(path) : std::any();
        std::string text = value.has_value() ? std::any_cast<std::string>(value) : std::string();

        if (isHeader) {
            for (char& c : text) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
        }

        // Flat - no tree indent/expand-glyph reserved space (unlike
        // TreeItem's own default paint()) - both header and entry rows
        // share the same left margin, matching Main.dc.html's own
        // ".tb-cat"/".tb-item" (a real hierarchy needing collapse/expand
        // navigation would want the inherited indent; this is a flat,
        // always-expanded category listing instead).
        float textLeft = clientBounds().left() + 12.0f;

        // No icon for headers (matches Main.dc.html's own no-glyph
        // ".tb-cat") - only entries (depth 1) call through to
        // controller.iconFor(), same shared Item::paintItemIcon() static
        // (items.h) TreeItem's own default paint() uses - a real category
        // class ToolboxController::iconFor() hasn't been extended for yet
        // just falls back to text-only (iconFor() returns nullopt).
        if (!isHeader) {
            double centerY = clientBounds().top() + clientBounds().size().height * 0.5;
            textLeft += float(newui::Item::paintItemIcon(ctx, textLeft, centerY,
                controller.iconFor(path), controller.iconSize(), controller.iconGap()));
        }

        newui::Rect textRect(textLeft, clientBounds().top(),
            clientBounds().left() + clientBounds().size().width - textLeft, clientBounds().size().height);

        BLRgba32 color = isHeader
            ? newui::UIColorManager::colorFor(newui::UIColorRole::DisabledText).toBLRgba32()
            : newui::UIColorManager::colorFor(isSelected() ? newui::UIColorRole::HighlightText : newui::UIColorRole::ControlText).toBLRgba32();

        paintRowText(ctx, textRect, text, color);
    }

    newui::TreeItem* ToolboxController::createItem(const std::vector<std::size_t>& /*path*/)
    {
        return new ToolboxItem();
    }

    float ToolboxController::itemHeight(std::size_t visibleIndex) const
    {
        return newui::treeDepthOf(pathAt(visibleIndex)) == 0 ? kCategoryRowHeight : kEntryRowHeight;
    }

    std::optional<std::string> ToolboxController::iconFor(const std::vector<std::size_t>& path) const
    {
        const ToolboxEntry* entry = entryAtPath(path);
        if (entry == nullptr || entry->iconResourceName.empty()) {
            return std::nullopt;
        }
        return entry->iconResourceName;
    }

    Toolbox::Toolbox()
    {
        setVisible(true);
        vBar()->useFluentStyle(true);
        hBar()->useFluentStyle(true);
        style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));

        treeView_ = new newui::TreeView();
        treeView_->setName("toolboxTreeView");
        treeView_->setVisible(true);
        treeView_->setController(new ToolboxController());
        treeView_->setModel(new ToolboxModel());   // owned by the view's controller

        // Every category always expanded on build - the mockup shows
        // them that way, and nothing here needs the collapsed state
        // TreeController otherwise defaults every path to.
        for (std::size_t i = 0; i < ToolboxRegistry::categories().size(); ++i) {
            treeView_->controller().setExpanded({i}, true);
        }

        treeView_->onMouseDblClick.add(this, &Toolbox::handleTreeDblClick);

        // RootView (rootview.cpp) starts the OLE drag itself once a press on treeView_ moves past
        // its threshold and this provides a payload - declining (a category header, nothing
        // selected) just means no drag starts.
        treeView_->setDragSource(std::make_unique<newui::DropSource>());
        treeView_->dragSource()->onProvideText.add(this, &Toolbox::handleProvideDragText);

        // ScrollView::addChild() redirects into its own viewport - not a
        // second, separate wrapping layer, this *is* Toolbox's whole
        // content.
        addChild(treeView_);
    }

    namespace
    {
    }

    std::wstring Toolbox::dragPayloadFor(std::size_t categoryIndex, std::size_t entryIndex)
    {
        return std::wstring(kDragPayloadPrefix) + std::to_wstring(categoryIndex) + L":" + std::to_wstring(entryIndex);
    }

    namespace
    {
        // The registry entry a payload names, or nullptr for anything else.
        const ToolboxEntry* entryForPayload(const std::wstring& text)
        {
            const std::wstring prefix(Toolbox::kDragPayloadPrefix);
            if (text.compare(0, prefix.size(), prefix) != 0) {
                return nullptr;
            }
            std::size_t colon = text.find(L':', prefix.size());
            if (colon == std::wstring::npos) {
                return nullptr;
            }
            std::size_t categoryIndex = 0;
            std::size_t entryIndex = 0;
            try {
                categoryIndex = std::stoull(text.substr(prefix.size(), colon - prefix.size()));
                entryIndex = std::stoull(text.substr(colon + 1));
            } catch (const std::exception&) {
                return nullptr;  // not numbers - foreign text that just happens to start the same way
            }
            return entryAtPath({categoryIndex, entryIndex});
        }
    }

    bool Toolbox::isDragPayload(const std::wstring& text)
    {
        return entryForPayload(text) != nullptr;
    }

    newui::SubView* Toolbox::createFromDragPayload(const std::wstring& text)
    {
        const ToolboxEntry* entry = entryForPayload(text);
        return entry != nullptr && !entry->isComponent() ? entry->factory() : nullptr;
    }

    bool Toolbox::isComponentPayload(const std::wstring& text)
    {
        const ToolboxEntry* entry = entryForPayload(text);
        return entry != nullptr && entry->isComponent();
    }

    newui::Component* Toolbox::createComponentFromDragPayload(const std::wstring& text)
    {
        const ToolboxEntry* entry = entryForPayload(text);
        return entry != nullptr && entry->isComponent() ? entry->componentFactory() : nullptr;
    }

    newui::SyncReturn Toolbox::handleProvideDragText(newui::DropSource& /*sender*/, std::u16string& outText)
    {
        auto path = treeView_->selectedPath();  // TreeView's own mouse-down already selected the pressed row
        if (!path || entryAtPath(*path) == nullptr) {
            return newui::SyncReturn::Ignored;
        }
        outText = newui::fromWide(dragPayloadFor((*path)[0], (*path)[1]));
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn Toolbox::handleTreeDblClick(newui::View& /*sender*/, const newui::Point& /*pt*/,
        std::uint32_t /*btnMask*/, std::uint32_t /*keyMask*/)
    {
        auto path = treeView_->selectedPath();
        if (!path) {
            return newui::SyncReturn::Ignored;
        }

        const ToolboxEntry* entry = entryAtPath(*path);
        if (entry == nullptr) {
            return newui::SyncReturn::Ignored;
        }

        if (entry->isComponent()) {
            newui::Component* component = entry->componentFactory();
            if (component == nullptr) {
                return newui::SyncReturn::Ignored;
            }
            onComponentEntryActivated(*this, component);
            return newui::SyncReturn::Handled;
        }

        newui::SubView* created = entry->factory();
        if (created == nullptr) {
            return newui::SyncReturn::Ignored;
        }

        onEntryActivated(*this, created);
        return newui::SyncReturn::Handled;
    }
}
