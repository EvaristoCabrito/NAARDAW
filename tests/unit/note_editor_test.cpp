// Editor de notas e mapa de andamento na interface (etapa 5): a geometria, o
// mouse de verdade numa janela ImGui sem tela, e as ações de clip MIDI e de
// andamento.

#include <doctest/doctest.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "model/edits.h"
#include "model/project.h"
#include "platform/win/paths.h"
#include "headless_gui.h"
#include "render_support.h"
#include "ui/edit_actions.h"
#include "ui/editor_state.h"
#include "ui/note_editor.h"
#include "ui/session.h"
#include "ui/timeline.h"

using naar::Flicks;
using naar::kFlicksPerSecond;
using naartest::HeadlessGui;
namespace model = naar::model;
namespace edits = naar::model::edits;
namespace ui = naar::ui;

namespace {

constexpr Flicks kSecond = kFlicksPerSecond;

struct Fixture {
  naartest::TempFolder dir{"editor-notas"};
  ui::Session s{dir.path(), nullptr, {}, [] { return true; }, {}};
  ui::EditorState e;
  model::Id track = model::kNoId;

  Fixture() {
    s.edit("trilha", [&](model::Transaction& tx) {
      track = edits::addTrack(tx, model::TrackKind::Audio, "Piano", 0);
    });
  }
  const model::Clip& clip() const { return *s.project().clip(e.noteClip); }
};

float rowMiddle(const ui::NoteLayout& l, int key) {
  return l.yOfKey(key) + l.keyHeight * 0.5f;
}

}  // namespace

TEST_CASE("editor de notas: posições na tela, teclas, velocidade, toques e grade") {
  ui::NoteLayout l;
  l.x0 = 100.0f;
  l.y0 = 50.0f;
  l.x1 = 900.0f;
  l.y1 = 650.0f;
  l.viewStart = 0;
  l.pxPerSec = 100.0;
  l.keyHeight = 10.0f;
  l.topKey = 72.0f;
  l.velY0 = 660.0f;
  l.velY1 = 786.0f;
  CHECK(l.xAt(kSecond) == doctest::Approx(200.0f));
  CHECK(l.timeAt(200.0f) == kSecond);
  // x em float: a volta erra menos de um milésimo de pixel.
  CHECK(std::llabs(l.timeAt(l.xAt(3 * kSecond / 7)) - 3 * kSecond / 7) < kSecond / 100000);
  CHECK(l.yOfKey(72) == doctest::Approx(50.0f));
  CHECK(l.keyAt(50.0f) == 72);
  CHECK(l.keyAt(59.9f) == 72);
  CHECK(l.keyAt(60.0f) == 71);
  for (int key = 30; key <= 72; ++key) {
    CHECK(l.keyAt(rowMiddle(l, key)) == key);
  }
  CHECK(l.keyAt(-1000.0f) == 127);
  CHECK(l.keyAt(1e6f) == 0);
  for (const int v : {1, 2, 64, 100, 126, 127}) {
    CHECK(l.velocityAt(l.yOfVelocity(v)) == v);
  }
  CHECK(l.velocityAt(0.0f) == 127);
  CHECK(l.velocityAt(2000.0f) == 1);

  // Clip começando em 1 s com sourceOffset de 0,5 s: a origem das notas é 0,5 s.
  model::Clip c;
  c.kind = model::ClipKind::Midi;
  c.start = kSecond;
  c.sourceOffset = kSecond / 2;
  c.length = 4 * kSecond;
  c.notes = {{1, kSecond, kSecond, 60, 100, 0}, {2, kSecond, kSecond / 2, 60, 90, 0}};
  CHECK(c.origin() == kSecond / 2);
  // A de cima (a última da lista) ganha onde as duas se cobrem.
  const float y60 = rowMiddle(l, 60);
  CHECK(ui::hitNote(l, c, l.xAt(kSecond * 17 / 10), y60, 5.0f).note == 2);
  CHECK(ui::hitNote(l, c, l.xAt(kSecond * 17 / 10), y60, 5.0f).zone == ui::NoteZone::Body);
  CHECK(ui::hitNote(l, c, l.xAt(kSecond * 22 / 10), y60, 5.0f).note == 1);
  CHECK(ui::hitNote(l, c, l.xAt(kSecond * 25 / 10) - 2.0f, y60, 5.0f).zone == ui::NoteZone::End);
  CHECK(ui::hitNote(l, c, l.xAt(kSecond * 25 / 10) + 2.0f, y60, 5.0f).note == model::kNoId);
  CHECK(ui::hitNote(l, c, l.xAt(kSecond * 2), rowMiddle(l, 61), 5.0f).note == model::kNoId);

  // Grade pelo mapa: 120 bpm (1/16 = 0,125 s) e 60 bpm a partir do compasso 2.
  model::TempoMap tempo;
  tempo.points.push_back({2 * kSecond, 60.0, 4, 4});
  CHECK(ui::gridFloor(tempo, kSecond * 3 / 10, 0.25) == kSecond / 4);
  CHECK(ui::gridNearest(tempo, kSecond * 3 / 10, 0.25) == kSecond / 4);
  CHECK(ui::gridNearest(tempo, kSecond * 32 / 100, 0.25) == kSecond * 3 / 8);
  CHECK(ui::gridFloor(tempo, kSecond * 23 / 10, 0.25) == kSecond * 225 / 100);
  CHECK(ui::gridNearest(tempo, kSecond * 24 / 10, 0.25) == kSecond * 25 / 10);
  CHECK(ui::gridFloor(tempo, 2 * kSecond, 1.0 / 3.0) == 2 * kSecond);

  char name[8];
  CHECK(std::strcmp(ui::keyName(60, name), "C4") == 0);
  CHECK(std::strcmp(ui::keyName(61, name), "C#4") == 0);
  CHECK(std::strcmp(ui::keyName(0, name), "C-1") == 0);
  CHECK(std::strcmp(ui::keyName(127, name), "G9") == 0);
}

TEST_CASE(
    "editor de notas com o mouse: desenhar, mover, mudar a duração, velocidade, apagar e "
    "selecionar por área; cada gesto é um passo de desfazer") {
  Fixture f;
  // Quatro compassos a 120 bpm: 8 s.
  const model::Id clip = ui::actions::addMidiClip(f.s, f.e, f.track, kSecond / 3, 4);
  REQUIRE(clip != model::kNoId);
  CHECK(f.e.noteClip == clip);
  CHECK(f.clip().start == 0);
  CHECK(f.clip().length == 8 * kSecond);
  const model::Project empty = f.s.project();

  HeadlessGui gui;
  ui::NoteEditorView view;
  view.setGrid(2);  // 1/16 = 0,125 s
  bool open = true;
  gui.setDraw([&] { view.draw(f.s, f.e, &open); });
  gui.frame();
  gui.frame();
  const ui::NoteLayout l = view.layout();
  REQUIRE(l.x1 > l.x0);
  REQUIRE(l.xAt(8 * kSecond) < l.x1);
  REQUIRE(l.xAt(0) > l.x0);
  REQUIRE(l.yOfKey(62) > l.y0);
  REQUIRE(l.yOfKey(58) + l.keyHeight < l.y1);
  CHECK(f.e.notesFocused);

  // Desenhar: aperta em 0,56 s (começa na célula de 0,5 s) e solta em 1,51 s.
  gui.drag(ImVec2(l.xAt(kSecond * 56 / 100), rowMiddle(l, 60)),
           ImVec2(l.xAt(kSecond * 151 / 100), rowMiddle(l, 60)));
  REQUIRE(f.clip().notes.size() == 1);
  model::MidiNote n = f.clip().notes[0];
  CHECK(n.start == kSecond / 2);
  CHECK(n.length == kSecond);
  CHECK(n.key == 60);
  CHECK(n.velocity == view.newVelocity());
  CHECK(f.e.selectedNotes == std::vector<model::Id>{n.id});

  // Mover: 1,02 s para a direita e duas teclas acima; o começo cai na grade (1,5 s).
  gui.drag(ImVec2(l.xAt(kSecond), rowMiddle(l, 60)),
           ImVec2(l.xAt(kSecond * 202 / 100), rowMiddle(l, 62)));
  n = f.clip().notes[0];
  CHECK(n.start == kSecond * 3 / 2);
  CHECK(n.length == kSecond);
  CHECK(n.key == 62);

  // Duração: a borda direita (2,5 s) vai a 3,01 s e cai em 3 s.
  gui.drag(ImVec2(l.xAt(kSecond * 5 / 2) - 2.0f, rowMiddle(l, 62)),
           ImVec2(l.xAt(kSecond * 301 / 100), rowMiddle(l, 62)));
  n = f.clip().notes[0];
  CHECK(n.start == kSecond * 3 / 2);
  CHECK(n.length == kSecond * 3 / 2);

  // Velocidade: a barra da nota levada à altura de 64.
  const float bar = l.xAt(kSecond * 3 / 2) + 1.0f;
  gui.drag(ImVec2(bar, l.yOfVelocity(30)), ImVec2(bar, l.yOfVelocity(64)));
  CHECK(f.clip().notes[0].velocity == 64);

  // Segunda nota (clique sem arrastar: uma célula da grade) e apagar com o botão direito.
  gui.drag(ImVec2(l.xAt(kSecond * 41 / 10), rowMiddle(l, 55)),
           ImVec2(l.xAt(kSecond * 41 / 10), rowMiddle(l, 55)));
  REQUIRE(f.clip().notes.size() == 2);
  const model::MidiNote second = f.clip().notes[1];
  CHECK(second.start == 4 * kSecond);
  CHECK(second.length == kSecond / 8);
  CHECK(second.key == 55);
  gui.drag(ImVec2(l.xAt(kSecond * 401 / 100), rowMiddle(l, 55)),
           ImVec2(l.xAt(kSecond * 401 / 100), rowMiddle(l, 55)), 1);
  REQUIRE(f.clip().notes.size() == 1);
  CHECK(f.clip().notes[0].key == 62);
  CHECK(f.e.selectedNotes.empty());  // a apagada saiu da seleção

  // De novo a segunda; Shift + arrastar no vazio escolhe as duas; Delete apaga.
  gui.drag(ImVec2(l.xAt(kSecond * 41 / 10), rowMiddle(l, 55)),
           ImVec2(l.xAt(kSecond * 41 / 10), rowMiddle(l, 55)));
  REQUIRE(f.clip().notes.size() == 2);
  f.e.selectedNotes.clear();
  gui.key(ImGuiMod_Shift, true);
  gui.drag(ImVec2(l.xAt(kSecond / 10), rowMiddle(l, 66)),
           ImVec2(l.xAt(kSecond * 6), rowMiddle(l, 50)));
  gui.key(ImGuiMod_Shift, false);
  CHECK(f.e.selectedNotes.size() == 2);
  REQUIRE(f.e.notesFocused);
  ui::actions::deleteSelection(f.s, f.e);
  CHECK(f.clip().notes.empty());
  CHECK(f.e.selectedNotes.empty());
  // O clip continua lá: o apagar foi das notas.
  CHECK(f.s.project().clip(clip) != nullptr);

  // Desenhar, mover, duração, velocidade, desenhar, apagar, desenhar, apagar: 8 passos.
  for (int i = 0; i < 8; ++i) {
    REQUIRE(f.s.undo());
  }
  CHECK(f.s.project() == empty);
}

TEST_CASE("editor de notas: quantizar e selecionar tudo valem para as notas com a janela em foco") {
  Fixture f;
  const model::Id clip = ui::actions::addMidiClip(f.s, f.e, f.track, 0, 2);
  REQUIRE(clip != model::kNoId);
  f.s.edit("notas", [&](model::Transaction& tx) {
    edits::addNote(tx, clip, {model::kNoId, kSecond * 26 / 100, kSecond / 4, 60, 100, 0});
    edits::addNote(tx, clip, {model::kNoId, kSecond * 63 / 100, kSecond / 4, 64, 100, 0});
  });
  f.e.notesFocused = true;
  ui::actions::selectAll(f.s, f.e);
  CHECK(f.e.selectedNotes.size() == 2);
  // A seleção de clips não muda.
  CHECK(f.e.selectedClips == std::vector<model::Id>{clip});
  f.e.selectedNotes.resize(1);
  ui::actions::quantizeNotes(f.s, f.e, 0.5);  // só a primeira, à colcheia (0,25 s)
  CHECK(f.clip().notes[0].start == kSecond / 4);
  CHECK(f.clip().notes[1].start == kSecond * 63 / 100);
  f.e.selectedNotes.clear();
  ui::actions::quantizeNotes(f.s, f.e, 0.5);  // nenhuma escolhida: todas
  CHECK(f.clip().notes[1].start == kSecond * 3 / 4);

  // Sem foco, selecionar tudo volta a ser dos clips.
  f.e.notesFocused = false;
  ui::actions::selectAll(f.s, f.e);
  CHECK(f.e.selectedClips == std::vector<model::Id>{clip});
  // Apagar o clip fecha o editor de notas.
  ui::actions::deleteSelection(f.s, f.e);
  CHECK(f.e.noteClip == model::kNoId);
  CHECK(f.e.selectedNotes.empty());
}

TEST_CASE(
    "mapa de andamento na interface: ponto novo no compasso sob o mouse; as notas ficam nos "
    "compassos e o áudio fica no lugar") {
  Fixture f;
  // Clip MIDI no compasso 3 (4 s a 120 bpm), clicando no meio dele.
  const model::Id clip = ui::actions::addMidiClip(f.s, f.e, f.track, kSecond * 5, 1);
  REQUIRE(clip != model::kNoId);
  CHECK(f.clip().start == 4 * kSecond);
  CHECK(f.clip().length == 2 * kSecond);
  f.s.edit("nota", [&](model::Transaction& tx) {
    edits::addNote(tx, clip, {model::kNoId, kSecond / 2, kSecond / 2, 60, 100, 0});
  });
  // Andamento novo pedido no meio do compasso 2: o ponto vai para o começo dele (2 s).
  ui::actions::setTempoAt(f.s, kSecond * 3, 60.0, 3, 4);
  const model::TempoMap& tempo = f.s.project().settings.tempo;
  REQUIRE(tempo.points.size() == 2);
  CHECK(tempo.points[1].time == 2 * kSecond);
  CHECK(tempo.points[1].bpm == 60.0);
  CHECK(tempo.points[1].numerator == 3);
  // O clip estava no compasso 3 (semínima 8): continua lá, agora a 60 bpm em 3/4.
  std::int64_t bar = -1;
  CHECK(tempo.barStartQuarters(f.clip().start, &bar) == doctest::Approx(7.0));
  CHECK(tempo.quartersAt(f.clip().start) == doctest::Approx(8.0));
  CHECK(f.clip().start == 6 * kSecond);
  CHECK(f.clip().length == 4 * kSecond);
  CHECK(f.clip().notes[0].start == kSecond);
  CHECK(f.clip().notes[0].length == kSecond);
  // De novo no mesmo compasso: muda o ponto que já existe, sem criar outro.
  ui::actions::setTempoAt(f.s, kSecond * 2, 90.0, 3, 4);
  CHECK(f.s.project().settings.tempo.points.size() == 2);
  CHECK(f.s.project().settings.tempo.points[1].bpm == 90.0);
  REQUIRE(f.s.undo());
  REQUIRE(f.s.undo());
  CHECK(f.clip().start == 4 * kSecond);
  CHECK(f.s.project().settings.tempo.points.size() == 1);
}

TEST_CASE(
    "timeline com clip MIDI e mapa de andamento: desenha, e dois cliques no clip abrem o editor "
    "de notas") {
  Fixture f;
  const model::Id clip = ui::actions::addMidiClip(f.s, f.e, f.track, 0, 4);
  REQUIRE(clip != model::kNoId);
  f.s.edit("notas", [&](model::Transaction& tx) {
    for (int i = 0; i < 8; ++i) {
      edits::addNote(tx, clip, {model::kNoId, kSecond * i / 2, kSecond / 4, 60 + i, 100, 0});
    }
  });
  ui::actions::setTempoAt(f.s, 2 * kSecond, 90.0, 3, 4);
  f.e.noteClip = model::kNoId;
  f.e.selectedClips.clear();

  HeadlessGui gui;
  ui::TimelineView timeline;
  bool open = true;
  gui.setDraw([&] { timeline.draw(f.s, f.e, &open); });
  gui.frame();
  gui.frame();
  // Um ponto no meio do clip, achado pela própria timeline.
  const model::Clip& c = *f.s.project().clip(clip);
  const Flicks middle = (c.start + c.end()) / 2;
  ImVec2 at(-1.0f, -1.0f);
  for (float y = 0.0f; y < 700.0f && at.x < 0.0f; y += 2.0f) {
    for (float x = 0.0f; x < 1000.0f; x += 2.0f) {
      Flicks t = 0;
      model::Id tr = model::kNoId;
      if (timeline.hitTest(ImVec2(x, y), &t, &tr) && tr == f.track &&
          std::llabs(t - middle) < kSecond / 4) {
        at = ImVec2(x, y + 20.0f);  // abaixo do título do clip
        break;
      }
    }
  }
  REQUIRE(at.x >= 0.0f);
  gui.move(at.x, at.y);
  gui.button(0, true);
  gui.button(0, false);
  CHECK(f.e.selectedClips == std::vector<model::Id>{clip});
  CHECK(f.e.noteClip == model::kNoId);
  gui.button(0, true);
  gui.button(0, false);
  CHECK(f.e.noteClip == clip);
  CHECK(f.e.showNotes);
  // Nada mudou no projeto (só a seleção).
  CHECK(f.s.project().clip(clip)->notes.size() == 8);
}

TEST_CASE("editor de notas com o mouse (etapa 9): a faixa de expressão desenha e apaga a da nota") {
  Fixture f;
  const model::Id clip = ui::actions::addMidiClip(f.s, f.e, f.track, kSecond / 3, 4);
  REQUIRE(clip != model::kNoId);
  model::Id note = model::kNoId;
  f.s.edit("nota", [&](model::Transaction& tx) {
    note = edits::addNote(tx, clip, {model::kNoId, kSecond / 2, 2 * kSecond, 60, 100, 0, {}});
  });
  const model::Project before = f.s.project();

  HeadlessGui gui;
  ui::NoteEditorView view;
  view.setLane(static_cast<int>(naar::NoteExpression::Pressure));
  bool open = true;
  gui.setDraw([&] { view.draw(f.s, f.e, &open); });
  gui.frame();
  gui.frame();
  const ui::NoteLayout l = view.layout();
  REQUIRE(l.velY1 > l.velY0);
  // A faixa vai de 0 (embaixo) a 1 (em cima) na pressão; a volta é exata.
  constexpr auto kP = naar::NoteExpression::Pressure;
  CHECK(l.yOfExpression(kP, 0.0) == doctest::Approx(l.velY1));
  CHECK(l.yOfExpression(kP, 1.0) == doctest::Approx(l.velY0));
  CHECK(l.expressionAt(kP, l.yOfExpression(kP, 0.3)) == doctest::Approx(0.3).epsilon(1e-6));
  // A afinação tem o neutro no meio.
  constexpr auto kT = naar::NoteExpression::Tuning;
  CHECK(l.yOfExpression(kT, 0.0) == doctest::Approx((l.velY0 + l.velY1) / 2.0f));

  // Arrastar de 1 s (pressão 0,25) a 2 s (0,75) sobre a nota: um ponto por
  // posição do mouse (o arrasto passa por 7), nos tempos contados do início
  // da nota, subindo.
  gui.drag(ImVec2(l.xAt(kSecond), l.yOfExpression(kP, 0.25)),
           ImVec2(l.xAt(2 * kSecond), l.yOfExpression(kP, 0.75)));
  const std::vector<model::NoteExpressionPoint>& x = f.clip().notes.at(0).expression;
  REQUIRE(x.size() == 7);
  const double perPixel = static_cast<double>(kSecond) / l.pxPerSec;
  const Flicks firstError = x.front().time - kSecond / 2;
  const Flicks lastError = x.back().time - 3 * kSecond / 2;
  CHECK(std::fabs(static_cast<double>(firstError)) <= 1.5 * perPixel);
  CHECK(x.front().value == doctest::Approx(0.25).epsilon(0.02));
  CHECK(std::fabs(static_cast<double>(lastError)) <= 1.5 * perPixel);
  CHECK(x.back().value == doctest::Approx(0.75).epsilon(0.02));
  for (std::size_t i = 1; i < x.size(); ++i) {
    CHECK(x[i].kind == kP);
    CHECK(x[i].time > x[i - 1].time);
    CHECK(x[i].value > x[i - 1].value);
  }

  // Botão direito sobre a nota apaga a pressão dela.
  gui.drag(ImVec2(l.xAt(kSecond * 3 / 2), l.yOfExpression(kP, 0.5)),
           ImVec2(l.xAt(kSecond * 3 / 2), l.yOfExpression(kP, 0.5)), 1);
  CHECK(f.clip().notes.at(0).expression.empty());
  CHECK(f.clip().notes.at(0).id == note);
  REQUIRE(f.s.undo());
  REQUIRE(f.s.undo());
  CHECK(f.s.project() == before);
}
