// Janela de exportação (etapa 7) numa janela ImGui sem tela: abre, exporta
// pela sessão, mostra o progresso e o resultado, e a sessão volta a editar.

#include <doctest/doctest.h>
#include <imgui.h>

#include <chrono>
#include <filesystem>
#include <string>

#include "model/edits.h"
#include "model/project.h"
#include "platform/win/paths.h"
#include "render_support.h"
#include "ui/editor_state.h"
#include "ui/export_dialog.h"
#include "ui/session.h"

namespace model = naar::model;
namespace edits = naar::model::edits;
namespace ui = naar::ui;

namespace {

struct Gui {
  Gui() {
    ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const std::string font =
        naar::platform::toUtf8((naar::platform::fontsDir() / L"segoeui.ttf").wstring());
    REQUIRE(io.Fonts->AddFontFromFileTTF(font.c_str(), 16.0f) != nullptr);
  }
  ~Gui() { ImGui::DestroyContext(ctx); }
  Gui(const Gui&) = delete;
  Gui& operator=(const Gui&) = delete;
  ImGuiContext* ctx = nullptr;
};

}  // namespace

TEST_CASE("janela de exportação: Enter exporta o WAV, o progresso fecha e a edição volta") {
  naartest::TempFolder dir{"janela-exportacao"};
  ui::Session s{dir.path(), nullptr, {}, [] { return true; }, {}};
  const auto wav = dir.path() / "fonte.wav";
  naartest::writeWavFloat(wav, naartest::sine(48000, 440.0, 48000.0, 0.5f), 48000, 2);
  s.edit("montagem", [&](model::Transaction& tx) {
    const model::Id media = edits::addMedia(tx, naartest::probe(wav));
    const model::Id t = edits::addTrack(tx, model::TrackKind::Audio, "Tom", 0);
    model::Clip c;
    c.media = media;
    c.length = naar::kFlicksPerSecond;
    edits::addClip(tx, t, c);
  });
  std::string error;
  REQUIRE_MESSAGE(s.saveAs(dir.path() / "projeto.naar", &error), error);

  Gui gui;
  ui::EditorState editor;
  ui::ExportDialog dialog;
  // Os popups abertos no fim de cada quadro (só se pergunta dentro de um).
  bool optionsOpen = false;
  bool progressOpen = false;
  const auto frame = [&] {
    ImGui::NewFrame();
    dialog.draw(s, editor);
    optionsOpen = ImGui::IsPopupOpen("Exportar");
    progressOpen = ImGui::IsPopupOpen("Exportando");
    ImGui::Render();
  };
  dialog.open(s);
  dialog.setPreset(naar::render::Preset::AudioWav);
  CHECK(dialog.active());
  CHECK(dialog.file() == dir.path() / "projeto.wav");
  frame();
  frame();
  CHECK(optionsOpen);

  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
  frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
  frame();
  CHECK(s.exporting());
  CHECK_FALSE(optionsOpen);
  // Exportando, a edição e o desfazer ficam bloqueados, e o modelo não muda.
  const std::size_t tracks = s.project().tracks.size();
  CHECK_FALSE(s.edit("durante", [&](model::Transaction& tx) {
    edits::addTrack(tx, model::TrackKind::Audio, "Recusada", 1);
  }));
  CHECK(s.project().tracks.size() == tracks);
  CHECK_FALSE(s.undo());

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (s.exporting() && std::chrono::steady_clock::now() < deadline) {
    s.tick();
    frame();
  }
  REQUIRE_FALSE(s.exporting());
  frame();
  CHECK(progressOpen);
  MESSAGE(dialog.resultText());
  CHECK(dialog.resultText().starts_with("Pronto"));
  CHECK(std::filesystem::exists(dir.path() / "projeto.wav"));
  CHECK_FALSE(std::filesystem::exists(dir.path() / "projeto.wav.parcial"));

  // OK fecha; a sessão edita de novo.
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
  frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
  frame();
  CHECK_FALSE(dialog.active());
  CHECK_FALSE(progressOpen);
  CHECK(s.edit("depois", [&](model::Transaction& tx) {
    edits::addTrack(tx, model::TrackKind::Audio, "Nova", 1);
  }));
  CHECK(s.project().tracks.size() == tracks + 1);
}
