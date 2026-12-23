#ifndef MOZC_ZENZ_ZENZ_CPU_H_
#define MOZC_ZENZ_ZENZ_CPU_H_

#include <cstdlib>
#if defined(__x86_64__) && defined(__linux__)
#include <cpuid.h>
#endif

namespace mozc::zenz {
// The worker is built with GGML_NATIVE=OFF but still uses these extensions.
// Only Linux opts into this gate. An override can disable, never enable, AI.
constexpr bool SupportsZenzInstructions(bool avx2, bool fma, bool f16c,
                                        bool bmi2, bool sse42) {
  return avx2 && fma && f16c && bmi2 && sse42;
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
#else
  return false;
#endif
}
}  // namespace mozc::zenz
#endif  // MOZC_ZENZ_ZENZ_CPU_H_
