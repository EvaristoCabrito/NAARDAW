#include "platform/win/crash.h"

#include <windows.h>
#include <dbghelp.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <system_error>

namespace naar::platform {
namespace {

constexpr DWORD kAbortException = 0xE0AA0001;
constexpr DWORD kCrtException = 0xE0AA0002;

// Preparado na instalação: na falha nada é alocado.
wchar_t gDumpDir[MAX_PATH] = {};
volatile LONG gWriting = 0;

constexpr DWORD kRealtimeViolationException = 0xE0AA0003;

// Relatório de texto ao lado do dump (mesmo nome, .txt): código, mensagem do
// verificador da thread de áudio (se houver) e a pilha com símbolos. O
// processo vai terminar: aqui já se pode alocar.
void writeReport(const wchar_t* dumpPath, EXCEPTION_POINTERS* info) {
  wchar_t path[MAX_PATH + 64];
  swprintf(path, sizeof(path) / sizeof(path[0]), L"%s.txt", dumpPath);
  FILE* out = nullptr;
  if (_wfopen_s(&out, path, L"wb") != 0 || out == nullptr) {
    return;
  }
  const EXCEPTION_RECORD* record = info != nullptr ? info->ExceptionRecord : nullptr;
  if (record != nullptr) {
    std::fprintf(out, "Exceção 0x%08lX em %p\n", record->ExceptionCode, record->ExceptionAddress);
    if (record->ExceptionCode == kRealtimeViolationException && record->NumberParameters >= 1) {
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      std::fprintf(out, "%s", reinterpret_cast<const char*>(record->ExceptionInformation[0]));
    }
  }
  void* frames[48];
  const USHORT count = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
  const HANDLE process = GetCurrentProcess();
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
  const bool symbols = SymInitialize(process, nullptr, TRUE) != FALSE;
  alignas(SYMBOL_INFO) char symbolBuffer[sizeof(SYMBOL_INFO) + 256];
  for (USHORT i = 0; i < count; ++i) {
    const auto address = reinterpret_cast<DWORD64>(frames[i]);
    char module[MAX_PATH] = "?";
    HMODULE handle = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(frames[i]), &handle) != FALSE) {
      GetModuleFileNameA(handle, module, MAX_PATH);
    }
    const char* name = std::strrchr(module, '\\');
    name = name != nullptr ? name + 1 : module;
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(symbolBuffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 displacement = 0;
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD lineDisplacement = 0;
    if (symbols && SymFromAddr(process, address, &displacement, symbol) != FALSE) {
      if (SymGetLineFromAddr64(process, address, &lineDisplacement, &line) != FALSE) {
        std::fprintf(out, "%2u %s!%s+0x%llx (%s:%lu)\n", i, name, symbol->Name, displacement,
                     line.FileName, line.LineNumber);
      } else {
        std::fprintf(out, "%2u %s!%s+0x%llx\n", i, name, symbol->Name, displacement);
      }
    } else {
      std::fprintf(out, "%2u %s+0x%llx\n", i, name, address - reinterpret_cast<DWORD64>(handle));
    }
  }
  if (symbols) {
    SymCleanup(process);
  }
  std::fclose(out);
}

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
  writeReport(path, info);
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
