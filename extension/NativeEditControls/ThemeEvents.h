#pragma once

#include <newui/delegate.h>

namespace CodeToolsVsix
{
    // Fired on the edit thread after the host's theme (dark/light and the palette) has been applied to newui.
    // Open editors listen, to re-apply the colors they took when they were built.
    class ThemeEvents
    {
    public:
        static ThemeEvents& instance()
        {
            static ThemeEvents events;
            return events;
        }

        typedef newui::Delegate<ThemeEvents> ChangedDelegate;
        ChangedDelegate onChanged;
    };
}
