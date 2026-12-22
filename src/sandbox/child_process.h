#pragma once

// Processos isolados do NAAR (naar-plughost.exe, naar-ofxhost.exe): o pipe de
// controle, a abertura do processo num job que o encerra se o NAAR fechar ou
// cair, e a espera da conexão.

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace naar::sandbox {

// O pipe de controle do processo isolado com o nome `base`.
inline std::wstring pipeName(const std::wstring& base) {
  return L"\\\\.\\pipe\\" + base;
}

struct Child {
  HANDLE process = nullptr;
  HANDLE pipe = INVALID_HANDLE_VALUE;
  DWORD pid = 0;
};

// Cria o pipe \\.\pipe\<base> (só este processo, uma ponta), abre
// `exe --name <base>` sem janela e espera a conexão, ou a queda, por
// timeoutMs. false e *error se algo falhou; o que foi aberto fica em *child
// para quem chamou fechar.
bool launchChild(const std::filesystem::path& exe, const std::wstring& base, DWORD timeoutMs,
                 Child* child, std::string* error);

// No processo isolado: abre a ponta dele do pipe `base` (FILE_FLAG_OVERLAPPED).
// INVALID_HANDLE_VALUE se não conseguiu.
HANDLE connectToParent(const std::wstring& base);

// O código da exceção que encerrou o processo (>= 0xC0000000), ou 0 se ele
// ainda roda ou saiu normalmente.
std::uint32_t crashExitCode(HANDLE process);

}  // namespace naar::sandbox
