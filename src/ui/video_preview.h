#pragma once

// Painel "Vídeo" (etapa 6, seção 10): o quadro do instante audível, no
// tamanho do painel com a proporção do projeto, e o seletor de qualidade.

#include <cstdint>
#include <functional>

#include "ui/session.h"
#include "video/video_player.h"

namespace naar::ui {

class VideoPreview {
 public:
  // A cada quadro desenhado, com o painel aberto ou não: mantém a sincronia,
  // a leitura antecipada e a contagem de quadros perdidos (seção 9).
  void update(Session& s);
  // overlay: chamado dentro da janela com a área do quadro do projeto na tela
  // (x, y, largura, altura), para os overlays dos efeitos (etapa 9).
  void draw(Session& s, bool* open,
            const std::function<void(float, float, float, float)>& overlay = {});

  const video::VideoPlayer::Picture& picture() const { return picture_; }

 private:
  // Instante (midiClockNow) em que o quadro desenhado agora aparece: o próximo
  // vblank do DWM. Preso à grade do monitor, e não ao momento em que a
  // interface rodou, para o tremor da thread não pular nem repetir quadros.
  std::int64_t nextVblankNs() const;

  video::VideoPlayer::Picture picture_;
};

}  // namespace naar::ui
