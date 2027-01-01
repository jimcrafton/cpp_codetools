#pragma once

#include "../Askpass.h"

#include <git/client.h>

#include <utility>

namespace codetools
{
    // git's or ssh's questions go to `hooks`.
    inline git::ActOptions actOptions(AskpassHooks hooks)
    {
        git::ActOptions options;
        options.env = std::move(hooks.env);
        options.started = std::move(hooks.started);
        options.ended = std::move(hooks.ended);
        options.startedThere = std::move(hooks.startedThere);
        options.ask = std::move(hooks.ask);
        return options;
    }
}
