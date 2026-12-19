#pragma once

// Timeline (seção 10): régua, trilhas de áudio e barramentos, clips com forma
// de onda, fades por alça, automação, cursor e loop. Desenhada com
// ImDrawList, só a parte visível.

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <vector>

#include "model/project.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

class TimelineView {
 public:
  void draw(Session& s, EditorState& e, bool* open);

  void zoom(double factor, Flicks around);
  void zoomAroundCursor(Session& s, double factor) { zoom(factor, s.position()); }
  void showTime(Flicks t);
  double pixelsPerSecond() const { return pxPerSec_; }

  // Para soltar arquivos do Explorer: instante e trilha sob o ponto (em
  // coordenadas do ImGui). false se o ponto está fora das trilhas.
  bool hitTest(ImVec2 point, Flicks* time, model::Id* track) const;

  // Plugin solto (índice da lista do navegador) no cabeçalho de uma trilha.
  std::function<void(int pluginIndex, model::Id track)> onPluginDrop;

 private:
  enum class Zone : std::uint8_t { None, Body, TrimStart, TrimEnd, FadeIn, FadeOut };
  enum class DragKind : std::uint8_t {
    None,
    Pending,
    Move,
    TrimStart,
    TrimEnd,
    FadeIn,
    FadeOut,
    Marquee,
    Point,
    Scroll
  };
  struct Row {
    model::Id track = model::kNoId;
    float y = 0.0f;      // topo, em coordenadas de tela
    bool clips = true;   // trilha com clips (áudio ou vídeo)
    bool video = false;  // trilha de vídeo (acima das de áudio)
  };
  struct Hit {
    model::Id clip = model::kNoId;
    model::Id track = model::kNoId;
    Zone zone = Zone::None;
  };

  float xAt(Flicks t) const;
  Flicks timeAt(float x) const;
  Flicks snap(const Session& s, const EditorState& e, Flicks t) const;
  int rowAt(float y) const;
  Hit hitClip(const Session& s, ImVec2 p) const;
  // Posição da trilha entre as do mesmo tipo de clip (áudio ou vídeo); -1 nas
  // outras. Mover para outra trilha anda nessa ordem (edits::moveClips).
  int laneIndex(const model::Project& p, model::Id track) const;

  void drawToolbar(Session& s, EditorState& e);
  void drawRuler(Session& s, EditorState& e, ImDrawList* dl);
  void drawGrid(Session& s, ImDrawList* dl);
  void drawHeaders(Session& s, EditorState& e);
  void drawClips(Session& s, EditorState& e, ImDrawList* dl);
  void drawClip(Session& s, EditorState& e, ImDrawList* dl, const model::Clip& c, float rowY,
                Flicks start, Flicks length, bool ghost);
  void drawWaveform(Session& s, ImDrawList* dl, const model::Clip& c, ImVec2 a, ImVec2 b,
                    Flicks start);
  void drawMidi(ImDrawList* dl, const model::Clip& c, ImVec2 a, ImVec2 b, Flicks start);
  void drawThumbnails(Session& s, ImDrawList* dl, const model::Clip& c, ImVec2 a, ImVec2 b,
                      Flicks start);
  void drawAutomation(Session& s, const EditorState& e, ImDrawList* dl);
  void drawScrollbar(Session& s);
  void handleLanes(Session& s, EditorState& e);
  void handleAutomation(Session& s, EditorState& e, const Row& row);
  void finishDrag(Session& s, EditorState& e);
  void handleDrop(Session& s, EditorState& e);
  void clipMenu(Session& s, EditorState& e);
  void laneMenu(Session& s, EditorState& e);
  void wheel(Session& s);

  // Vista.
  double pxPerSec_ = 60.0;
  double viewStart_ = 0.0;  // segundos
  float trackHeight_ = 72.0f;
  float scrollY_ = 0.0f;

  // Geometria do último quadro.
  ImVec2 lanesMin_{};
  ImVec2 lanesMax_{};
  float headerWidth_ = 0.0f;
  float rulerHeight_ = 0.0f;
  std::vector<Row> rows_;

  // Arrasto.
  DragKind drag_ = DragKind::None;
  Zone pressZone_ = Zone::None;
  ImVec2 pressPos_{};
  model::Id pressClip_ = model::kNoId;
  model::Id pressTrack_ = model::kNoId;
  bool pressCtrl_ = false;
  Flicks dragDelta_ = 0;
  int dragTrackDelta_ = 0;
  Flicks fadeLength_ = 0;

  // Régua.
  bool rulerLoopDrag_ = false;
  Flicks loopFrom_ = 0;

  // Automação: pontos em edição e o ponto arrastado (alvo em EditorState).
  std::vector<model::AutomationPoint> autoPoints_;
  int autoPoint_ = -1;

  // Andamento: ponto em edição (-1: novo em tempoTime_) e os valores.
  void tempoPopup(Session& s);
  int tempoIndex_ = -1;
  Flicks tempoTime_ = 0;
  double tempoBpm_ = 120.0;
  int tempoNum_ = 4;
  int tempoDen_ = 4;
  bool openTempo_ = false;

  // Menu de contexto e renomear.
  model::Id menuClip_ = model::kNoId;
  model::Id menuTrack_ = model::kNoId;  // trilha e instante do menu da área vazia
  Flicks menuTime_ = 0;
  model::Id renameTrack_ = model::kNoId;
  char renameBuf_[128] = {};
};

}  // namespace naar::ui
