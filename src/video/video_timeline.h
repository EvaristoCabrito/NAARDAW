#pragma once

// Clips de vídeo do projeto no formato do preview e da exportação (seção 7):
// uma cópia compilada do modelo, que o vídeo lê sem tocar no projeto. Etapa 8:
// cada clip leva a composição (transformação, opacidade, mistura), os efeitos
// OFX, o gerador e a transição de entrada; shotAt() diz o que cada trilha
// mostra num instante, e o preview e a exportação compõem as trilhas do mesmo
// jeito (compositor.h).

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/curve.h"
#include "core/time.h"

namespace naar::video {

enum class Blend : std::uint8_t { Normal, Add, Multiply, Screen };

// Posição de uma camada no quadro (model::VideoProps).
struct Layout {
  double opacity = 1.0;
  double x = 0.0;  // pixels do projeto, a partir do centro
  double y = 0.0;
  double scale = 1.0;     // 1: a imagem cabe inteira no quadro
  double rotation = 0.0;  // graus, sentido horário
  double cropLeft = 0.0;  // fração da imagem
  double cropTop = 0.0;
  double cropRight = 0.0;
  double cropBottom = 0.0;
  Blend blend = Blend::Normal;
};

// Onde a imagem de uma camada fica no quadro, em pixels do quadro (de cima
// para baixo): o posicionamento do compositor. u, v: 0..1 na imagem, v de
// cima para baixo. O recorte não muda a posição.
struct Placement {
  double cx = 0.0;  // centro da imagem no quadro
  double cy = 0.0;
  double sx = 1.0;  // tamanho da imagem no quadro (com a escala)
  double sy = 1.0;
  double cos = 1.0;  // rotação
  double sin = 0.0;

  void toCanvas(double u, double v, double* px, double* py) const;
  void toImage(double px, double py, double* u, double* v) const;
};
// imageW x imageH: a imagem (a proporção); canvasW x canvasH: o quadro;
// projectW x projectH: a unidade de Layout::x e y.
Placement placement(const Layout& layout, int imageW, int imageH, int canvasW, int canvasH,
                    int projectW, int projectH);

// Efeito OFX de um clip, como o host OFX precisa para criar a instância.
struct ParamSetting {
  std::string name;
  std::vector<double> numbers;
  std::string text;
};
struct ParamCurve {
  std::string name;
  int component = 0;
  std::vector<CurvePoint> points;  // tempo a partir da origem do clip
};
// Entrada extra de um efeito no contexto geral (etapa 9): o clip OFX com o
// nome `clip` recebe a imagem da trilha `track` (índice em
// VideoTimeline::inputTracks) no mesmo instante. -1: não ligada.
struct EffectInput {
  std::string clip;
  int track = -1;
};
struct EffectRef {
  std::uint64_t slot = 0;
  std::string pluginId;
  int versionMajor = 1;
  std::string path;  // binário .ofx
  std::vector<ParamSetting> params;
  std::vector<ParamCurve> curves;
  // Filtro no contexto geral do OFX: a imagem da cadeia vai para a entrada
  // principal e as outras vêm de trilhas.
  bool general = false;
  bool isolated = false;  // processo à parte (naar-ofxhost.exe)
  std::vector<EffectInput> inputs;
};

enum class Transition : std::uint8_t { Cut, Dissolve, FadeToBlack, Ofx };

struct VideoTimeline {
  struct Clip {
    std::uint64_t id = 0;
    std::uint64_t source = 0;  // chave do cache: mesma mídia e fluxo, mesma chave
    std::string path;          // UTF-8 (vazio: gerador)
    int fileStream = 0;        // índice do fluxo no arquivo
    Rational frameRate{0, 1};  // do fluxo (gerador: a do projeto)
    Flicks start = 0;
    Flicks length = 0;
    Flicks sourceOffset = 0;
    int width = 0;  // imagem da fonte em pixels (0: a do projeto)
    int height = 0;

    bool generator = false;
    EffectRef generatorEffect;
    Layout layout;
    std::vector<CurvePoint> opacityCurve;  // vazio: layout.opacity
    Flicks fadeIn = 0;
    Flicks fadeOut = 0;
    CurveShape fadeInCurve = CurveShape::Linear;
    CurveShape fadeOutCurve = CurveShape::Linear;
    std::vector<EffectRef> effects;  // filtros ligados, na ordem
    Transition transition = Transition::Cut;
    EffectRef transitionEffect;  // Ofx

    Flicks end() const noexcept { return start + length; }
    Flicks origin() const noexcept { return start - sourceOffset; }
    // Efeitos na CPU antes da composição (filtros ou gerador).
    bool processed() const noexcept { return generator || !effects.empty(); }
    // Quadro da fonte no instante `time` (gerador: quadro a partir da origem).
    std::int64_t sourceFrame(Flicks time) const noexcept;
    // Opacidade no instante: a curva (ou a fixa) vezes os fades.
    double opacityAt(Flicks time) const noexcept;
  };
  // Trilhas visíveis, de cima para baixo (a de cima cobre a de baixo). Clips
  // em ordem de início.
  std::vector<std::vector<Clip>> tracks;
  // As trilhas de vídeo que dão imagem às entradas extras dos efeitos (etapa
  // 9). Os efeitos dos clips delas não têm entradas extras: uma trilha não
  // depende de outra em cadeia.
  std::shared_ptr<const std::vector<std::vector<Clip>>> inputTracks;
  Rational frameRate{30, 1};  // grade do projeto
  int width = 1920;           // tamanho do projeto
  int height = 1080;
};

// O que uma trilha mostra num instante: o clip de cima (o que começou por
// último) e, na sobreposição com uma transição, o clip de onde ela sai.
struct Shot {
  const VideoTimeline::Clip* clip = nullptr;  // nullptr: nada
  const VideoTimeline::Clip* from = nullptr;  // transição em andamento
  double progress = 0.0;                      // 0..1 dentro da transição
  explicit operator bool() const noexcept { return clip != nullptr; }
};
Shot shotAt(std::span<const VideoTimeline::Clip> track, Flicks time);

// O clip que aparece por cima no instante `time` (o da trilha mais alta que
// mostra algo) e o quadro da fonte nesse instante.
struct LocatedClip {
  const VideoTimeline::Clip* clip = nullptr;  // nullptr: nenhum (preto)
  std::int64_t sourceFrame = 0;
};
LocatedClip locateClip(const VideoTimeline& timeline, Flicks time);

}  // namespace naar::video
