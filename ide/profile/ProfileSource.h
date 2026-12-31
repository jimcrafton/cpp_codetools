#pragma once

#include <profile/profile.h>

namespace codetools
{
    enum class SourceState
    {
        Same,
        Changed,   // since it was compiled: a line may be another one now
        Missing,   // not on this computer
        Unknown    // the PDB doesn't say what was compiled
    };

    // Reads the file as it is on disk.
    SourceState sourceState(const profile::Profile::SourceFile& file);
}
