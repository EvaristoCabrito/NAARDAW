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

}  // namespace naar::plugins
