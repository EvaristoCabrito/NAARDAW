#pragma once

#include <filesystem>

namespace naar::platform {

// Grava um minidump em `dir` em qualquer falha não tratada (seção 13):
// exceção SEH, std::abort, parâmetro inválido da CRT e chamada virtual pura.
void installCrashHandler(const std::filesystem::path& dir);

// Provoca uma falha de acesso à memória. Usado só pelo teste de integração
// (naar.exe --test-crash) para conferir que o minidump é gravado.
[[noreturn]] void triggerTestCrash();

}  // namespace naar::platform
