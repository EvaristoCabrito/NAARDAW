#pragma once

// Editor de notas (etapa 5): o clip MIDI aberto, com um piano à esquerda, as
// notas na grade do mapa de andamento e a faixa de velocidade embaixo.
//
// - Clicar e arrastar no vazio desenha uma nota (do tamanho da grade ou até
//   onde o mouse soltar); Shift + arrastar no vazio seleciona por área.
// - Arrastar uma nota move as escolhidas no tempo e na altura; a borda
//   direita muda a duração. Alt solta da grade.
// - Botão direito numa nota apaga; Delete apaga as escolhidas (atalho de
//   apagar com a janela em foco).
// - Arrastar a barra de velocidade de uma nota muda a dela (ou a de todas as
//   escolhidas, se ela estiver entre elas).
// - Quantizar leva o começo das escolhidas (ou de todas) à grade.
// - A faixa de baixo mostra a velocidade ou um tipo de expressão por nota
//   (etapa 9): arrastar sobre uma nota desenha os pontos dela; botão direito
//   apaga os desse tipo.
// Cada arrasto é um só passo de desfazer, gravado ao soltar o mouse.

#include <imgui.h>

#include <cstdint>
#include <vector>

#include "model/project.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

// Grades do editor, em semínimas.
struct NoteGridChoice {
  const char* name;
  double quarters;
};
inline constexpr NoteGridChoice kNoteGrids[] = {
    {"1/4", 1.0},
    {"1/8", 0.5},
    {"1/16", 0.25},
    {"1/32", 0.125},
    {"1/8 tercina", 1.0 / 3.0},
    {"1/16 tercina", 1.0 / 6.0},
};

// Geometria da área das notas, sem ImGui (os testes usam direto).
struct NoteLayout {
  float x0 = 0.0f;  // área das notas na tela
  float y0 = 0.0f;
  float x1 = 0.0f;
  float y1 = 0.0f;
  Flicks viewStart = 0;  // instante (da timeline) na borda esquerda
  double pxPerSec = 200.0;
  float keyHeight = 12.0f;
  float topKey = 84.0f;  // tecla (fracionária) na borda de cima
  float velY0 = 0.0f;    // faixa de velocidade (mesmas x das notas)
  float velY1 = 0.0f;

  float xAt(Flicks t) const;
  Flicks timeAt(float x) const;
  float yOfKey(int key) const;  // topo da linha da tecla
  int keyAt(float y) const;     // 0..127
  float yOfVelocity(int velocity) const;
  int velocityAt(float y) const;  // 1..127
  // Faixa de expressão (a mesma área da de velocidade), na faixa do tipo.
  float yOfExpression(NoteExpression kind, double value) const;
  double expressionAt(NoteExpression kind, float y) const;
};

enum class NoteZone : std::uint8_t { None, Body, End };
struct NoteHit {
  model::Id note = model::kNoId;
  NoteZone zone = NoteZone::None;
};
// Nota do clip sob o ponto (a de cima, se houver mais de uma). A borda
// direita, até `edge` pixels, é a zona de duração.
NoteHit hitNote(const NoteLayout& layout, const model::Clip& clip, float x, float y, float edge);

// Grade em semínimas do mapa de andamento: o começo da célula que contém t e
// o ponto da grade mais perto de t.
Flicks gridFloor(const model::TempoMap& tempo, Flicks t, double gridQuarters);
Flicks gridNearest(const model::TempoMap& tempo, Flicks t, double gridQuarters);

// Nome da tecla ("C4" = 60, dó central).
const char* keyName(int key, char (&buffer)[8]);

class NoteEditorView {
 public:
  void draw(Session& s, EditorState& e, bool* open);

  NoteLayout& layout() { return layout_; }
  double grid() const { return kNoteGrids[gridIndex_].quarters; }
  void setGrid(int index) { gridIndex_ = index; }
  int newVelocity() const { return velocity_; }
  // Faixa de baixo: -1 velocidade; senão o NoteExpression (o combo "Faixa").
  void setLane(int lane) { lane_ = lane; }

 private:
  enum class Drag : std::uint8_t {
    None,
    Pending,
    Draw,
    Move,
    Resize,
    Velocity,
    Expression,
    Marquee
  };

  void fit(const model::Project& p, const model::Clip& c);
  void drawToolbar(Session& s, EditorState& e);
  void drawKeys(ImDrawList* dl, float keysX0);
  void drawNotes(Session& s, EditorState& e, const model::Clip& c, ImDrawList* dl);
  void drawVelocity(EditorState& e, const model::Clip& c, ImDrawList* dl);
  void handleNotes(Session& s, EditorState& e, const model::Clip& c);
  void handleVelocity(Session& s, EditorState& e, const model::Clip& c);
  void drawExpression(EditorState& e, const model::Clip& c, ImDrawList* dl);
  void handleExpression(Session& s, EditorState& e, const model::Clip& c);
  void finish(Session& s, EditorState& e, const model::Clip& c);
  Flicks snapNearest(const Session& s, Flicks t) const;
  Flicks snapFloor(const Session& s, Flicks t) const;
  Flicks gridStep(const Session& s, Flicks at) const;

  NoteLayout layout_;
  int gridIndex_ = 2;  // 1/16
  int velocity_ = 100;
  model::Id fitted_ = model::kNoId;  // clip para o qual a vista foi ajustada

  Drag drag_ = Drag::None;
  ImVec2 pressPos_{};
  model::Id pressNote_ = model::kNoId;
  NoteZone pressZone_ = NoteZone::None;
  bool pressCtrl_ = false;
  // Prévia do arrasto.
  Flicks dragTime_ = 0;  // Move/Resize: delta; Draw: fim
  int dragKey_ = 0;      // Move: delta de tecla
  Flicks drawStart_ = 0;
  int drawKey_ = 60;
  int dragVelocity_ = 100;
  // Faixa de baixo: -1 velocidade; senão o NoteExpression mostrado.
  int lane_ = -1;
  std::vector<model::NoteExpressionPoint> drawn_;  // desenho em curso, em pressNote_
};

}  // namespace naar::ui
