#pragma once

// Arquitetura do binário de um plugin (etapa 9, ponte de 32 bits): lida do
// cabeçalho PE, sem carregar a DLL.

#include <cstdint>
#include <filesystem>

#include "plugins/plugin_types.h"

namespace naar::plugins {

enum class ModuleArch : std::uint8_t { Unknown, X64, X86, Arm64 };

// O campo Machine do cabeçalho PE do arquivo; Unknown se não for um PE.
ModuleArch peArch(const std::filesystem::path& file);

// O binário que o host carrega: num pacote VST3, o de Contents/x86_64-win
// ou, se só houver ele, o de Contents/x86-win; senão, o próprio arquivo.
std::filesystem::path moduleBinary(PluginFormat format, const std::filesystem::path& module);

// O módulo só existe em 32 bits: roda no naar-plughost32.exe.
bool isModule32(PluginFormat format, const std::filesystem::path& module);

// Pasta da ponte de 32 bits (D-111): o naar-scan32.exe e o naar-plughost32.exe
// ficam na subpasta x86 da pasta do naar.exe, com as DLLs x86 da CRT do Visual
// C++, que têm os mesmos nomes das de 64 bits ao lado do naar.exe.
std::filesystem::path bridge32Dir(const std::filesystem::path& exeDir);

}  // namespace naar::plugins
