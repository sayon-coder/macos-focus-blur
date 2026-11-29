#pragma once

// Local builds use this fallback. GitHub Actions replaces these values with
// the exact commit identifier before compiling release executables.
#define FOCUSGLASS_BUILD_TAG L"local"
#define FOCUSGLASS_BUILD_COMMIT L"local"
