#include "plugins/plugin_types.h"

#include "plugins/plugin_instance.h"
#include "plugins/clap/clap_instance.h"
#include "plugins/vst3/vst3_instance.h"
#if NAAR_WITH_LV2
#include "plugins/lv2/lv2_instance.h"
#endif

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
    case PluginFormat::Ofx:
      return "OFX";
  }
  return "?";
}

const char* formatKey(PluginFormat format) noexcept {
  switch (format) {
    case PluginFormat::Vst3:
      return "vst3";
    case PluginFormat::Clap:
      return "clap";
    case PluginFormat::Vst2:
      return "vst2";
    case PluginFormat::Lv2:
      return "lv2";
    case PluginFormat::Ofx:
      return "ofx";
  }
  return "vst3";
}

bool parseFormatKey(std::string_view key, PluginFormat& out) noexcept {
  if (key == "vst3") {
    out = PluginFormat::Vst3;
  } else if (key == "clap") {
    out = PluginFormat::Clap;
  } else if (key == "vst2") {
    out = PluginFormat::Vst2;
  } else if (key == "lv2") {
    out = PluginFormat::Lv2;
  } else if (key == "ofx") {
    out = PluginFormat::Ofx;
  } else {
    return false;
  }
  return true;
}

std::unique_ptr<IPluginInstance> createPluginInstance(const PluginDescription& description,
                                                      std::string* error) {
  switch (description.format) {
    case PluginFormat::Vst3:
      return vst3::createInstance(description, error);
    case PluginFormat::Clap:
      return clap::createInstance(description, error);
#if NAAR_WITH_LV2
    case PluginFormat::Lv2:
      return lv2::createInstance(description, error);
#endif
    default:
      if (error != nullptr) {
        *error = std::string("Formato ainda não suportado: ") + formatName(description.format);
      }
      return nullptr;
  }
}

}  // namespace naar::plugins
