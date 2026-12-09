#pragma once

// Pausa curta para laços de espera ativa (não chama o sistema).

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace naar {

inline void cpuRelax() noexcept {
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
  _mm_pause();
#elif defined(_M_ARM64) || defined(__aarch64__)
  __asm__ __volatile__("yield");
#endif
}

}  // namespace naar
