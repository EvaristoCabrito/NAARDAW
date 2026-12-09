#include "platform/win/rt_check_win.h"

#include "core/rt_check.h"

#if NAAR_RT_CHECK

#include <windows.h>
#include <crtdbg.h>

#include <cstring>

namespace naar::platform {
namespace {

constexpr DWORD kRealtimeViolationException = 0xE0AA0003;

void onViolation(rt::Violation violation, const char* where) noexcept {
  char message[256] = "NAAR: violação da thread de áudio: ";
  strncat_s(message, rt::violationName(violation), _TRUNCATE);
  strncat_s(message, " em ", _TRUNCATE);
  strncat_s(message, where != nullptr ? where : "?", _TRUNCATE);
  strncat_s(message, "\n", _TRUNCATE);
  OutputDebugStringA(message);
  if (IsDebuggerPresent()) {
    __debugbreak();
    return;
  }
  RaiseException(kRealtimeViolationException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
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
