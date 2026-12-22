#pragma once

// Efeitos de vídeo na CPU (etapa 8, seção 8): o vídeo pede, o host OFX
// (src/ofx) faz. O vídeo não conhece o OFX: recebe um EffectHost e cria por
// ele as cadeias de cada camada (filtros de um clip, o gerador, a transição
// OFX entre dois clips).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/time.h"
#include "video/video_timeline.h"

namespace naar::video {

// Imagem RGBA em float na CPU, não pré-multiplicada, com as linhas de baixo
// para cima (no OFX, y cresce para cima).
struct CpuImage {
  int width = 0;
  int height = 0;
  std::vector<float> pixels;  // width * height * 4

  // Transparente no tamanho pedido.
  void resize(int w, int h) {
    width = w;
    height = h;
    pixels.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0.0f);
  }
  // Só o tamanho, sem limpar: para quem vai escrever a imagem inteira.
  void reshape(int w, int h) {
    width = w;
    height = h;
    pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
  }
  float* row(int y) { return pixels.data() + static_cast<std::size_t>(y) * rowFloats(); }
  const float* row(int y) const {
    return pixels.data() + static_cast<std::size_t>(y) * rowFloats();
  }
  std::size_t rowFloats() const { return static_cast<std::size_t>(width) * 4; }
};

// Imagem de uma entrada extra (contexto geral): o efeito `slot` da cadeia
// recebe `image` no clip OFX `clip`.
struct EffectInputImage {
  std::uint64_t slot = 0;
  std::string clip;
  const CpuImage* image = nullptr;
};

class EffectChain {
 public:
  virtual ~EffectChain() = default;

  struct Frame {
    double time = 0.0;                         // quadro da camada (do clip), o tempo do OFX
    Flicks curveTime = 0;                      // a partir da origem do clip: as curvas de automação
    double renderScale = 1.0;                  // 1, 1/2 ou 1/4 (qualidade do preview)
    double progress = 0.0;                     // transição: 0..1
    std::span<const EffectInputImage> inputs;  // contexto geral
  };
  // Filtros: from -> out. Gerador: out (from e to nulos). Transição: from e
  // to -> out. out já vem no tamanho de saída.
  virtual bool render(const Frame& frame, const CpuImage* from, const CpuImage* to, CpuImage* out,
                      std::string* error) = 0;
  // Pede aos efeitos que larguem os caches (o clip saiu da janela).
  virtual void purge() = 0;
};

class EffectHost {
 public:
  virtual ~EffectHost() = default;

  // General não é uma camada: é um filtro da cadeia com EffectRef::general.
  enum class Context : std::uint8_t { Filter, Generator, Transition, General };
  struct Setup {
    Context context = Context::Filter;
    std::span<const EffectRef> effects;  // Filter: a cadeia; os outros: um efeito
    int projectWidth = 1920;
    int projectHeight = 1080;
    Rational frameRate{30, 1};    // da camada
    std::int64_t firstFrame = 0;  // quadro da camada no início do clip (corte do começo)
    std::int64_t frames = 0;      // duração do clip em quadros
    int sourceWidth = 0;          // imagem de entrada (filtro e transição)
    int sourceHeight = 0;
  };
  // nullptr e *error se algum efeito não carregou.
  virtual std::unique_ptr<EffectChain> create(const Setup& setup, std::string* error) = 0;
};

}  // namespace naar::video
