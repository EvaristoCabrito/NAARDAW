#pragma once

// Inspetor do clip de vídeo e do gerador (etapa 8, seções 7, 8 e 10):
// opacidade, transformação, recorte, mistura, cadeia de efeitos OFX,
// transição de entrada e os parâmetros de cada plugin com controles
// genéricos. Parâmetros animáveis ganham quadros-chave no cursor, gravados
// como faixas de automação do clip.

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "model/project.h"
#include "ofx/host.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

class VideoInspector {
 public:
  void draw(Session& s, EditorState& e, const model::Clip& clip,
            const std::vector<ofx::PluginInfo>& effects);
  // "+ Gerador" de uma trilha de vídeo: clip de 5 s no cursor.
  void generatorButton(Session& s, EditorState& e, model::Id track,
                       const std::vector<ofx::PluginInfo>& effects);

 private:
  struct Open {
    model::OfxSlot made;  // o slot do modelo quando o editor foi feito
    std::unique_ptr<ofx::Editor> editor;
    std::string error;
  };
  using Context = video::EffectHost::Context;

  void layoutSection(Session& s, EditorState& e, const model::Clip& c);
  void effectsSection(Session& s, const model::Clip& c,
                      const std::vector<ofx::PluginInfo>& effects);
  void transitionSection(Session& s, const model::Clip& c,
                         const std::vector<ofx::PluginInfo>& effects);
  // Contexto geral: a trilha de cada entrada extra do efeito.
  void inputsUi(Session& s, const model::Clip& c, const model::OfxSlot& fx,
                const std::vector<ofx::PluginInfo>& effects);
  void slotParams(Session& s, const model::Clip& c, const model::OfxSlot& slot, Context context,
                  const std::vector<ofx::PluginInfo>& effects);
  Open& editorFor(Session& s, const model::Clip& c, const model::OfxSlot& slot, Context context);
  void commitParam(Session& s, const model::Clip& c, const model::OfxSlot& slot, Open& open,
                   const ofx::ParamInfo& info, const video::ParamSetting& value);
  bool pluginMenu(const char* id, Context context, const std::vector<ofx::PluginInfo>& effects,
                  model::OfxSlot* out);
  // Controle de quadros-chave do alvo (componentes 0..dims-1). value: o valor
  // de cada componente agora (no alcance do controle).
  void keyframes(Session& s, const model::Clip& c, model::AutomationTarget target, int dims,
                 const ofx::ParamInfo* info, const std::vector<double>& value);

  std::map<model::Id, Open> open_;  // por slot
  model::Id openClip_ = model::kNoId;
  // Controle sendo arrastado: o valor dele até soltar.
  unsigned liveId_ = 0;
  std::vector<double> liveValues_;
  std::array<char, 64> search_{};
};

}  // namespace naar::ui
