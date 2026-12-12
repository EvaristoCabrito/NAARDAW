#pragma once

// Mixer (seção 10): uma faixa por trilha de áudio e barramento, mais o
// master: inserts, envios, pan, fader com medidor de pico, mudo e solo.

#include <imgui.h>

#include <functional>

#include "model/project.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

class MixerView {
 public:
  void draw(Session& s, EditorState& e, bool* open);

  // Plugin solto (índice da lista do navegador) numa faixa.
  std::function<void(int pluginIndex, model::Id track)> onPluginDrop;

 private:
  void strip(Session& s, EditorState& e, const model::Track& t, bool master);
};

// Medidor vertical estéreo no retângulo [a, b] (escala do fader).
void drawMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const Session::Meter& m);

}  // namespace naar::ui
