#pragma once

#include "IdeContext.h"
#include "QuickPickModel.h"

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/displayunit.h>

#include <string>
#include <vector>

namespace newui
{
    class PopupTool;
}

namespace codetools
{
    // What a quick pick picks from. It fills the model from start() on, whenever it has something; nothing after ended().
    class QuickPickProvider
    {
    public:
        virtual ~QuickPickProvider() = default;
        virtual std::string placeholder() const = 0;
        virtual void start(QuickPickModel& model) = 0;
        // The user moved to an item, or typed to it: show it, if that can be done without going there.
        virtual void preview(const QuickPickItem& item) { (void)item; }
        virtual void picked(const QuickPickItem& item) = 0;
        // Escape or a click elsewhere: take a preview back.
        virtual void cancelled() {}
        // The popup is gone, after picked() or cancelled().
        virtual void ended() {}
    };

    // The quick pick: a text box over a list, near the top of the window, for any provider.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class QuickPickController : public newui::Controller
    {
    public:
        static constexpr newui::DisplayValue kWidth{ 680.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kTop{ 60.0f, newui::DisplayUnit::Dip };      // below the window's top
        static constexpr newui::DisplayValue kChrome{ 74.0f, newui::DisplayUnit::Dip };   // the box, the bottom line and the edges
        static constexpr newui::DisplayValue kEdge{ 20.0f, newui::DisplayUnit::Dip };     // at least, to the window's sides

        void bind(IdeContext& context);
        // Opens it for a provider, in place of the one shown. The provider outlives it (another controller of the window).
        void open(QuickPickProvider& provider);
        bool isOpen() const { return popup_ != nullptr; }
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void close(bool pick);

        IdeContext* context_ = nullptr;
        QuickPickModel* model_ = nullptr;        // owned (createOwned)
        QuickPickProvider* provider_ = nullptr;
        newui::PopupTool* popup_ = nullptr;      // frees itself once dismissed
        std::vector<newui::ScopedConnection> connections_;   // to the popup and its view
    };
}
