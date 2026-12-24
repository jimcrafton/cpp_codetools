#include "ScriptHandlersView.h"

#include "ScriptConsoleModel.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/layout.h>
#include <newui/runloop.h>

#include <stdexcept>

namespace codetools
{
    ScriptHandlersView::ScriptHandlersView(ScriptConsoleModel& model) : model_(&model)
    {
        setName("pythonHandlers");
        setVisible(false);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("scripthandlers"));
        if (content == nullptr)
        {
            throw std::runtime_error("ScriptHandlersView: scripthandlers.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        title_ = findView<newui::Label>("pythonHandlersTitle");
        removeAll_ = findView<newui::Button>("pythonHandlersRemoveAll");
        rows_ = findView<newui::SubView>("pythonHandlersRows");
        auto* scroll = findView<newui::ScrollView>("pythonHandlersScroll");
        if (title_ == nullptr || removeAll_ == nullptr || rows_ == nullptr || scroll == nullptr)
        {
            throw std::runtime_error("ScriptHandlersView: scripthandlers.newui lacks a view");
        }
        scroll->vBar()->useFluentStyle(true);
        scroll->hBar()->useFluentStyle(true);
        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(removeAll_->onClick, [this](newui::Control&) {
            if (model_ != nullptr)
            {
                model_->removeHandlers([](const scripting::ScriptHandler&) { return true; });
            }
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void ScriptHandlersView::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        const std::vector<scripting::ScriptHandler> handlers = model_->handlers();
        std::vector<unsigned long long> ids;
        for (const scripting::ScriptHandler& handler : handlers)
        {
            ids.push_back(handler.id);
        }
        if (ids == shown_ && !title_->text().empty())
        {
            return;
        }
        shown_ = ids;
        title_->setText(handlers.empty() ? "No event handlers: codetools.on() adds them" : "Event handlers (codetools.on)");
        removeAll_->setEnabled(!handlers.empty());
        const std::vector<newui::SubView*> old(rows_->childViews().begin(), rows_->childViews().end());
        for (newui::SubView* row : old)
        {
            rows_->removeChild(row);
            row->free();
        }
        for (std::size_t i = 0; i < handlers.size(); ++i)
        {
            const scripting::ScriptHandler& handler = handlers[i];
            auto* row = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("scripthandlerrow"));
            auto* text = row != nullptr ? row->findView<newui::Label>("pythonHandler") : nullptr;
            auto* remove = row != nullptr ? row->findView<newui::Button>("pythonHandlerRemove") : nullptr;
            if (text == nullptr || remove == nullptr)
            {
                throw std::runtime_error("ScriptHandlersView: scripthandlerrow.newui cannot be used");
            }
            text->setText(handler.event + "   " + handler.function + "   " + handler.source());
            text->setName("pythonHandler." + std::to_string(i));
            remove->setName("pythonHandlerRemove." + std::to_string(i));
            rows_->addChild(row);
            connect(remove->onClick, [this, id = handler.id](newui::Control&) {
                // Not here: the button's own row goes.
                newui::RunLoop::current().post(this, [this, id]() {
                    if (model_ != nullptr)
                    {
                        model_->removeHandlers([id](const scripting::ScriptHandler& handler) { return handler.id == id; });
                    }
                });
                return newui::SyncReturn::Handled;
            });
        }
        const float height = kRowHeight * static_cast<float>(handlers.size());
        rows_->setDesiredSize(newui::Size(0.0f, height));
        setDesiredSize(newui::Size(0.0f, kHeaderHeight + (height < kMaxRowsHeight ? height : kMaxRowsHeight)));
        if (parent() != nullptr)
        {
            parent()->updateLayout();
        }
    }
}
