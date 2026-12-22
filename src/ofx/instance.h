#pragma once

// Instância de um efeito OFX (seção 8): criada a partir do descritor do
// contexto, com os valores e as curvas do projeto; renderiza imagens float
// RGBA não pré-multiplicadas e converte quando o plugin só aceita 8 ou 16
// bits ou RGB. Plugins com renderização OpenGL renderizam pela GPU, num
// contexto da própria instância (etapa 9).

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/time.h"
#include "ofx/gl.h"
#include "ofx/objects.h"
#include "video/effects.h"

namespace naar::ofx {

class Instance : public Effect {
 public:
  struct Setup {
    std::string context;  // kOfxImageEffectContext*
    int width = 1920;     // quadro canônico da instância (o "projeto" dela)
    int height = 1080;
    Rational rate{30, 1};
    std::int64_t firstFrame = 0;  // intervalo de quadros: firstFrame .. firstFrame + frames - 1
    std::int64_t frames = 1;
    // Contexto geral: as entradas extras ligadas a uma trilha (a principal
    // está sempre ligada).
    std::vector<std::string> connected;
  };

  // nullptr e *error se o plugin recusou.
  static std::unique_ptr<Instance> create(Plugin* plugin, const Setup& setup,
                                          const video::EffectRef& effect, std::string* error);
  ~Instance() override;

  // Filtro: a -> out. Gerador: out. Transição: a, b -> out (progress 0..1).
  // Geral: a na entrada principal e extras nas outras. out já vem no tamanho
  // de saída.
  bool render(double time, double progress, const video::CpuImage* a, const video::CpuImage* b,
              video::CpuImage* out, std::string* error,
              std::span<const video::EffectInputImage> extras = {});
  void purge();

  // Edição (o inspetor): o usuário mudou `param` (ou o plugin, num overlay:
  // kOfxChangePluginEdited).
  void changed(const std::string& param, double time, const char* why = kOfxChangeUserEdited);
  // O quadro canônico e o contexto (kOfxImageEffectContext*).
  int width() const { return setup_.width; }
  int height() const { return setup_.height; }
  const std::string& context() const { return setup_.context; }
  void sync();

  OfxStatus clipImage(Clip* clip, double time, OfxPropertySetHandle* image) override;
  OfxStatus clipRegion(Clip* clip, double time, OfxRectD* bounds) override;
  OfxStatus clipTexture(Clip* clip, double time, OfxPropertySetHandle* texture) override;
  void releaseTexture(Image* texture) override;

 private:
  struct Plane {
    const video::CpuImage* input = nullptr;
    video::CpuImage* output = nullptr;
    std::string depth;
    std::string components;
    std::vector<unsigned char> buffer;  // convertida (só se não é float RGBA)
    bool prepared = false;
  };

  Instance(Plugin* plugin, Setup setup);
  bool start(const video::EffectRef& effect, std::string* error);
  // Contexto geral: a entrada que recebe a imagem da cadeia.
  std::string mainInput() const;
  bool clipPreferences(std::string* error);
  PropertySet sequenceArgs(const double scale[2]) const;
  Plane* plane(Clip* clip);
  static void* prepare(Plane& p, int* rowBytes);
  void finishOutput(Plane& p) const;
  void unpremultiply(video::CpuImage* out) const;
  // OpenGL: o plugin renderiza por OpenGL e há OpenGL; só por OpenGL e não há.
  bool wantsOpenGl() const;
  bool needsOpenGl() const;
  OfxStatus renderOpenGl(double time, const int window[4], double sx, double sy,
                         video::CpuImage* out, std::string* error);
  void endSequence();

 public:
  // Uma faixa do quadro (a renderização dividida chama de várias threads).
  OfxStatus renderWindow(double time, const int window[4], double sx, double sy);

 private:
  Setup setup_;
  bool created_ = false;
  bool inSequence_ = false;
  double sequenceScale_[2] = {0.0, 0.0};
  bool outputPremultiplied_ = false;
  std::optional<std::pair<double, double>> timeDomain_;
  std::recursive_mutex renderMutex_;  // uma renderização por instância
  std::mutex planesMutex_;
  std::map<Clip*, Plane> planes_;
  bool rendering_ = false;
  double scale_[2] = {1.0, 1.0};
  unsigned imageCount_ = 0;

  std::unique_ptr<gl::Context> gl_;
  bool glAttached_ = false;   // OpenGLContextAttached mandado
  bool glSequence_ = false;   // a sequência começou por OpenGL
  bool glRendering_ = false;  // a renderização em curso é por OpenGL
  unsigned glOutput_ = 0;
  int glWindow_[4] = {0, 0, 0, 0};
  std::vector<unsigned> glTextures_;  // entradas carregadas nesta renderização
};

}  // namespace naar::ofx
