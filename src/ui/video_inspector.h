#pragma once

// Inspetor do clip de vídeo e do gerador (etapa 8, seções 7, 8 e 10):
// opacidade, transformação, recorte, mistura, cadeia de efeitos OFX,
// transição de entrada e os parâmetros de cada plugin com controles
// genéricos. Parâmetros animáveis ganham quadros-chave no cursor, gravados
// como faixas de automação do clip. Etapa 9: os overlays dos efeitos sobre o
// preview, desenhados pelo plugin e editados com o mouse.

#include <d3d11.h>
#include <wrl/client.h>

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
  // Overlays do gerador e dos efeitos do clip sobre o preview (etapa 9), dos
  // editores que o inspetor abriu. x, y, w, h: a área do quadro do projeto
  // na tela. O mouse vai ao overlay de cima; o que ele mudar vira edição do
  // projeto ao soltar.
  void overlay(Session& s, const model::Clip& clip, float x, float y, float w, float h);

 private:
  struct Open {
    model::OfxSlot made;  // o slot do modelo quando o editor foi feito
    std::unique_ptr<ofx::Editor> editor;
    std::string error;
    // Overlay: mostrar ou não, a textura e o tamanho e o quadro desenhados.
    bool showOverlay = true;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> overlayTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> overlaySrv;
    int overlayWidth = 0;
    int overlayHeight = 0;
    double overlayTime = -1.0;
    bool overlayDrawn = false;
    std::string overlayError;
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
  // O editor já tem o que foi gravado: guarda o slot novo para não refazê-lo.
  void keepEditor(Session& s, model::Id clip, model::Id slot, Open& open);
  // Grava o que o overlay mudou (valores fixos ou quadros-chave no cursor).
  void commitOverlay(Session& s, model::Id clip, model::Id slot);
  bool drawOverlay(Session& s, Open& open, double frame, int w, int h);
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
  model::Id penSlot_ = model::kNoId;  // overlay que pegou o mouse
  std::array<float, 2> lastMouse_{};
  std::vector<std::uint8_t> overlayPixels_;
};

}  // namespace naar::ui
