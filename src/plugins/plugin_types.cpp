#include "plugins/plugin_types.h"

#include "plugins/plugin_instance.h"
#include "plugins/vst3/vst3_instance.h"

namespace naar::plugins {

const char* formatName(PluginFormat format) noexcept {
  switch (format) {
    case PluginFormat::Vst3:
      return "VST3";
    case PluginFormat::Clap:
      return "CLAP";
    case PluginFormat::Vst2:
      return "VST2";
    case PluginFormat::Lv2:
      return "LV2";
  }
  return "?";
}

std::unique_ptr<IPluginInstance> createPluginInstance(const PluginDescription& description,
                                                      std::string* error) {
  switch (description.format) {
    case PluginFormat::Vst3:
      return vst3::createInstance(description, error);
    default:
      if (error != nullptr) {
        *error = std::string("Formato ainda não suportado: ") + formatName(description.format);
      }
      return nullptr;
  }
}

}  // namespace naar::plugins
