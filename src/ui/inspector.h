#pragma once

// Inspetor (seção 10): propriedades do clip ou da trilha selecionada:
// ganho, fades, volume, pan, saída, inserts, envios e automação.

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "model/project.h"
#include "plugins/plugin_instance.h"
#include "ofx/host.h"
#include "ui/editor_state.h"
#include "ui/session.h"
#include "ui/video_inspector.h"

namespace naar::ui {

class InspectorView {
 public:
  // effects: plugins OFX da varredura (efeitos, geradores e transições).
  void draw(Session& s, EditorState& e, const std::vector<plugins::PluginDescription>& plugins,
            const std::vector<ofx::PluginInfo>& effects, bool* open);
  // Overlays OFX do clip de vídeo selecionado sobre o preview (etapa 9).
  void videoOverlay(Session& s, const EditorState& e, float x, float y, float w, float h);

  // Pede para inserir o plugin na trilha (no fim da cadeia).
  std::function<void(const plugins::PluginDescription&, model::Id track)> onInsertPlugin;
  std::function<void(int pluginIndex, model::Id track)> onPluginDrop;
  // "Aprender controlador" abriu: o áudio e as entradas MIDI precisam estar ligados.
  std::function<void()> onLearnStart;
  // A janela de aprender está aberta (a interface redesenha para mostrar o CC).
  bool learning() const { return learning_; }

 private:
  void clipPanel(Session& s, EditorState& e, const std::vector<ofx::PluginInfo>& effects);
  void trackPanel(Session& s, EditorState& e,
                  const std::vector<plugins::PluginDescription>& plugins,
                  const std::vector<ofx::PluginInfo>& effects);
  void inputPanel(Session& s, const model::Track& t);
  void insertsPanel(Session& s, const model::Track& t,
                    const std::vector<plugins::PluginDescription>& plugins);
  void sendsPanel(Session& s, const model::Track& t);
  void automationPanel(Session& s, EditorState& e, const model::Track& t);
  void midiPanel(Session& s, const model::Track& t);
  void learnPopup(Session& s, const model::Track& t);
  void polyModPanel(Session& s, const model::Track& t);
  // Janelas do editor genérico abertas (plugins sem interface própria).
  void genericWindows(Session& s);
  bool genericOpen(model::Id slot) const;
  void toggleGeneric(model::Id slot, const std::string& name);

  std::array<char, 128> name_{};
  model::Id nameTrack_ = model::kNoId;
  std::array<char, 64> pluginSearch_{};
  std::array<char, 64> paramSearch_{};

  // "Aprender controlador": parâmetro escolhido (ou o último mexido no
  // editor) e o primeiro CC que chegar depois de abrir.
  struct Learn {
    model::Id slot = model::kNoId;
    std::uint32_t param = 0;
    bool hasParam = false;
    std::uint32_t controllerMark = 0;  // Engine::lastController() ao abrir
    int channel = -1;
    int controller = -1;
    bool anyChannel = true;
  };
  Learn learn_;
  std::vector<std::pair<model::Id, std::uint64_t>> editMarks_;  // lastEdit() por slot
  std::array<char, 64> learnSearch_{};
  bool learning_ = false;
  // Profundidade da modulação por nota sendo arrastada (vale ao soltar).
  model::Id depthSlot_ = model::kNoId;
  std::size_t depthIndex_ = 0;
  float depth_ = 0.0f;
  VideoInspector video_;
  std::vector<std::pair<model::Id, std::string>> generic_;  // slot e nome
};

}  // namespace naar::ui
