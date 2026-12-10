#include "platform/win/rt_check_win.h"

#include "core/rt_check.h"

#if NAAR_RT_CHECK

#include <windows.h>
#include <crtdbg.h>

#include <cstring>

namespace naar::platform {
namespace {

constexpr DWORD kRealtimeViolationException = 0xE0AA0003;

// Estático: o relatório de falha (crash.cpp) lê a mensagem pelo argumento da
// exceção e a grava ao lado do minidump.
char gMessage[256];

void onViolation(rt::Violation violation, const char* where) noexcept {
  strcpy_s(gMessage, "NAAR: violação da thread de áudio: ");
  strncat_s(gMessage, rt::violationName(violation), _TRUNCATE);
  strncat_s(gMessage, " em ", _TRUNCATE);
  strncat_s(gMessage, where != nullptr ? where : "?", _TRUNCATE);
  strncat_s(gMessage, "\n", _TRUNCATE);
  OutputDebugStringA(gMessage);
  if (IsDebuggerPresent()) {
    __debugbreak();
    return;
  }
  const ULONG_PTR args[1] = {reinterpret_cast<ULONG_PTR>(gMessage)};
  RaiseException(kRealtimeViolationException, EXCEPTION_NONCONTINUABLE, 1, args);
}

int __cdecl allocHook(int allocType, void*, size_t, int blockType, long, const unsigned char*,
                      int) {
  if (blockType == _CRT_BLOCK || !rt::isRealtimeThread()) {
    return TRUE;
  }
  rt::reportViolation(
      allocType == _HOOK_FREE ? rt::Violation::Deallocation : rt::Violation::Allocation,
      "CRT malloc/free");
  return TRUE;
}

}  // namespace

void installRealtimeChecks() {
  rt::setViolationHandler(&onViolation);
  _CrtSetAllocHook(&allocHook);
}

}  // namespace naar::platform

#else

namespace naar::platform {
void installRealtimeChecks() {}
}  // namespace naar::platform

#endif
