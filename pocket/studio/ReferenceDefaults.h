#pragma once
#include "PocketProject.h"

namespace pocket
{
// A generated snapshot keeps the desktop writer independent of Studio's UI.
// The Linux Pocket self-test compares every control against a fresh Studio.
inline std::vector<PocketProject::Control> referenceDefaults()
{
    return {
       #include "ReferenceDefaults.inl"
    };
}
}
