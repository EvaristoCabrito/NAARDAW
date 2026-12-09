#include "core/rt_check.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace naar::rt {
namespace {

thread_local int tRealtimeDepth = 0;
// Suspende o verificador enquanto um relato está em andamento, para o
// manipulador não disparar a si mesmo.
thread_local bool tReporting = false;

void defaultHandler(Violation v, const char* where) noexcept {
  std::fprintf(stderr, "NAAR: violação da thread de áudio: %s em %s\n", violationName(v),
               where != nullptr ? where : "?");
  std::fflush(stderr);
  std::abort();
}

std::atomic<ViolationHandler> gHandler{&defaultHandler};

}  // namespace

const char* violationName(Violation v) noexcept {
  switch (v) {
    case Violation::Allocation:
      return "alocação";
    case Violation::Deallocation:
      return "liberação de memória";
    case Violation::Lock:
      return "lock";
    case Violation::NotRealtimeThread:
      return "função de áudio fora da thread de áudio";
  }
  return "?";
}

ViolationHandler setViolationHandler(ViolationHandler handler) noexcept {
  return gHandler.exchange(handler != nullptr ? handler : &defaultHandler);
}

bool isRealtimeThread() noexcept {
  return tRealtimeDepth > 0 && !tReporting;
}

void reportViolation(Violation v, const char* where) noexcept {
  if (tReporting) {
    return;
  }
  tReporting = true;
  gHandler.load(std::memory_order_acquire)(v, where);
  tReporting = false;
}

void assertRealtimeThread(const char* where) noexcept {
  if (tRealtimeDepth == 0) {
    reportViolation(Violation::NotRealtimeThread, where);
  }
}

ScopedRealtimeThread::ScopedRealtimeThread() noexcept {
  ++tRealtimeDepth;
}

ScopedRealtimeThread::~ScopedRealtimeThread() {
  --tRealtimeDepth;
}

}  // namespace naar::rt
