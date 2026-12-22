#include "sandbox/child_process.h"

#include <format>

#include "platform/win/paths.h"

namespace naar::sandbox {

namespace {

// Job que mata os processos isolados se o NAAR fechar ou cair.
HANDLE childJob() {
  static HANDLE job = [] {
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (j != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
      info.BasicLimitInformation.LimitFlags =
          JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
      SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    return j;
  }();
  return job;
}

std::wstring quote(const std::wstring& s) {
  return L"\"" + s + L"\"";
}

}  // namespace

bool launchChild(const std::filesystem::path& exe, const std::wstring& base, DWORD timeoutMs,
                 Child* child, std::string* error) {
  child->pipe =
      CreateNamedPipeW(pipeName(base).c_str(),
                       PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                       1, 1 << 16, 1 << 16, 0, nullptr);
  if (child->pipe == INVALID_HANDLE_VALUE) {
    *error = std::format("não foi possível criar a comunicação com o processo isolado ({})",
                         GetLastError());
    return false;
  }

  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const BOOL connected = ConnectNamedPipe(child->pipe, &ov);
  const DWORD connectError = connected != FALSE ? ERROR_SUCCESS : GetLastError();

  std::wstring cmd = quote(exe.wstring()) + L" --name " + quote(base);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
    *error = std::format("não foi possível abrir {} ({})",
                         platform::toUtf8(exe.filename().wstring()), GetLastError());
    CancelIoEx(child->pipe, &ov);
    CloseHandle(ov.hEvent);
    return false;
  }
  if (HANDLE job = childJob()) {
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  child->process = pi.hProcess;
  child->pid = pi.dwProcessId;

  // Espera o processo se conectar (ou cair antes disso).
  bool ok = connectError == ERROR_PIPE_CONNECTED || connectError == ERROR_SUCCESS;
  if (!ok && connectError == ERROR_IO_PENDING) {
    HANDLE waits[2] = {ov.hEvent, child->process};
    const DWORD r = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
    if (r == WAIT_OBJECT_0) {
      DWORD ignored = 0;
      ok = GetOverlappedResult(child->pipe, &ov, &ignored, FALSE) != FALSE;
    } else {
      CancelIoEx(child->pipe, &ov);
      DWORD ignored = 0;
      GetOverlappedResult(child->pipe, &ov, &ignored, TRUE);
    }
  }
  CloseHandle(ov.hEvent);
  if (!ok) {
    *error = "o processo isolado não se conectou";
    return false;
  }
  return true;
}

HANDLE connectToParent(const std::wstring& base) {
  const std::wstring pipe = pipeName(base);
  HANDLE h = INVALID_HANDLE_VALUE;
  for (int attempt = 0; attempt < 50; ++attempt) {
    h = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED, nullptr);
    if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) {
      break;
    }
    WaitNamedPipeW(pipe.c_str(), 100);
  }
  return h;
}

std::uint32_t crashExitCode(HANDLE process) {
  DWORD code = 0;
  if (process != nullptr && WaitForSingleObject(process, 0) == WAIT_OBJECT_0 &&
      GetExitCodeProcess(process, &code) && code >= 0xC0000000u) {
    return code;
  }
  return 0;
}

}  // namespace naar::sandbox
