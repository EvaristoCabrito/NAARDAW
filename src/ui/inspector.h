#pragma once

// Inspetor (seção 10): propriedades do clip ou da trilha selecionada:
// ganho, fades, volume, pan, saída, inserts, envios e automação.

#include <array>
#include <functional>
#include <vector>

#include "model/project.h"
#include "plugins/plugin_instance.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

class InspectorView {
 public:
  void draw(Session& s, EditorState& e, const std::vector<plugins::PluginDescription>& plugins,
            bool* open);

  // Pede para inserir o plugin na trilha (no fim da cadeia).
  std::function<void(const plugins::PluginDescription&, model::Id track)> onInsertPlugin;
  std::function<void(int pluginIndex, model::Id track)> onPluginDrop;

 private:
  void clipPanel(Session& s, EditorState& e);
  void trackPanel(Session& s, EditorState& e,
                  const std::vector<plugins::PluginDescription>& plugins);
  void insertsPanel(Session& s, const model::Track& t,
                    const std::vector<plugins::PluginDescription>& plugins);
  void sendsPanel(Session& s, const model::Track& t);
  void automationPanel(Session& s, EditorState& e, const model::Track& t);

  std::array<char, 128> name_{};
  model::Id nameTrack_ = model::kNoId;
  std::array<char, 64> pluginSearch_{};
  std::array<char, 64> paramSearch_{};
};

}  // namespace naar::ui
