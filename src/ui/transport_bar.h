#pragma once

// Barra de transporte (seção 10): tocar, parar, loop, posição em tempo e em
// compassos, andamento, compasso e carga da CPU do áudio.

#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

struct TransportStatus {
  float audioLoadPercent = 0.0f;  // carga do callback (último bloco medido)
  bool audioRunning = false;
  std::string audioError;
  bool audioWaiting = false;  // o dispositivo caiu; esperando voltar
  bool* musicalKeyboard = nullptr;
  int octave = 4;
  bool video = false;               // o projeto tem vídeo
  std::uint64_t droppedFrames = 0;  // quadros perdidos no preview (seção 10)
};

class TransportBar {
 public:
  void draw(Session& s, EditorState& e, const TransportStatus& status);

 private:
  std::string recordError_;  // por que a última gravação não começou
};

}  // namespace naar::ui
