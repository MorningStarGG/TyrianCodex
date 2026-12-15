#pragma once

// Set these before the first Windows SDK include, even when a header is
// parsed without the addon's CMake definitions (IntelliSense and tests).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
