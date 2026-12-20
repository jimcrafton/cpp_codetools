#include "ControllerBindings.h"

#include <newui/reflection.h>
#include <newui/subview.h>

#include <typeindex>

namespace CodeToolsVsix
{
    namespace
    {
        // Every "<object>@<Class>.<method>" listener recorded on one named component.
        void collectOne(newui::Component& component, std::vector<DesignerBinding>& out)
        {
            const std::string& name = component.name();
            const newui::reflection::Class* clazz =
                name.empty() ? nullptr : newui::reflection::classinfo(std::type_index(typeid(component)));
            if (clazz == nullptr)
            {
                return;
            }
            std::vector<const newui::reflection::Delegate*> delegates;
            clazz->allDelegates(delegates);
            for (const newui::reflection::Delegate* delegate : delegates)
            {
                for (const std::string& descriptor : delegate->describedListeners(dynamic_cast<void*>(&component)))
                {
                    if (descriptor.find('@') == std::string::npos)
                    {
                        continue;   // a bare function name: nothing a controller could hold
                    }
                    DesignerBinding entry;
                    entry.viewName = name;
                    entry.binding.viewField = name + "_";   // the controller's member for it
                    entry.binding.delegate = delegate->name();
                    entry.binding.descriptor = descriptor;
                    entry.binding.senderType = delegate->senderSpelling();
                    for (const newui::reflection::Argument& argument : delegate->arguments())
                    {
                        entry.binding.argumentTypes.push_back(argument.spelling);
                    }
                    out.push_back(std::move(entry));
                }
            }
        }

        void collectFrom(newui::View& parent, std::vector<DesignerBinding>& out)
        {
            for (newui::SubView* child : parent.childViews())
            {
                if (child == nullptr)
                {
                    continue;
                }
                collectOne(*child, out);
                collectFrom(*child, out);
            }
        }

        VerifiedBinding resultFor(const DesignerBinding& binding, cpptools::BindingCheck check)
        {
            return { binding.viewName, binding.binding.delegate, binding.binding.descriptor, std::move(check) };
        }
    }

    std::vector<DesignerBinding> collectRecordedBindings(newui::View& root)
    {
        std::vector<DesignerBinding> bindings;
        collectFrom(root, bindings);
        // The root's own controllers/models (the Designer's tray), not views; internal ones are never named by a file.
        for (newui::Component* component : root.components())
        {
            if (!component->isInternal() && dynamic_cast<newui::View*>(component) == nullptr)
            {
                collectOne(*component, bindings);
            }
        }
        return bindings;
    }

    std::vector<VerifiedBinding> verifyBindings(const std::vector<DesignerBinding>& bindings,
                                                const std::string& controllerClass,
                                                const std::string& controllerName,
                                                const std::string& headerText,
                                                const std::vector<std::string>& compileArgs,
                                                std::vector<cpptools::Diagnostic>* diagnostics)
    {
        std::vector<cpptools::RecordedBinding> recorded;
        recorded.reserve(bindings.size());
        for (const DesignerBinding& binding : bindings)
        {
            recorded.push_back(binding.binding);
            recorded.back().controllerName = controllerName;
        }
        const std::vector<cpptools::BindingCheck> checks =
            cpptools::verifyDelegateBindings(headerText, controllerClass, recorded, compileArgs, diagnostics);

        std::vector<VerifiedBinding> results;
        results.reserve(bindings.size());
        for (std::size_t i = 0; i < bindings.size(); ++i)
        {
            results.push_back(resultFor(bindings[i], i < checks.size() ? checks[i] : cpptools::BindingCheck{}));
        }
        return results;
    }

    std::vector<VerifiedBinding> unverifiableBindings(const std::vector<DesignerBinding>& bindings,
                                                      const std::string& reason)
    {
        std::vector<VerifiedBinding> results;
        results.reserve(bindings.size());
        for (const DesignerBinding& binding : bindings)
        {
            results.push_back(resultFor(binding, { cpptools::BindingStatus::CannotVerify, reason }));
        }
        return results;
    }
}
