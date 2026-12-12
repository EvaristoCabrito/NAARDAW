#pragma once

// Estado da edição compartilhado pelos painéis (timeline, mixer, inspetor,
// navegador): seleção, área de transferência, grade e ripple.

#include <algorithm>
#include <string>
#include <vector>

#include "model/edits.h"
#include "model/project.h"

namespace naar::ui {

// Nomes das cargas de arrastar e soltar do ImGui.
inline constexpr const char* kDragMedia = "NAAR_MEDIA";    // model::Id
inline constexpr const char* kDragFile = "NAAR_FILE";      // caminho UTF-8 (sem '\0')
inline constexpr const char* kDragPlugin = "NAAR_PLUGIN";  // índice na lista de plugins

struct EditorState {
  std::vector<model::Id> selectedClips;
  model::Id selectedTrack = model::kNoId;
  model::edits::Clipboard clipboard;
  bool snap = true;
  bool ripple = false;
  bool followPlayhead = true;
  // Faixa de automação em edição na timeline (kNoId: nenhuma).
  model::Id autoTrack = model::kNoId;
  model::AutomationTarget autoTarget;
  std::string status;  // última mensagem para a barra de status

  bool isSelected(model::Id clip) const {
    return std::find(selectedClips.begin(), selectedClips.end(), clip) != selectedClips.end();
  }
  void select(model::Id clip, bool add) {
    if (!add) {
      selectedClips.clear();
    }
    if (!isSelected(clip)) {
      selectedClips.push_back(clip);
    }
  }
  void toggle(model::Id clip) {
    const auto it = std::find(selectedClips.begin(), selectedClips.end(), clip);
    if (it == selectedClips.end()) {
      selectedClips.push_back(clip);
    } else {
      selectedClips.erase(it);
    }
  }
  // Tira da seleção o que não existe mais (depois de apagar ou desfazer).
  void prune(const model::Project& project) {
    std::erase_if(selectedClips, [&](model::Id id) { return project.clip(id) == nullptr; });
    if (selectedTrack != model::kNoId && project.findTrack(selectedTrack) == nullptr) {
      selectedTrack = model::kNoId;
    }
    if (autoTrack != model::kNoId && project.findTrack(autoTrack) == nullptr) {
      autoTrack = model::kNoId;
    }
  }
};

// "1:23.456" (minutos, segundos, milissegundos).
std::string formatTime(Flicks t);
// "12.3.240" (compasso, tempo, tique de 1/960 de semínima), a partir de 1.
std::string formatBars(const model::TempoMap& tempo, Flicks t);
// "-6.0 dB" ou "-inf dB".
std::string formatDb(float db);

// Grade da timeline: tamanho do passo em semínimas para o zoom dado
// (pixels por segundo), e o instante mais próximo da grade.
double gridQuarters(const model::TempoMap& tempo, Flicks around, double pixelsPerSecond);
Flicks snapToGrid(const model::TempoMap& tempo, Flicks t, double pixelsPerSecond);

}  // namespace naar::ui
