#pragma once
#include "app/InputRouter.h"
#include "app/AddonLifecycle.h"
#include <cstdint>

namespace Runtime
{
    uintptr_t FocusedGameWindow();
    struct Status
    {
        AddonLifecycle::Status callbacks;
        Input::Stats input;
        double saveMs;
    };
    Status Inspect();
}
