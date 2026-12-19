#pragma once

// Escritor H.264 mínimo para a mídia de teste (etapa 6, D-075). O FFmpeg LGPL
// não tem codificador H.264 próprio, então o gerador escreve o fluxo direto:
// perfil Baseline restrito, CAVLC, um slice por quadro, sem filtro de
// desbloqueio. Dois modos:
//   plano: cada quadro é um fundo cinza uniforme (luma de 16 a 235, croma
//     neutro); um fundo novo repinta o quadro (é o flash do teste de
//     sincronia), senão o quadro repete o anterior (P_Skip);
//   textura: o IDR é ruído em parte dos macroblocos e os quadros P deslocam a
//     imagem anterior por um vetor de quarto de pixel, sem resíduo: o
//     decodificador interpola o quadro inteiro, como num vídeo de verdade.
// Nos dois, o número do quadro fica gravado em blocos de 16x16 na última
// fileira de macroblocos (I_PCM), que decodificam para valores exatos: dá
// para conferir cada quadro depois. Só usa I_PCM, Intra 16x16 sem resíduo,
// P_L0_16x16 sem resíduo e P_Skip, que todo decodificador (FFmpeg e D3D11VA)
// aceita.

#include <cstdint>
#include <vector>

namespace naar::testmedia {

// Blocos do código do quadro, a partir da esquerda da última fileira.
inline constexpr int kCodeBits = 24;
inline constexpr std::uint8_t kCodeOne = 235;
inline constexpr std::uint8_t kCodeZero = 16;

struct H264Config {
  int width = 1920;  // par
  int height = 1080;
  int fpsNum = 60;
  int fpsDen = 1;
  int gop = 120;  // quadros entre IDRs
  bool texture = false;
  int mvx = 5;  // vetor dos quadros P no modo textura, em quartos de pixel
  int mvy = 3;
  std::uint32_t seed = 1;  // ruído do modo textura
};

class H264Writer {
 public:
  explicit H264Writer(const H264Config& config);

  // SPS e PPS em Annex B (00 00 00 01).
  std::vector<std::uint8_t> headers() const;

  // O próximo quadro (em ordem), em Annex B. key: é IDR. background só vale
  // no modo plano.
  std::vector<std::uint8_t> encode(std::uint8_t background, std::uint32_t code, bool* key);

  int mbWidth() const { return mbW_; }
  int mbHeight() const { return mbH_; }

 private:
  H264Config config_;
  int mbW_ = 0;
  int mbH_ = 0;
  int index_ = 0;
  std::uint32_t frameNum_ = 0;
  std::uint32_t idrId_ = 0;
  int lastBackground_ = -1;
  std::uint32_t noise_ = 0;
};

}  // namespace naar::testmedia
