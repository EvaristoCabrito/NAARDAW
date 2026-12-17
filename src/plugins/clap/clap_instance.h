#pragma once

// Host CLAP (seção 6): clap_entry, clap_plugin_factory e um clap_host próprio
// por instância.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugins/plugin_instance.h"
#include "plugins/plugin_types.h"

namespace naar::plugins::clap {

std::unique_ptr<IPluginInstance> createInstance(const PluginDescription& description,
                                                std::string* error);

// Carrega o módulo .clap e lê a fábrica: uma descrição por plugin. Se
// instantiate for true, cria cada plugin para ler barramentos e editor.
// Usado pelo naar-scan.exe (processo separado). Thread da interface.
// Se o plugin falhar (exceção estruturada), *crashCode recebe o código.
bool describeModule(const std::string& path, bool instantiate, std::vector<PluginDescription>& out,
                    std::string* error, std::uint32_t* crashCode = nullptr);

}  // namespace naar::plugins::clap
