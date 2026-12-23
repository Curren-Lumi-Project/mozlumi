#ifndef MOZC_ZENZ_ZENZ_CPU_H_
#define MOZC_ZENZ_ZENZ_CPU_H_

#include <cstdlib>
#include <cstdint>
#if defined(_WIN32) && defined(_M_X64) && !defined(_M_ARM64EC)
#include <intrin.h>
#endif
#if defined(__x86_64__) && defined(__linux__)
#include <cpuid.h>
#endif

namespace mozc::zenz {
// The worker is built with GGML_NATIVE=OFF but still uses these extensions.
// Linux and Windows x64 opt into this gate. An override can disable, never enable, AI.
constexpr bool SupportsZenzInstructions(bool avx2, bool fma, bool f16c,
                                        bool bmi2, bool sse42) {
  return avx2 && fma && f16c && bmi2 && sse42;
}

// CPUID leaf 1 ECX and leaf 7 EBX, plus XCR0 for XMM/YMM context.
constexpr bool SupportsWindowsZenz(uint32_t c, uint32_t b, uint64_t xcr0) {
  return (c & (1u << 27)) && (c & (1u << 28)) && (xcr0 & 6) == 6 &&
         SupportsZenzInstructions(b & (1u << 5), c & (1u << 12),
                                  c & (1u << 29), b & (1u << 8),
                                  c & (1u << 20));
}

inline bool HasZenzCpu() {
#if defined(__x86_64__) && defined(__linux__)
  static const bool supported = [] {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return false;
    return SupportsZenzInstructions(__builtin_cpu_supports("avx2"),
                                    __builtin_cpu_supports("fma"),
                                    c & bit_F16C, __builtin_cpu_supports("bmi2"),
                                    __builtin_cpu_supports("sse4.2"));
  }();
  return supported && std::getenv("MOZLUMI_DISABLE_AI_CPU") == nullptr;
#elif defined(_WIN32) && defined(_M_X64) && !defined(_M_ARM64EC)
  static const bool supported = [] {
    int regs[4];
    __cpuid(regs, 0);
    if (regs[0] < 7) return false;
    __cpuidex(regs, 1, 0);
    const uint32_t c = regs[2];
    if (!(c & (1u << 27))) return false;  // OSXSAVE before XGETBV.
    __cpuidex(regs, 7, 0);
    return SupportsWindowsZenz(c, regs[1], _xgetbv(0));
  }();
  return supported && std::getenv("MOZLUMI_DISABLE_AI_CPU") == nullptr;
#else
  return false;
#endif
}
}  // namespace mozc::zenz
#endif  // MOZC_ZENZ_ZENZ_CPU_H_
