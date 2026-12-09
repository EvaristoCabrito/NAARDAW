#include "platform/win/crash.h"

#include <windows.h>
#include <dbghelp.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <system_error>

namespace naar::platform {
namespace {

constexpr DWORD kAbortException = 0xE0AA0001;
constexpr DWORD kCrtException = 0xE0AA0002;

// Preparado na instalação: na falha nada é alocado.
wchar_t gDumpDir[MAX_PATH] = {};
volatile LONG gWriting = 0;

// dbghelp.dll tem carga atrasada (/DELAYLOAD no CMake): só é carregada na
// primeira falha, sem custo na abertura.
void writeDump(EXCEPTION_POINTERS* info) {
  if (InterlockedExchange(&gWriting, 1) != 0) {
    return;  // outra thread já está gravando
  }
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t path[MAX_PATH + 64];
  swprintf(path, sizeof(path) / sizeof(path[0]), L"%s\\naar-%04u%02u%02u-%02u%02u%02u-%lu.dmp",
           gDumpDir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
           GetCurrentProcessId());

  const HANDLE file =
      CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  MINIDUMP_EXCEPTION_INFORMATION exception{};
  exception.ThreadId = GetCurrentThreadId();
  exception.ExceptionPointers = info;
  exception.ClientPointers = FALSE;
  const auto type =
      static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo |
                                 MiniDumpWithUnloadedModules);
  MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type,
                    info != nullptr ? &exception : nullptr, nullptr, nullptr);
  CloseHandle(file);
  OutputDebugStringW(L"NAAR: falha registrada em minidump\n");
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS* info) {
  writeDump(info);
  return EXCEPTION_EXECUTE_HANDLER;  // encerra o processo
}

// abort, parâmetro inválido e chamada virtual pura viram exceção SEH, para o
// dump ter a pilha de quem falhou.
void onAbortSignal(int) {
  RaiseException(kAbortException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
}

void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
  RaiseException(kCrtException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
}

void onPureCall() {
  RaiseException(kCrtException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
}

}  // namespace

void installCrashHandler(const std::filesystem::path& dir) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  wcsncpy_s(gDumpDir, dir.c_str(), _TRUNCATE);
  SetUnhandledExceptionFilter(&onUnhandledException);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  std::signal(SIGABRT, &onAbortSignal);
  _set_invalid_parameter_handler(&onInvalidParameter);
  _set_purecall_handler(&onPureCall);
}

void triggerTestCrash() {
  volatile int* invalid = nullptr;
  *invalid = 1;
  std::abort();
}

}  // namespace naar::platform
