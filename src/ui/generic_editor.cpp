#include "ui/generic_editor.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace naar::ui {

namespace {

// O texto do plugin no lugar do número do ImGui: '%' vira "%%".
std::string sliderFormat(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    out += c;
    if (c == '%') {
      out += '%';
    }
  }
  return out;
}

}  // namespace

bool genericEditor(plugins::IPluginInstance& plugin) {
  bool changed = false;
  const std::uint32_t count = plugin.paramCount();
  if (count == 0) {
    ImGui::TextDisabled("O plugin não tem parâmetros.");
    return false;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    const plugins::ParamInfo info = plugin.paramInfo(i);
    ImGui::PushID(static_cast<int>(info.id));
    double value = plugin.paramValue(info.id);
    std::string shown = plugin.paramText(info.id, value);
    if (!info.units.empty()) {
      shown += " " + info.units;
    }
    if (info.readOnly) {
      ImGui::LabelText(info.name.c_str(), "%s", shown.c_str());
      ImGui::PopID();
      continue;
    }
    bool edited = false;
    if (info.stepCount == 1) {
      bool on = value >= 0.5;
      if (ImGui::Checkbox(info.name.c_str(), &on)) {
        value = on ? 1.0 : 0.0;
        edited = true;
      }
    } else {
      const double lo = 0.0;
      const double hi = 1.0;
      if (ImGui::SliderScalar(info.name.c_str(), ImGuiDataType_Double, &value, &lo, &hi,
                              sliderFormat(shown).c_str(), ImGuiSliderFlags_AlwaysClamp)) {
        if (info.stepCount > 1) {
          const auto steps = static_cast<double>(info.stepCount);
          value = std::round(value * steps) / steps;
        }
        edited = true;
      }
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
      value = info.defaultValue;
      edited = true;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s\nBotão direito: valor padrão", info.name.c_str());
    }
    if (edited) {
      plugin.setParam(info.id, std::clamp(value, 0.0, 1.0));
      changed = true;
    }
    ImGui::PopID();
  }
  return changed;
}

}  // namespace naar::ui
