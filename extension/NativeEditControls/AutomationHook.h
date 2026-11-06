#pragma once
// Lets a build that links newui's automation server see the windows this code creates, without the shared
// sources depending on it. Nothing is installed in a normal build, so expose() does nothing.
#include <newui/rootview.h>

namespace CodeToolsVsix
{
    class AutomationHook
    {
    public:
        using ExposeFn = void (*)(newui::RootView&);

        // Edit thread only.
        static void install(ExposeFn fn) { fn_() = fn; }
        static void expose(newui::RootView& root) { if (fn_() != nullptr) fn_()(root); }

    private:
        static ExposeFn& fn_() { static ExposeFn fn = nullptr; return fn; }
    };
}
