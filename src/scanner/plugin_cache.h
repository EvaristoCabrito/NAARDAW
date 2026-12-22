#pragma once

// Cache de plugins em %LOCALAPPDATA%\NAAR\plugins.json (seção 6).
// Chave de cada módulo: caminho + tamanho + data do binário. Módulo com a
// mesma chave não é varrido de novo.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "ofx/host.h"
#include "plugins/plugin_types.h"

namespace naar::scanner {

enum class ModuleStatus : std::uint8_t {
  Ok,
  Failed,   // carregou mas não tem plugin utilizável, ou a DLL não abriu
  Blocked,  // travou ou caiu na varredura: lista de bloqueio
};

const char* statusName(ModuleStatus status) noexcept;

struct ModuleEntry {
  plugins::PluginFormat format = plugins::PluginFormat::Vst3;
  std::string path;  // UTF-8; pacote .vst3 ou arquivo
  std::uint64_t size = 0;
  std::uint64_t writeTime = 0;
  ModuleStatus status = ModuleStatus::Ok;
  std::string reason;  // motivo da falha ou do bloqueio
  std::string source;  // "moduleinfo" ou "scan"
  std::vector<plugins::PluginDescription> plugins;
  std::vector<ofx::PluginInfo> effects;  // OFX: os efeitos do binário
};

struct PluginCache {
  // 2 (etapa 9): o contexto geral do OFX, com as entradas. 3 (etapa 9): os
  // plugins de 32 bits, que antes falhavam, são lidos pelo naar-scan32.exe.
  // Um cache de formato anterior é descartado e tudo é varrido de novo.
  static constexpr int kFormatVersion = 3;
  std::vector<ModuleEntry> modules;

  const ModuleEntry* find(std::string_view path) const;
  ModuleEntry* find(std::string_view path);
  // Insere ou substitui pelo caminho.
  void put(ModuleEntry entry);
  void remove(std::string_view path);
};

// JSON <-> cache. parseCache devolve false se o texto não for um cache válido.
std::string serializeCache(const PluginCache& cache);
bool parseCache(std::string_view json, PluginCache& out);

bool loadCache(const std::filesystem::path& file, PluginCache& out);
bool saveCache(const std::filesystem::path& file, const PluginCache& cache);

// Uma lista de descrições em JSON: a saída do naar-scan.exe.
std::string serializeDescriptions(const std::vector<plugins::PluginDescription>& list,
                                  std::string_view error);
bool parseDescriptions(std::string_view json, std::vector<plugins::PluginDescription>& out,
                       std::string* error);
// O mesmo para um binário OFX: os efeitos com os parâmetros de cada contexto.
std::string serializeEffects(const std::vector<ofx::PluginInfo>& list, std::string_view error);
bool parseEffects(std::string_view json, std::vector<ofx::PluginInfo>& out, std::string* error);

// Lê Contents/Resources/moduleinfo.json de um pacote VST3 sem carregar a DLL.
// Devolve false se o arquivo não existir ou for inválido.
bool readModuleInfo(const std::filesystem::path& bundle,
                    std::vector<plugins::PluginDescription>& out);
bool parseModuleInfo(std::string_view json, const std::string& modulePath,
                     std::vector<plugins::PluginDescription>& out);

}  // namespace naar::scanner
