// Gravação MIDI e gravação de automação (etapa 5): notas do teclado viram um
// clip na posição que o músico ouvia; Write, Touch e Latch escrevem a faixa
// enquanto o transporte anda e voltam à curva antiga depois (D-071).

#include <doctest/doctest.h>
#include <windows.h>

#include <chrono>
#include <cmath>
#include <string>
#include <vector>

#include "model/edits.h"
#include "platform/audio_device.h"
#include "render_support.h"
#include "test_support.h"
#include "ui/edit_actions.h"
#include "ui/live_control.h"
#include "ui/session.h"

using namespace naar;
using namespace naartest;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 128;

Flicks seconds(double s) {
  return static_cast<Flicks>(std::llround(s * static_cast<double>(kFlicksPerSecond)));
}

// Uma sessão sem dispositivo: os callbacks vêm do teste.
struct Rig {
  explicit Rig(const std::filesystem::path& dir)
      : s(dir, nullptr, {}, [] { return true; }, {}), out(kBlock) {
    s.prepareAudio(kRate, kBlock, 0);
  }
  ui::Session s;
  StereoBuffers out;

  void pump(int callbacks = 1) {
    for (int k = 0; k < callbacks; ++k) {
      s.engine().process(platform::AudioInputBlock{}, out.ptrs, 2, kBlock);
      s.tick();
    }
  }
  Flicks at() const { return s.position(); }
  void pumpTo(Flicks t) {
    for (int guard = 0; at() < t; ++guard) {
      REQUIRE(guard < 1000000);
      pump();
    }
  }
};

const model::AutomationLane* laneOf(const ui::Session& s, model::Id track,
                                    model::AutomationTargetKind kind) {
  const model::Track* t = s.project().findTrack(track);
  for (const model::AutomationLane& l : t->automation) {
    if (l.target.kind == kind) {
      return &l;
    }
  }
  return nullptr;
}

double valueAt(const ui::Session& s, model::Id track, model::AutomationTargetKind kind,
               double sec) {
  const model::AutomationLane* l = laneOf(s, track, kind);
  REQUIRE(l != nullptr);
  return model::automationValue(l->points, seconds(sec));
}

bool held(ui::Session& s, model::Id track) {
  audio::CompiledGraph* g = s.engine().currentGraph();
  const audio::Node* n = g != nullptr ? g->findNode(track) : nullptr;
  REQUIRE(n != nullptr);
  REQUIRE(n->volumeLane >= 0);
  return n->lanes[static_cast<std::size_t>(n->volumeLane)].held;
}

// Trilha com volume fixo em `fixed` (normalizado) e uma faixa de volume
// plana em 0,5 de 0 a 20 s, no modo pedido.
model::Id volumeTrack(ui::Session& s, model::AutomationMode mode, double fixed) {
  model::Id t = model::kNoId;
  s.edit("trilha", [&](model::Transaction& tx) {
    t = model::edits::addTrack(tx, model::TrackKind::Audio, "Voz", 0);
    tx.track(t)->volumeDb = model::normalizedToVolume(fixed);
    const model::AutomationTarget target{model::AutomationTargetKind::Volume, model::kNoId, 0, {}};
    const model::Id lane = model::edits::ensureLane(tx, t, target);
    model::edits::setLanePoints(
        tx, t, lane,
        {{0, 0.5, model::CurveShape::Linear}, {seconds(20), 0.5, model::CurveShape::Linear}});
    model::edits::setLaneMode(tx, t, lane, mode);
  });
  return t;
}

constexpr auto kVolume = model::AutomationTargetKind::Volume;

}  // namespace

TEST_CASE("gravação MIDI: as notas do teclado viram um clip onde o músico as ouvia") {
  TempDir dir("gravar-midi");
  Rig r(dir.path());
  model::Id t = model::kNoId;
  r.s.edit("trilha", [&](model::Transaction& tx) {
    t = model::edits::addTrack(tx, model::TrackKind::Audio, "Teclado", 0);
  });
  // Armar uma trilha de instrumento escolhe a entrada MIDI; o teclado vai a ela.
  std::string error;
  REQUIRE_MESSAGE(
      r.s.insertPlugin(t, 0, testClapDescription("naar-params"), &error) != model::kNoId, error);
  ui::actions::toggleArm(r.s, t);
  CHECK(r.s.project().findTrack(t)->input == model::TrackInput{model::InputKind::Midi, 0, false});
  r.pump();
  CHECK(r.s.engine().currentGraph()->findNode(t)->receivesKeyboard);
  // A saída leva 64 amostras: a nota tocada agora casava com a timeline de
  // um bloco (o callback anterior) e 64 amostras antes.
  r.s.engine().setOutputLatency(64);
  r.s.locate(0);
  REQUIRE_MESSAGE(r.s.record(&error), error);
  r.pumpTo(seconds(0.5));
  const std::int64_t on = r.s.engine().position();
  r.s.engine().noteOn(60, 100.0f / 127.0f);
  r.pump(30);
  const std::int64_t off = r.s.engine().position();
  r.s.engine().noteOff(60);
  r.pump(10);
  r.s.engine().noteOn(64, 1.0f);  // fica presa: acaba no stop
  r.pumpTo(seconds(1.0));
  r.s.stop();
  CHECK_FALSE(r.s.recording());
  CHECK(r.s.recordStats().midiOverflows == 0);

  REQUIRE(r.s.history().undoName() != nullptr);
  CHECK(*r.s.history().undoName() == "Gravar");
  const model::Track* tr = r.s.project().findTrack(t);
  REQUIRE(tr->clips.size() == 1);
  const model::Clip& c = tr->clips.front();
  CHECK(c.kind == model::ClipKind::Midi);
  CHECK(c.start == 0);
  REQUIRE(c.notes.size() == 2);
  const std::int64_t rate = static_cast<std::int64_t>(kRate);
  const model::MidiNote& a = c.notes[0];
  CHECK(a.key == 60);
  CHECK(a.velocity == 100);
  CHECK(flicksToSamples(a.start, rate) == on - kBlock - 64);
  CHECK(flicksToSamples(a.length, rate) == off - on);
  const model::MidiNote& b = c.notes[1];
  CHECK(b.key == 64);
  CHECK(b.velocity == 127);
  CHECK(c.start + b.end() == c.start + c.length);
  // Desfazer tira o clip num passo só.
  REQUIRE(r.s.undo());
  CHECK(r.s.project().findTrack(t)->clips.empty());
}

TEST_CASE("automação Write: grava do play ao stop o valor do fader, que manda no som") {
  TempDir dir("auto-write");
  Rig r(dir.path());
  const model::Id t = volumeTrack(r.s, model::AutomationMode::Write, 0.7);
  r.pump(2);
  CHECK_FALSE(held(r.s, t));  // parado: toca como Read
  r.s.locate(seconds(1.0));
  r.s.play();
  r.pumpTo(seconds(1.5));
  CHECK(held(r.s, t));
  CHECK(r.s.automationWriting(t, {kVolume, model::kNoId, 0, {}}));
  // Mexer no fader: o motor usa o valor ao vivo, a faixa não toca.
  ui::applyVolume(r.s, t, ui::LiveEdit::Changed, 0.2f);
  r.pumpTo(seconds(2.5));
  ui::applyVolume(r.s, t, ui::LiveEdit::Committed, 0.2f);
  r.pumpTo(seconds(3.0));
  r.s.stop();
  CHECK_FALSE(held(r.s, t));
  REQUIRE(r.s.history().undoName() != nullptr);
  CHECK(*r.s.history().undoName() == "Gravar automação");
  // Antes do play a curva antiga; do play ao primeiro toque o fader fixo;
  // depois o valor tocado até o stop; então a rampa de volta.
  CHECK(valueAt(r.s, t, kVolume, 0.5) == doctest::Approx(0.5));
  CHECK(valueAt(r.s, t, kVolume, 1.2) == doctest::Approx(0.7));
  CHECK(valueAt(r.s, t, kVolume, 2.0) == doctest::Approx(0.2));
  CHECK(valueAt(r.s, t, kVolume, 2.9) == doctest::Approx(0.2));
  CHECK(valueAt(r.s, t, kVolume, 3.0 + 0.1 + 0.05) == doctest::Approx(0.5));
  // Soltar o fader escrevendo não muda o volume fixo da trilha.
  CHECK(model::volumeToNormalized(r.s.project().findTrack(t)->volumeDb) ==
        doctest::Approx(0.7).epsilon(1e-4));
  REQUIRE(r.s.undo());
  CHECK(valueAt(r.s, t, kVolume, 2.0) == doctest::Approx(0.5));
}

TEST_CASE("automação Touch e Latch: escrevem do toque em diante; Touch volta ao soltar") {
  for (const bool latch : {false, true}) {
    CAPTURE(latch);
    TempDir dir(latch ? "auto-latch" : "auto-touch");
    Rig r(dir.path());
    const model::Id t =
        volumeTrack(r.s, latch ? model::AutomationMode::Latch : model::AutomationMode::Touch, 0.7);
    r.s.locate(0);
    r.s.play();
    r.pumpTo(seconds(1.0));
    CHECK_FALSE(held(r.s, t));                       // sem toque: toca a curva
    ui::applyPan(r.s, t, ui::LiveEdit::Held, 0.0f);  // outro alvo: nada muda
    CHECK_FALSE(r.s.automationWriting(t, {kVolume, model::kNoId, 0, {}}));
    ui::applyVolume(r.s, t, ui::LiveEdit::Changed, 0.9f);
    CHECK(held(r.s, t));
    r.pumpTo(seconds(1.5));
    ui::applyVolume(r.s, t, ui::LiveEdit::Held, 0.9f);
    r.pumpTo(seconds(1.6));
    ui::applyVolume(r.s, t, ui::LiveEdit::Committed, 0.9f);
    CHECK(held(r.s, t) == latch);
    r.pumpTo(seconds(3.0));
    r.s.stop();
    CHECK_FALSE(held(r.s, t));
    CHECK(valueAt(r.s, t, kVolume, 0.9) == doctest::Approx(0.5));
    CHECK(valueAt(r.s, t, kVolume, 1.3) == doctest::Approx(0.9));
    if (latch) {
      CHECK(valueAt(r.s, t, kVolume, 2.5) == doctest::Approx(0.9));
      CHECK(valueAt(r.s, t, kVolume, 3.2) == doctest::Approx(0.5));
    } else {
      CHECK(valueAt(r.s, t, kVolume, 1.8) == doctest::Approx(0.5));
      CHECK(valueAt(r.s, t, kVolume, 2.5) == doctest::Approx(0.5));
    }
    CHECK(model::volumeToNormalized(r.s.project().findTrack(t)->volumeDb) ==
          doctest::Approx(0.7).epsilon(1e-4));
  }
}

TEST_CASE("automação Touch de parâmetro: mexer no editor do plugin é o toque, isolado ou não") {
  for (const bool sandboxed : {false, true}) {
    CAPTURE(sandboxed);
    TempDir dir(sandboxed ? "auto-plugin-isolado" : "auto-plugin");
    Rig r(dir.path());
    r.s.setIsolation(std::filesystem::path(NAAR_PLUGHOST_EXE),
                     [](const std::string&) { return false; });
    model::Id t = model::kNoId;
    r.s.edit("trilha", [&](model::Transaction& tx) {
      t = model::edits::addTrack(tx, model::TrackKind::Audio, "Efeito", 0);
    });
    std::string error;
    const model::Id slot = r.s.insertPlugin(t, 0, testClapDescription("naar-params"), &error);
    REQUIRE_MESSAGE(slot != model::kNoId, error);
    const model::AutomationTarget target{model::AutomationTargetKind::PluginParam, slot, 0, {}};
    r.s.edit("faixa", [&](model::Transaction& tx) {
      const model::Id lane = model::edits::ensureLane(tx, t, target);
      model::edits::setLanePoints(
          tx, t, lane,
          {{0, 0.5, model::CurveShape::Linear}, {seconds(20), 0.5, model::CurveShape::Linear}});
      model::edits::setLaneMode(tx, t, lane, model::AutomationMode::Touch);
    });
    if (sandboxed) {
      r.s.setSandboxed(t, slot, true);
    }
    r.pump(4);
    REQUIRE(r.s.instance(slot) != nullptr);
    CHECK(r.s.slotSandboxed(slot) == sandboxed);
    r.s.locate(0);
    r.s.play();
    r.pumpTo(seconds(1.0));
    CHECK_FALSE(r.s.automationWriting(t, target));  // a curva tocando não é toque
    // A trilha dorme em silêncio, mas a curva chegou ao plugin (começa em 1).
    const auto followBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (r.s.instance(slot)->paramValue(0) != doctest::Approx(0.5) &&
           std::chrono::steady_clock::now() < followBy) {
      r.pump();
      Sleep(2);
    }
    CHECK(r.s.instance(slot)->paramValue(0) == doctest::Approx(0.5));

    // O editor (no plughost, se isolado) é achado pela classe da janela.
    r.s.openEditor(slot);
    REQUIRE(r.s.editorOpen(slot));
    HWND editor = nullptr;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (editor == nullptr && std::chrono::steady_clock::now() < deadline) {
      // As janelas de cima, uma a uma; o editor é filho de uma delas.
      for (HWND top = FindWindowExW(nullptr, nullptr, nullptr, nullptr);
           top != nullptr && editor == nullptr;
           top = FindWindowExW(nullptr, top, nullptr, nullptr)) {
        editor = FindWindowExW(top, nullptr, L"NaarTestClapEditor", nullptr);
      }
      Sleep(10);
    }
    REQUIRE(editor != nullptr);
    const Flicks touched = r.at();
    RECT rc;
    GetClientRect(editor, &rc);
    const LPARAM x = MAKELPARAM(rc.right / 4, 5);
    SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, x);
    SendMessageW(editor, WM_LBUTTONUP, 0, x);
    // A trilha dormia em silêncio: o pedido do plugin a acorda e a edição
    // chega ao host no bloco seguinte (isolado, pelo Idle do plughost).
    const auto touchBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!r.s.automationWriting(t, target) && std::chrono::steady_clock::now() < touchBy) {
      r.pump();
      Sleep(2);
    }
    REQUIRE(r.s.automationWriting(t, target));
    const Flicks written = r.at();
    r.pumpTo(written + seconds(0.3));
    // Sem mexer por um instante: solto.
    Sleep(500);
    r.pump();
    CHECK_FALSE(r.s.automationWriting(t, target));
    const Flicks released = r.at();
    r.pumpTo(released + seconds(1.0));
    r.s.closeEditor(slot);
    r.s.stop();
    const model::Track* tr = r.s.project().findTrack(t);
    REQUIRE(tr->automation.size() == 1);
    const auto& pts = tr->automation.front().points;

    CHECK(model::automationValue(pts, touched - seconds(0.1)) == doctest::Approx(0.5));
    CHECK(model::automationValue(pts, written + seconds(0.2)) ==
          doctest::Approx(0.25).epsilon(0.01));
    CHECK(model::automationValue(pts, released + seconds(0.2)) == doctest::Approx(0.5));
  }
}