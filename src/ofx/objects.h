#pragma once

// Objetos que o host OFX entrega ao plugin por handle (seção 8): parâmetros,
// conjuntos de parâmetros, clips, imagens e efeitos (descritor ou instância).
// Cada handle é o endereço do objeto; um número mágico recusa handles
// trocados ou já liberados (kOfxStatErrBadHandle).

#include <ofxCore.h>
#include <ofxImageEffect.h>
#include <ofxOpenGLRender.h>
#include <ofxParam.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/curve.h"
#include "core/mutex.h"
#include "core/time.h"
#include "ofx/properties.h"

namespace naar::ofx {

class Plugin;
class Effect;

// Escolha por texto do OpenFX 1.5 (os cabeçalhos 1.4 não têm): o valor é a
// string da opção (kOfxParamPropChoiceEnum), não o índice. Plugins 1.5 a
// definem sem conferir a versão do host (o exemplo ColourSpace do SDK).
inline constexpr const char* kParamTypeStrChoice = "OfxParamTypeStrChoice";
inline constexpr const char* kParamPropChoiceEnum = "OfxParamPropChoiceEnum";
// OpenFX 1.5: "false" quando o plugin só renderiza pela GPU.
inline constexpr const char* kCpuRenderSupported = "OfxImageEffectPropCPURenderSupported";

// Faixa em que a automação (0..1) e o controle genérico variam o componente.
struct ParamRange {
  double low = 0.0;
  double high = 1.0;
  bool integer = false;  // inteiro, booleano e escolha
};

class Param {
 public:
  Param(std::string type, std::string name);

  OfxParamHandle handle() { return reinterpret_cast<OfxParamHandle>(this); }
  static Param* from(OfxParamHandle h);

  const std::string& type() const { return type_; }
  const std::string& name() const { return name_; }
  // Componentes do valor (0: sem valor, como grupo, página e botão).
  int dimension() const;
  bool isText() const;  // String, Custom e StrChoice
  bool isInteger() const;
  ParamRange range(int component) const;
  std::vector<std::string> options() const;       // escolha (rótulos)
  std::vector<std::string> optionValues() const;  // StrChoice: o valor de cada opção

  // Valor no tempo OFX (quadro da camada): a curva, se houver, senão o fixo.
  double numberAt(int component, double time) const;
  const std::string& text() const { return text_; }

  void setNumbers(std::vector<double> values);  // ajusta à dimensão e ao tipo
  void setNumber(int component, double value);
  void setText(std::string value) { text_ = std::move(value); }
  void setCurve(int component, std::vector<CurvePoint> points);
  void setFrameRate(Rational rate) { rate_ = rate; }
  void force(std::optional<double> value) { forced_ = value; }
  const std::vector<double>& numbers() const { return numbers_; }
  void resetToDefault();
  bool animating() const;
  std::vector<double> keyTimes() const;  // quadros com ponto de curva

  PropertySet props;

 private:
  double fromUnit(int component, double unit) const;

  std::uint32_t magic_ = kMagic;
  std::string type_;
  std::string name_;
  std::vector<double> numbers_;
  std::string text_;
  std::vector<std::vector<CurvePoint>> curves_;  // por componente, valores 0..1
  Rational rate_{30, 1};
  std::optional<double> forced_;                        // "Transition" na transição: o progresso
  static constexpr std::uint32_t kMagic = 0x4E504152u;  // "NPAR"
};

class ParamSet {
 public:
  ParamSet();
  ParamSet(const ParamSet&) = delete;
  ParamSet& operator=(const ParamSet&) = delete;

  OfxParamSetHandle handle() { return reinterpret_cast<OfxParamSetHandle>(this); }
  static ParamSet* from(OfxParamSetHandle h);

  Param* find(const std::string& name);
  const Param* find(const std::string& name) const;
  // nullptr se o tipo não é suportado ou o nome já existe.
  Param* define(const std::string& type, const std::string& name, OfxStatus* status);
  // As instâncias copiam os descritores, com o valor padrão.
  // projectSize: o quadro canônico da instância. Padrões em coordenadas
  // normalizadas (kOfxParamCoordinatesNormalised, OFX 1.2) viram pixels dele.
  void copyFrom(const ParamSet& descriptor, Rational rate, const double projectSize[2]);
  const std::vector<std::unique_ptr<Param>>& all() const { return params_; }

  PropertySet props;

 private:
  std::uint32_t magic_ = kMagic;
  std::vector<std::unique_ptr<Param>> params_;
  static constexpr std::uint32_t kMagic = 0x4E505345u;  // "NPSE"
};

class Clip {
 public:
  Clip(Effect* effect, std::string name) : effect_(effect), name_(std::move(name)) {}

  OfxImageClipHandle handle() { return reinterpret_cast<OfxImageClipHandle>(this); }
  static Clip* from(OfxImageClipHandle h);
  Effect* effect() const { return effect_; }
  const std::string& name() const { return name_; }

  PropertySet props;

 private:
  std::uint32_t magic_ = kMagic;
  Effect* effect_;
  std::string name_;
  static constexpr std::uint32_t kMagic = 0x4E434C50u;  // "NCLP"
};

// Imagem entregue pelo clipGetImage (ou textura do clipLoadTexture): o
// conjunto de propriedades é o handle.
class Image : public PropertySet {
 public:
  Effect* owner = nullptr;
  unsigned texture = 0;  // textura OpenGL de uma entrada (o host apaga)
};

class Effect {
 public:
  enum class Kind : std::uint8_t { Descriptor, Instance };

  Effect(Plugin* plugin, Kind kind);
  virtual ~Effect();
  Effect(const Effect&) = delete;
  Effect& operator=(const Effect&) = delete;

  OfxImageEffectHandle handle() { return reinterpret_cast<OfxImageEffectHandle>(this); }
  static Effect* from(OfxImageEffectHandle h);
  Plugin* plugin() const { return plugin_; }
  Kind kind() const { return kind_; }

  Clip* defineClip(const std::string& name);
  Clip* clip(const std::string& name);
  const std::vector<std::unique_ptr<Clip>>& clips() const { return clips_; }

  // Instâncias: imagens e região dos clips (o descritor recusa).
  virtual OfxStatus clipImage(Clip* clip, double time, OfxPropertySetHandle* image);
  virtual OfxStatus clipRegion(Clip* clip, double time, OfxRectD* bounds);
  // Renderização por OpenGL: a imagem do clip como textura.
  virtual OfxStatus clipTexture(Clip* clip, double time, OfxPropertySetHandle* texture);
  virtual void releaseTexture(Image* texture);
  virtual bool aborted() const { return false; }
  void releaseImage(Image* image);

  PropertySet props;
  ParamSet params;

 protected:
  Image* newImage();
  void releaseAllImages();

 private:
  std::uint32_t magic_ = kMagic;
  Plugin* plugin_;
  Kind kind_;
  std::vector<std::unique_ptr<Clip>> clips_;
  Mutex imagesMutex_;  // a renderização dividida em faixas pede imagens em paralelo
  std::vector<std::unique_ptr<Image>> images_;
  static constexpr std::uint32_t kMagic = 0x4E454646u;  // "NEFF"
};

const OfxParameterSuiteV1* parameterSuite();
const OfxImageEffectSuiteV1* imageEffectSuite();
const OfxImageEffectOpenGLRenderSuiteV1* openGlRenderSuite();

// Tempo OFX (quadros, com fração) para flicks na taxa da camada.
Flicks framesToTime(double frames, Rational rate);

}  // namespace naar::ofx
