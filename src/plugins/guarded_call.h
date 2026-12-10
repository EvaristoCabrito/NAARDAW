#pragma once

// Chamadas para dentro de plugins envolvidas em __try/__except (seção 13):
// uma falha dentro do plugin é registrada e o plugin é marcado, em vez de
// derrubar o programa. Sem alocação: pode ser usada na thread de áudio.

#include <cstdint>
#include <type_traits>

namespace naar::plugins {

// Chama fn(context). Devolve false se uma exceção estruturada escapou do
// plugin; nesse caso *exceptionCode recebe o código (ex.: 0xC0000005).
bool callGuarded(void (*fn)(void*), void* context, std::uint32_t* exceptionCode) noexcept;

template <typename F>
bool guarded(F&& f, std::uint32_t* exceptionCode) noexcept {
  return callGuarded([](void* p) { (*static_cast<std::remove_reference_t<F>*>(p))(); },
                     static_cast<void*>(&f), exceptionCode);
}

}  // namespace naar::plugins
