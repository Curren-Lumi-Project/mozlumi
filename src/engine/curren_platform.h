// Copyright 2026 Curren Lumi Project
// Licensed under the same terms as Mozc.

#ifndef MOZC_ENGINE_CURREN_PLATFORM_H_
#define MOZC_ENGINE_CURREN_PLATFORM_H_

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

// Keep request encoding and the corresponding desktop ranking paths in
// sync. Windows on ARM (including ARM64EC) uses the legacy transport.
#if (defined(__APPLE__) && !TARGET_OS_IPHONE) || \
    (defined(_WIN32) && defined(_M_X64) && !defined(_M_ARM64EC)) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
#define MOZLUMI_CURREN_DESKTOP 1
#else
#define MOZLUMI_CURREN_DESKTOP 0
#endif

#endif  // MOZC_ENGINE_CURREN_PLATFORM_H_
