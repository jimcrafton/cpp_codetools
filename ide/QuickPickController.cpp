#include "QuickPickController.h"

#include "OutputController.h"
#include "QuickPickView.h"

#include <newui/application.h>
#ifdef CPPTOOLS_GUI_AUTOMATION
#include <newui/automation.h>
#endif
#include <newui/frame.h>
#include <newui/popuptool.h>
#include <newui/rootview.h>
#include <newui/runloop.h>

namespace codetools
{
    void QuickPickController::bind(IdeContext& context)
    {
        context_ = &context;
        model_ = createOwned<QuickPickModel>();
        connect(model_->onChanged, [this](newui::Model&) {
            const QuickPickItem* item = model_->selectedItem();
            if (popup_ != nullptr && provider_ != nullptr && model_->touched() && item != nullptr)
            {
                provider_->preview(*item);
            }
            return newui::SyncReturn::Ignored;
        });
    }

    void QuickPickController::shutdown()
    {
        if (context_ != nullptr)
        {
            close(false);
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void QuickPickController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void QuickPickController::open(QuickPickProvider& provider)
    {
        close(false);
        newui::RootView& root = context_->frame->rootView();
        const newui::DisplayMetrics metrics = root.displayMetrics();
        const newui::Rect window = root.localToScreen(newui::Rect(0.0f, 0.0f, root.bounds().size().width, root.bounds().size().height));
        const float edge = kEdge.toPixelsX(metrics);
        const float most = window.width() - 2.0f * edge;
        const float width = kWidth.toPixelsX(metrics) < most ? kWidth.toPixelsX(metrics) : most;
        const float top = kTop.toPixelsY(metrics);
        const float wanted = kChrome.toPixelsY(metrics) + QuickPickList::kRowHeight.toPixelsY(metrics) * static_cast<float>(QuickPickList::kVisibleRows);
        const float room = window.height() - top - edge;
        const newui::Rect at(window.left() + (window.width() - width) * 0.5f, window.top() + top, width, wanted < room ? wanted : room);
        if (at.width() <= 0.0f || at.height() <= kChrome.toPixelsY(metrics))
        {
            context_->status("The window is too small for the list");
            return;
        }
        auto* popup = new newui::PopupTool(context_->frame->frameHandle(), newui::Application::instance().instanceHandle(), at, "quickPickPopup");
        if (!popup->initialize())
        {
            popup->free();
            OutputController::append("the quick pick's window couldn't be made");
            return;
        }
#ifdef CPPTOOLS_GUI_AUTOMATION
        newui::Automation::expose(*popup);
#endif
        model_->reset(provider.placeholder());
        popup_ = popup;
        provider_ = &provider;
        auto* view = new QuickPickView(*model_);
        popup->addChild(view);
        view->setBounds(newui::Rect(0.0f, 0.0f, at.width(), at.height()));
        connections_.emplace_back(view->onPicked.add([this](QuickPickView&) {
            newui::RunLoop::current().post(this, [this]() { close(true); });   // not inside the popup's event
            return newui::SyncReturn::Handled;
        }));
        connections_.emplace_back(view->onCancelled.add([this](QuickPickView&) {
            newui::RunLoop::current().post(this, [this]() { close(false); });
            return newui::SyncReturn::Handled;
        }));
        // A click elsewhere, or another window: it goes by itself.
        connections_.emplace_back(popup->onDismissed.add([this](newui::PopupTool&) {
            newui::RunLoop::current().post(this, [this]() { close(false); });
            return newui::SyncReturn::Ignored;
        }));
        connections_.emplace_back(popup->onFreeing().add([this](newui::Component&) {
            popup_ = nullptr;
            return newui::SyncReturn::Ignored;
        }));
        view->takeFocus();
        provider.start(*model_);
    }

    void QuickPickController::close(bool pick)
    {
        QuickPickProvider* provider = provider_;
        if (provider == nullptr)
        {
            return;
        }
        const QuickPickItem* selected = model_->selectedItem();
        if (pick && selected == nullptr)
        {
            return;   // Enter with nothing to pick
        }
        const QuickPickItem item = pick ? *selected : QuickPickItem();
        provider_ = nullptr;
        newui::PopupTool* popup = popup_;
        popup_ = nullptr;
        connections_.clear();
        if (popup != nullptr)
        {
            popup->dismiss();   // posted; it gives the keyboard back
        }
        if (!pick)
        {
            provider->cancelled();
            provider->ended();
            model_->reset(std::string());
            return;
        }
        newui::RunLoop::current().post(this, [this, provider, item]() {   // once the popup has gone
            provider->picked(item);
            provider->ended();
        });
        model_->reset(std::string());
    }
}
