// Overlays OFX no preview (etapa 9): o inspetor abre o editor do efeito, o
// overlay do naar-ofx-test aparece sobre o clip, posicionado como o
// compositor põe a camada, e o mouse de verdade (ImGui sem tela) arrasta o
// quadrado; ao soltar, o "centro" muda no projeto.

#include <doctest/doctest.h>
#include <imgui.h>

#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "headless_gui.h"
#include "model/edits.h"
#include "ofx/gl.h"
#include "ofx/host.h"
#include "ofx_support.h"
#include "render_support.h"
#include "ui/editor_state.h"
#include "ui/session.h"
#include "ui/video_inspector.h"
#include "video/video_timeline.h"
#include "video_support.h"

using naar::Flicks;
namespace model = naar::model;
namespace edits = naar::model::edits;
namespace ofx = naar::ofx;
namespace ui = naar::ui;

namespace {

constexpr Flicks kSecond = naar::kFlicksPerSecond;
// Área do quadro do projeto na tela.
constexpr float kX = 40.0f;
constexpr float kY = 60.0f;
constexpr float kW = 480.0f;
constexpr float kH = 270.0f;

model::OfxSlot testSlot(const char* id) {
  model::OfxSlot s;
  s.pluginId = id;
  s.versionMajor = 1;
  s.name = id;
  const std::u8string p = naar::test::ofxTestBinary().u8string();
  s.path.assign(p.begin(), p.end());
  return s;
}

// O ponto (x, y) do quadro canônico do gerador (o do projeto) na tela, com a
// camada posicionada por `layout`.
ImVec2 onScreen(const model::Project& p, const naar::video::Layout& layout, double x, double y) {
  const int w = p.settings.width;
  const int h = p.settings.height;
  const naar::video::Placement place = naar::video::placement(layout, w, h, w, h, w, h);
  double px = 0.0;
  double py = 0.0;
  place.toCanvas(x / w, 1.0 - y / h, &px, &py);
  return {kX + static_cast<float>(px * kW / w), kY + static_cast<float>(py * kH / h)};
}

// O ImGui arredonda o mouse para o pixel da tela: o valor fica a menos de um
// pixel da tela (tol, em pixels do quadro) do alvo.
void checkNear(const model::OfxParamValue* v, double x, double y, double tol) {
  REQUIRE(v != nullptr);
  REQUIRE(v->numbers.size() == 2);
  CHECK(std::abs(v->numbers[0] - x) <= tol);
  CHECK(std::abs(v->numbers[1] - y) <= tol);
}

const model::OfxParamValue* centre(const ui::Session& s, model::Id clip) {
  const model::Clip* c = s.project().clip(clip);
  REQUIRE(c != nullptr);
  REQUIRE(c->video.effects.size() == 1);
  return c->video.effects[0].param("centro");
}

}  // namespace

TEST_CASE("overlay OFX: o quadrado do filtro aparece no preview e o mouse o arrasta (etapa 9)") {
  naartest::TempFolder dir("overlay-ofx");
  ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
  s.setAutoProxies(false);
  s.setGraphics(&naartest::gpu(), naartest::hardwareDecode());
  model::Id clip = model::kNoId;
  REQUIRE(s.edit("gerador e filtro", [&](model::Transaction& tx) {
    const model::Id track = edits::addTrack(tx, model::TrackKind::Video, "V", 0);
    clip = edits::addGeneratorClip(tx, track, 0, 5 * kSecond, testSlot(naar::test::kOfxGenerator));
    edits::addOfxEffect(tx, clip, 0, testSlot(naar::test::kOfxFilter));
  }));
  std::vector<ofx::PluginInfo> effects;
  std::string error;
  REQUIRE_MESSAGE(ofx::describeBinary(naar::test::ofxTestBinary(), &effects, &error), error);

  ui::EditorState e;
  e.select(clip, false);
  ui::VideoInspector inspector;
  naartest::HeadlessGui gui;
  gui.setDraw([&] {
    ImGui::SetNextWindowPos(ImVec2(560.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(440.0f, 700.0f));
    ImGui::Begin("Inspetor");
    if (const model::Clip* c = s.project().clip(clip)) {
      inspector.draw(s, e, *c, effects);
    }
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(540.0f, 400.0f));
    ImGui::Begin("Vídeo");
    if (const model::Clip* c = s.project().clip(clip)) {
      inspector.overlay(s, *c, kX, kY, kW, kH);
    }
    ImGui::End();
  });
  gui.frame();
  gui.frame();

  const model::Project& p = s.project();
  naar::video::Layout plain;
  if (!ofx::gl::info().available) {
    // Sem OpenGL o overlay não é desenhado nem recebe o mouse.
    MESSAGE("sem OpenGL 3.0: o overlay não aparece (" << ofx::gl::info().reason << ")");
    gui.drag(onScreen(p, plain, 100.0, 100.0), onScreen(p, plain, 300.0, 200.0));
    CHECK(centre(s, clip) == nullptr);
    return;
  }

  // O quadrado começa no padrão (100, 100): arrasta até (300, 200).
  gui.drag(onScreen(p, plain, 100.0, 100.0), onScreen(p, plain, 300.0, 200.0));
  // Um pixel da tela são 4 do quadro.
  checkNear(centre(s, clip), 300.0, 200.0, 4.0);
  // Um passo de desfazer.
  REQUIRE(s.undo());
  CHECK(centre(s, clip) == nullptr);
  REQUIRE(s.redo());
  REQUIRE(centre(s, clip) != nullptr);
  gui.frame();

  // Apertar longe do quadrado não pega nada.
  gui.drag(onScreen(p, plain, 900.0, 900.0), onScreen(p, plain, 1000.0, 800.0));
  checkNear(centre(s, clip), 300.0, 200.0, 4.0);

  // Camada reduzida à metade e deslocada: o overlay vai junto com a imagem.
  model::VideoProps layout = s.project().clip(clip)->video;
  layout.scale = 0.5;
  layout.x = 480.0;
  layout.y = -135.0;
  REQUIRE(s.edit("posição", [&](model::Transaction& tx) {
    const model::Id clips[] = {clip};
    edits::setVideoLayout(tx, clips, layout);
  }));
  gui.frame();
  naar::video::Layout placed;
  placed.scale = 0.5;
  placed.x = 480.0;
  placed.y = -135.0;
  gui.drag(onScreen(p, placed, 300.0, 200.0), onScreen(p, placed, 1500.0, 900.0));
  // Na metade do tamanho, um pixel da tela são 8 do quadro.
  checkNear(centre(s, clip), 1500.0, 900.0, 8.0);
}

TEST_CASE("posição da camada: imagem e quadro vão e voltam (etapa 9)") {
  naar::video::Layout l;
  l.scale = 0.5;
  l.x = 200.0;
  l.y = -100.0;
  l.rotation = 90.0;
  // Imagem 4:3 num quadro 16:9 de 1280x720, projeto 1920x1080.
  const naar::video::Placement p = naar::video::placement(l, 640, 480, 1280, 720, 1920, 1080);
  // A imagem cabe pela altura (720 / 480 = 1,5) e a escala reduz à metade.
  CHECK(p.sx == doctest::Approx(480.0));
  CHECK(p.sy == doctest::Approx(360.0));
  CHECK(p.cx == doctest::Approx(640.0 + 200.0 * 1280.0 / 1920.0));
  CHECK(p.cy == doctest::Approx(360.0 - 100.0 * 720.0 / 1080.0));
  // Girada 90 graus no sentido horário: o canto de cima à esquerda da imagem
  // fica em cima à direita.
  double x = 0.0;
  double y = 0.0;
  p.toCanvas(0.0, 0.0, &x, &y);
  CHECK(x == doctest::Approx(p.cx + 180.0));
  CHECK(y == doctest::Approx(p.cy - 240.0));
  for (const auto& [u, v] : {std::pair{0.25, 0.75}, std::pair{1.0, 0.0}, std::pair{0.5, 0.5}}) {
    p.toCanvas(u, v, &x, &y);
    double bu = 0.0;
    double bv = 0.0;
    p.toImage(x, y, &bu, &bv);
    CHECK(bu == doctest::Approx(u));
    CHECK(bv == doctest::Approx(v));
  }
}
