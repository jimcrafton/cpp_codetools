#include "DocumentSettings.h"

#include <newui/reflection.h>

namespace CodeToolsVsix
{
    void DocumentSettings::registerReflection()
    {
        using namespace newui::reflection;
        if (classinfo(typeid(DocumentSettings)) != nullptr) {
            return;
        }
        // No base class: Properties lists only the document's own settings, not Model's.
        ClassBuilder<DocumentSettings> builder;
        builder.clazz()
            .constructor<>()
            .property("title", Scope::Public, &DocumentSettings::title, &DocumentSettings::setTitle);
        ReflectionRegistry::registerClass(builder);
    }

    void DocumentSettings::setTitle(std::string title)
    {
        if (title == title_) {
            return;
        }
        title_ = std::move(title);
        onChanged(*this);
    }
}
