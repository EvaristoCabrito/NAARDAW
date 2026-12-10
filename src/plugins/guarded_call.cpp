#include "plugins/guarded_call.h"

#if defined(_WIN32)
#include <windows.h>
#include <malloc.h>
#endif

namespace naar::plugins {

#if defined(_WIN32)

namespace {

int filter(unsigned long code, std::uint32_t* out) noexcept {
  // O ponto de parada do depurador segue adiante: só falhas reais param aqui.
  if (code == EXCEPTION_BREAKPOINT || code == EXCEPTION_SINGLE_STEP) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (out != nullptr) {
    *out = static_cast<std::uint32_t>(code);
  }
  return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

bool callGuarded(void (*fn)(void*), void* context, std::uint32_t* exceptionCode) noexcept {
  // Esta função não pode ter objetos com destrutor (regra do __try).
  __try {
    fn(context);
    return true;
  } __except (filter(GetExceptionCode(), exceptionCode)) {
    if (exceptionCode != nullptr && *exceptionCode == EXCEPTION_STACK_OVERFLOW) {
      _resetstkoflw();
    }
    return false;
  }
}

#else

bool callGuarded(void (*fn)(void*), void* context, std::uint32_t*) noexcept {
  fn(context);
  return true;
}

#endif

}  // namespace naar::plugins
