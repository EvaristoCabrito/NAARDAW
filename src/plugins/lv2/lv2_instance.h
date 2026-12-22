#pragma once

// Host LV2 (etapa 9, seção 6), via lilv: descoberta, portas, MIDI e tempo por
// átomos, estado e a interface do plugin quando ela é do tipo Windows
// (ui:WindowsUI). Sem ela, o NAAR mostra o editor genérico de parâmetros.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "plugins/plugin_instance.h"
#include "plugins/plugin_types.h"

namespace naar::plugins::lv2 {

// description.path é a pasta do pacote .lv2; description.id, a URI do plugin.
std::unique_ptr<IPluginInstance> createInstance(const PluginDescription& description,
                                                std::string* error);

// Lê o pacote .lv2 (manifest.ttl): uma descrição por plugin. Se instantiate
// for true, cria cada plugin para conferir que ele abre; os que exigem um
// recurso que o NAAR não oferece ficam de fora. Usado pelo naar-scan.exe.
// Se o plugin falhar (exceção estruturada), *crashCode recebe o código.
bool describeBundle(const std::string& path, bool instantiate, std::vector<PluginDescription>& out,
                    std::string* error, std::uint32_t* crashCode = nullptr);

}  // namespace naar::plugins::lv2
