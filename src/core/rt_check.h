#pragma once

// Verificador da thread de áudio (seção 13).
//
// A thread de áudio (e os workers de áudio) entram em ScopedRealtimeThread
// enquanto executam o grafo. Dentro desse escopo, em builds Debug
// (NAAR_RT_CHECK=1):
//   - operator new/delete (substituídos em rt_check_new.cpp) reportam
//     Violation::Allocation / Violation::Deallocation;
//   - naar::Mutex (core/mutex.h) reporta Violation::Lock;
//   - a plataforma PODE instalar ganchos extras (ex.: malloc da CRT).
// Funções que só podem rodar na thread de áudio começam com NAAR_AUDIO_THREAD;
// em Debug ele reporta Violation::NotRealtimeThread se chamado fora do escopo.
//
// Em Release tudo isso vira nada: o custo é zero.

#include <cstdint>

#ifndef NAAR_RT_CHECK
#define NAAR_RT_CHECK 0
#endif

namespace naar::rt {

enum class Violation : std::uint8_t {
  Allocation,
  Deallocation,
  Lock,
  NotRealtimeThread,
};

const char* violationName(Violation v) noexcept;

// O manipulador NÃO DEVE alocar nem travar. Recebe o nome da função quando
// conhecido (pode ser nullptr).
using ViolationHandler = void (*)(Violation, const char* where) noexcept;

// Troca o manipulador e devolve o anterior. nullptr restaura o padrão
// (mensagem em stderr e std::abort).
ViolationHandler setViolationHandler(ViolationHandler handler) noexcept;

// Verdadeiro se a thread atual está dentro de ScopedRealtimeThread e o
// verificador não está suspenso por um relato em andamento.
bool isRealtimeThread() noexcept;

void reportViolation(Violation v, const char* where) noexcept;

void assertRealtimeThread(const char* where) noexcept;

class ScopedRealtimeThread {
 public:
  ScopedRealtimeThread() noexcept;
  ~ScopedRealtimeThread();
  ScopedRealtimeThread(const ScopedRealtimeThread&) = delete;
  ScopedRealtimeThread& operator=(const ScopedRealtimeThread&) = delete;
};

}  // namespace naar::rt

#if NAAR_RT_CHECK
#define NAAR_AUDIO_THREAD ::naar::rt::assertRealtimeThread(__func__)
#else
#define NAAR_AUDIO_THREAD ((void)0)
#endif
