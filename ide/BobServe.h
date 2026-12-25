#pragma once

#include <build/bobserve.h>

#include <filesystem>
#include <string>

namespace codetools
{
    class BuildController;

    // How the folder's `bobc --serve` is run: the same for the one the editors talk to (BobLanguageController) and the one
    // that reads classes (BobClassesController).
    struct BobServeSetup
    {
        std::filesystem::path bobc;       // empty: none found
        build::BobServeOptions options;
        std::string looked;               // where, when none was found

        std::string key() const;          // changes when a server must be started again
    };

    BobServeSetup bobServeSetup(BuildController& build);
    // The options for a file that is a uefi or freestanding target's main file; false: `common` goes for it too.
    bool bobServeOptionsFor(BuildController& build, const std::string& path, const build::BobServeOptions& common,
                            build::BobServeOptions& out);
}
