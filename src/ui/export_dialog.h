#pragma once

// Janela de exportação (seção 11, Ctrl+E): predefinição, arquivo, intervalo,
// resolução e taxa de quadros, cauda e o que fazer ao terminar; depois, a
// barra de progresso com o tempo restante e o botão de cancelar. Enquanto
// exporta, a janela é modal e a sessão recusa edições.

#include <windows.h>

#include <filesystem>
#include <future>
#include <string>

#include "render/encoders.h"
#include "render/presets.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

class ExportDialog {
 public:
  // Abre a caixa de opções com o arquivo sugerido pelo nome do projeto.
  void open(const Session& session);
  // Caixa de opções ou exportação em curso: os atalhos ficam de fora.
  bool active() const { return showOptions_ || showProgress_; }
  // Dentro de um quadro do ImGui.
  void draw(Session& session, const EditorState& editor);
  // O botão "Escolher..." foi clicado (uma vez por clique): chamar
  // chooseFile() fora do quadro.
  bool takeFileRequest() {
    const bool w = wantFile_;
    wantFile_ = false;
    return w;
  }
  void chooseFile(HWND owner);
  // Troca a predefinição (e a extensão do arquivo sugerido).
  void setPreset(render::Preset p);
  const std::filesystem::path& file() const { return file_; }
  // Texto do fim da exportação ("Pronto em...", cancelada ou o erro).
  const std::string& resultText() const { return result_; }

 private:
  enum class Range : int { Project, Loop, Selection };
  enum class After : int { Nothing, OpenFolder, Play };

  void drawOptions(Session& session, const EditorState& editor);
  void drawProgress(Session& session);
  bool rangeOf(const Session& session, const EditorState& editor, Range range, Flicks* start,
               Flicks* end) const;
  bool presetAvailable(render::Preset p, std::string* why) const;
  void finished(const render::Exporter::Result& r);

  bool showOptions_ = false;
  bool showProgress_ = false;
  bool openPopup_ = false;
  bool wantFile_ = false;
  render::Preset preset_ = render::Preset::WebH264;
  std::filesystem::path file_;
  Range range_ = Range::Project;
  bool projectSize_ = true;
  int width_ = 1920;
  int height_ = 1080;
  int rateIndex_ = 0;  // 0: a do projeto
  float tailSeconds_ = 2.0f;
  int wavBits_ = 1;  // 0: 16, 1: 24, 2: 32f
  After after_ = After::Nothing;
  std::string error_;
  std::string result_;
  std::shared_future<const render::EncoderSupport*> encoders_;
};

}  // namespace naar::ui
