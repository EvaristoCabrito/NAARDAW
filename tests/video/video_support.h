#pragma once

// Apoio aos testes de vídeo (etapa 6): dispositivo D3D11, mídia gerada pelo
// escritor H.264 do naar-gen-media e leitura do código gravado em cada quadro.

#include <cstdint>
#include <filesystem>
#include <string>

#include "gen_media/video_media.h"
#include "platform/win/d3d11_device.h"
#include "video/frame_cache.h"

namespace naartest {

// Dispositivo único dos testes (hardware, ou WARP sem GPU).
naar::platform::GraphicsDevice& gpu();
// Decodificar pela GPU quando der. NAAR_TESTE_VIDEO_SOFTWARE=1 força o
// software, como no runner do CI.
bool hardwareDecode();

// Vídeo de teste gerado uma vez por versão do gerador em %TEMP% e reusado.
std::filesystem::path testVideo(const std::string& name, const naar::testmedia::VideoSpec& spec);

struct FrameCode {
  std::uint32_t code = 0;  // número do quadro gravado no rodapé
  int center = 0;          // canal vermelho do centro (0..255)
  bool ok = false;
};
// Lê o quadro convertido (BGRA) de um vídeo com `videoHeight` linhas.
FrameCode readFrame(const naar::video::CachedFrame& frame, int videoWidth, int videoHeight);

}  // namespace naartest
