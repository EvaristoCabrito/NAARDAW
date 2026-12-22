// naar-ofx-test (seção 15): plugins OFX de teste. Cada um desenha nas duas
// primeiras faixas de 16 pixels do topo do quadro, em blocos 16x16 brancos
// (1) e pretos (0), o número do quadro (bits 0..15, da esquerda para a
// direita) e round(valor * 1000) (na transição, round(progresso * 1000)).
// Os blocos escalam com a escala de renderização.
//
//   net.naar.ofxtest.filter      filtro: copia (ou inverte) a entrada; o
//                                overlay é um quadrado verde de 16 pixels da
//                                tela no "centro", arrastável pelo mouse
//   net.naar.ofxtest.generator   gerador: pinta a cor "cor"
//   net.naar.ofxtest.transition  transição: mistura de -> para
//   net.naar.ofxtest.bytes       filtro só em 8 bits RGB, "unsafe": o host
//                                converte e serializa
//   net.naar.ofxtest.mix         contexto geral: Source * (1 - valor) +
//                                Matte * valor (Matte vazia: transparente)
//   net.naar.ofxtest.crash       filtro que copia a entrada até o quadro
//                                "quadro"; dali em diante cai (acesso
//                                inválido) ou trava, pela "falha": para o
//                                isolamento (etapa 9)
//
// Compilado com NAAR_OFX_CRASH (naar-ofx-crash), cai no Describe.

#include <ofxsImageEffect.h>
#include <ofxsInteract.h>
#include <windows.h>
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

namespace {

constexpr int kBits = 16;
constexpr int kBlock = 16;

enum class Kind : std::uint8_t { Filter, Generator, Transition, Bytes, Mix, Crash };

// Um pixel RGBA em float, convertido para o formato da imagem.
template <typename T>
T channel(float v);
template <>
float channel<float>(float v) {
  return v;
}
template <>
unsigned short channel<unsigned short>(float v) {
  return static_cast<unsigned short>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f));
}
template <>
unsigned char channel<unsigned char>(float v) {
  return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

template <typename T>
float unit(T v);
template <>
float unit<float>(float v) {
  return v;
}
template <>
float unit<unsigned short>(unsigned short v) {
  return static_cast<float>(v) / 65535.0f;
}
template <>
float unit<unsigned char>(unsigned char v) {
  return static_cast<float>(v) / 255.0f;
}

struct Pixel {
  float c[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};

template <typename T>
Pixel read(const OFX::Image* img, int x, int y, int comps) {
  Pixel p;
  if (img == nullptr) {
    p.c[3] = 0.0f;
    return p;
  }
  const OfxRectI b = img->getBounds();
  if (x < b.x1 || x >= b.x2 || y < b.y1 || y >= b.y2) {
    p.c[3] = 0.0f;
    return p;
  }
  const auto* src = static_cast<const T*>(img->getPixelAddress(x, y));
  for (int i = 0; i < comps; ++i) {
    p.c[i] = unit<T>(src[i]);
  }
  return p;
}

template <typename T>
void write(OFX::Image* img, int x, int y, int comps, const Pixel& p) {
  auto* dst = static_cast<T*>(img->getPixelAddress(x, y));
  if (dst == nullptr) {
    return;
  }
  for (int i = 0; i < comps; ++i) {
    dst[i] = channel<T>(p.c[i]);
  }
}

class TestEffect : public OFX::ImageEffect {
 public:
  TestEffect(OfxImageEffectHandle handle, Kind kind) : ImageEffect(handle), kind_(kind) {
    dst_ = fetchClip(kOfxImageEffectOutputClipName);
    if (kind_ == Kind::Filter || kind_ == Kind::Bytes || kind_ == Kind::Mix ||
        kind_ == Kind::Crash) {
      src_ = fetchClip(kOfxImageEffectSimpleSourceClipName);
    }
    if (kind_ == Kind::Crash) {
      crashFrame_ = fetchIntParam("quadro");
      failure_ = fetchChoiceParam("falha");
    }
    if (kind_ == Kind::Mix) {
      matte_ = fetchClip("Matte");
    }
    if (kind_ == Kind::Transition) {
      from_ = fetchClip(kOfxImageEffectTransitionSourceFromClipName);
      to_ = fetchClip(kOfxImageEffectTransitionSourceToClipName);
      transition_ = fetchDoubleParam(kOfxImageEffectTransitionParamName);
    } else {
      value_ = fetchDoubleParam("valor");
    }
    if (kind_ == Kind::Filter) {
      mode_ = fetchChoiceParam("modo");
    }
    if (kind_ == Kind::Generator) {
      colour_ = fetchRGBAParam("cor");
    }
  }

  void render(const OFX::RenderArguments& args) override {
    if (crashFrame_ != nullptr && args.time >= crashFrame_->getValueAtTime(args.time)) {
      int failure = 0;
      failure_->getValueAtTime(args.time, failure);
      if (failure == 0) {
        *static_cast<volatile int*>(nullptr) = 1;  // cai
      }
      for (;;) {
        Sleep(50);  // trava
      }
    }
    const std::unique_ptr<OFX::Image> dst(dst_->fetchImage(args.time));
    if (!dst) {
      OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    std::unique_ptr<OFX::Image> a;
    std::unique_ptr<OFX::Image> b;
    if (src_ != nullptr) {
      a.reset(src_->fetchImage(args.time));
    }
    if (from_ != nullptr) {
      a.reset(from_->fetchImage(args.time));
      b.reset(to_->fetchImage(args.time));
    }
    if (matte_ != nullptr && matte_->isConnected()) {
      b.reset(matte_->fetchImage(args.time));
    }
    switch (dst->getPixelDepth()) {
      case OFX::eBitDepthFloat:
        process<float>(args, dst.get(), a.get(), b.get());
        break;
      case OFX::eBitDepthUShort:
        process<unsigned short>(args, dst.get(), a.get(), b.get());
        break;
      case OFX::eBitDepthUByte:
        process<unsigned char>(args, dst.get(), a.get(), b.get());
        break;
      default:
        OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
    }
  }

  void changedParam(const OFX::InstanceChangedArgs& /*args*/, const std::string& name) override {
    // O botão "zerar" põe o valor em 0: o host recebe o valor novo.
    if (name == "zerar" && value_ != nullptr) {
      value_->setValue(0.0);
    }
  }

 private:
  template <typename T>
  void process(const OFX::RenderArguments& args, OFX::Image* dst, const OFX::Image* a,
               const OFX::Image* b) {
    const int comps = dst->getPixelComponents() == OFX::ePixelComponentRGB ? 3 : 4;
    const OfxRectI w = args.renderWindow;
    const double t = transition_ != nullptr ? transition_->getValueAtTime(args.time) : 0.0;
    int mode = 0;
    if (mode_ != nullptr) {
      mode_->getValueAtTime(args.time, mode);
    }
    const bool invert = mode == 1;
    double cr = 0.0;
    double cg = 0.0;
    double cb = 0.0;
    double ca = 1.0;
    if (colour_ != nullptr) {
      colour_->getValueAtTime(args.time, cr, cg, cb, ca);
    }
    for (int y = w.y1; y < w.y2; ++y) {
      for (int x = w.x1; x < w.x2; ++x) {
        Pixel p;
        switch (kind_) {
          case Kind::Filter:
          case Kind::Bytes:
          case Kind::Crash:
            p = read<T>(a, x, y, comps);
            if (invert) {
              for (int i = 0; i < 3; ++i) {
                p.c[i] = 1.0f - p.c[i];
              }
            }
            break;
          case Kind::Generator:
            p.c[0] = static_cast<float>(cr);
            p.c[1] = static_cast<float>(cg);
            p.c[2] = static_cast<float>(cb);
            p.c[3] = static_cast<float>(ca);
            break;
          case Kind::Transition: {
            const Pixel pa = read<T>(a, x, y, comps);
            const Pixel pb = read<T>(b, x, y, comps);
            for (int i = 0; i < 4; ++i) {
              p.c[i] = static_cast<float>(pa.c[i] * (1.0 - t) + pb.c[i] * t);
            }
            break;
          }
          case Kind::Mix: {
            // A Matte tem o tamanho dela: o pixel na mesma proporção do quadro.
            const OfxRectI db = dst->getBounds();
            const Pixel pa = read<T>(a, x, y, comps);
            Pixel pb;
            pb.c[3] = 0.0f;
            if (b != nullptr) {
              const OfxRectI mb = b->getBounds();
              const int mx = mb.x1 + (x - db.x1) * (mb.x2 - mb.x1) / std::max(db.x2 - db.x1, 1);
              const int my = mb.y1 + (y - db.y1) * (mb.y2 - mb.y1) / std::max(db.y2 - db.y1, 1);
              pb = read<T>(b, mx, my, comps);
            }
            const double v = value_->getValueAtTime(args.time);
            for (int i = 0; i < 4; ++i) {
              p.c[i] = static_cast<float>(pa.c[i] * (1.0 - v) + pb.c[i] * v);
            }
            break;
          }
        }
        write<T>(dst, x, y, comps, p);
      }
    }
    // Os blocos com o quadro e o valor, no topo (y cresce para cima).
    const double v = kind_ == Kind::Transition ? t : value_->getValueAtTime(args.time);
    const auto frame = static_cast<std::uint32_t>(std::lround(args.time));
    const auto value = static_cast<std::uint32_t>(std::lround(v * 1000.0));
    const int s = std::max(1, static_cast<int>(std::lround(kBlock * args.renderScale.x)));
    const OfxRectI bounds = dst->getBounds();
    for (int row = 0; row < 2; ++row) {
      const std::uint32_t bits = row == 0 ? frame : value;
      const int top = bounds.y2 - row * s;
      for (int y = std::max(top - s, w.y1); y < std::min(top, w.y2); ++y) {
        for (int bit = 0; bit < kBits; ++bit) {
          Pixel p;
          const float on = ((bits >> bit) & 1u) != 0 ? 1.0f : 0.0f;
          p.c[0] = p.c[1] = p.c[2] = on;
          const int x0 = bounds.x1 + bit * s;
          for (int x = std::max(x0, w.x1); x < std::min(x0 + s, w.x2); ++x) {
            write<T>(dst, x, y, comps, p);
          }
        }
      }
    }
  }

  Kind kind_;
  OFX::Clip* dst_ = nullptr;
  OFX::Clip* src_ = nullptr;
  OFX::Clip* from_ = nullptr;
  OFX::Clip* to_ = nullptr;
  OFX::Clip* matte_ = nullptr;
  OFX::DoubleParam* value_ = nullptr;
  OFX::DoubleParam* transition_ = nullptr;
  OFX::ChoiceParam* mode_ = nullptr;
  OFX::IntParam* crashFrame_ = nullptr;
  OFX::ChoiceParam* failure_ = nullptr;
  OFX::RGBAParam* colour_ = nullptr;
};

// Overlay do filtro (etapa 9): o quadrado no "centro". Apertar dentro dele o
// pega (fica amarelo), arrastar o move e soltar o larga.
class Handle : public OFX::OverlayInteract {
 public:
  static constexpr double kHalf = 8.0;  // pixels da tela

  Handle(OfxInteractHandle handle, OFX::ImageEffect* effect)
      : OFX::OverlayInteract(handle), centre_(effect->fetchDouble2DParam("centro")) {
    addParamToSlaveTo(centre_);
  }

  bool draw(const OFX::DrawArgs& args) override {
    double x = 0.0;
    double y = 0.0;
    centre_->getValueAtTime(args.time, x, y);
    const double hx = kHalf * args.pixelScale.x;
    const double hy = kHalf * args.pixelScale.y;
    glColor4f(grabbed_ ? 1.0f : 0.0f, 1.0f, 0.0f, 1.0f);
    glBegin(GL_QUADS);
    glVertex2d(x - hx, y - hy);
    glVertex2d(x + hx, y - hy);
    glVertex2d(x + hx, y + hy);
    glVertex2d(x - hx, y + hy);
    glEnd();
    return true;
  }

  bool penDown(const OFX::PenArgs& args) override {
    double x = 0.0;
    double y = 0.0;
    centre_->getValueAtTime(args.time, x, y);
    if (std::abs(args.penPosition.x - x) > kHalf * args.pixelScale.x ||
        std::abs(args.penPosition.y - y) > kHalf * args.pixelScale.y) {
      return false;
    }
    grabbed_ = true;
    requestRedraw();
    return true;
  }

  bool penMotion(const OFX::PenArgs& args) override {
    if (!grabbed_) {
      return false;
    }
    centre_->setValue(args.penPosition.x, args.penPosition.y);
    return true;
  }

  bool penUp(const OFX::PenArgs& /*args*/) override {
    if (!grabbed_) {
      return false;
    }
    grabbed_ = false;
    requestRedraw();
    return true;
  }

 private:
  OFX::Double2DParam* centre_;
  bool grabbed_ = false;
};

class HandleDescriptor : public OFX::DefaultEffectOverlayDescriptor<HandleDescriptor, Handle> {};

template <Kind K>
class Factory : public OFX::PluginFactoryHelper<Factory<K>> {
 public:
  Factory(const std::string& id, unsigned major, unsigned minor)
      : OFX::PluginFactoryHelper<Factory<K>>(id, major, minor) {}

  void describe(OFX::ImageEffectDescriptor& desc) override {
#ifdef NAAR_OFX_CRASH
    // naar-ofx-crash: cai no Describe, para a varredura bloquear o binário.
    *static_cast<volatile int*>(nullptr) = 1;
#endif
    switch (K) {
      case Kind::Filter:
        desc.setLabels("NAAR Teste: Filtro", "NAAR Filtro", "NAAR Teste: Filtro");
        desc.addSupportedContext(OFX::eContextFilter);
        break;
      case Kind::Generator:
        desc.setLabels("NAAR Teste: Gerador", "NAAR Gerador", "NAAR Teste: Gerador");
        desc.addSupportedContext(OFX::eContextGenerator);
        break;
      case Kind::Transition:
        desc.setLabels("NAAR Teste: Transição", "NAAR Transição", "NAAR Teste: Transição");
        desc.addSupportedContext(OFX::eContextTransition);
        break;
      case Kind::Bytes:
        desc.setLabels("NAAR Teste: 8 bits", "NAAR 8 bits", "NAAR Teste: 8 bits");
        desc.addSupportedContext(OFX::eContextFilter);
        break;
      case Kind::Mix:
        desc.setLabels("NAAR Teste: Mistura", "NAAR Mistura", "NAAR Teste: Mistura");
        desc.addSupportedContext(OFX::eContextGeneral);
        break;
      case Kind::Crash:
        desc.setLabels("NAAR Teste: Queda", "NAAR Queda", "NAAR Teste: Queda");
        desc.addSupportedContext(OFX::eContextFilter);
        break;
    }
    desc.setPluginGrouping("NAAR");
    desc.setPluginDescription("Plugin de teste do NAAR: desenha o quadro e um valor em blocos.");
    if (K == Kind::Bytes) {
      desc.addSupportedBitDepth(OFX::eBitDepthUByte);
      desc.setRenderThreadSafety(OFX::eRenderUnsafe);
      desc.setHostFrameThreading(false);
    } else {
      desc.addSupportedBitDepth(OFX::eBitDepthUByte);
      desc.addSupportedBitDepth(OFX::eBitDepthUShort);
      desc.addSupportedBitDepth(OFX::eBitDepthFloat);
      desc.setRenderThreadSafety(OFX::eRenderFullySafe);
      desc.setHostFrameThreading(true);
    }
    desc.setSingleInstance(false);
    desc.setSupportsMultiResolution(true);
    desc.setSupportsTiles(true);
    desc.setTemporalClipAccess(false);
    desc.setRenderTwiceAlways(false);
    if (K == Kind::Filter) {
      desc.setOverlayInteractDescriptor(new HandleDescriptor);  // o OFX::Support destrói
    }
  }

  void describeInContext(OFX::ImageEffectDescriptor& desc, OFX::ContextEnum /*context*/) override {
    const auto components = [](OFX::ClipDescriptor* c) {
      if (K == Kind::Bytes) {
        c->addSupportedComponent(OFX::ePixelComponentRGB);
      } else {
        c->addSupportedComponent(OFX::ePixelComponentRGBA);
      }
      c->setSupportsTiles(true);
    };
    if (K == Kind::Filter || K == Kind::Bytes || K == Kind::Mix || K == Kind::Crash) {
      components(desc.defineClip(kOfxImageEffectSimpleSourceClipName));
    }
    if (K == Kind::Mix) {
      OFX::ClipDescriptor* matte = desc.defineClip("Matte");
      matte->setLabels("Máscara", "Máscara", "Máscara");
      components(matte);
    }
    if (K == Kind::Transition) {
      components(desc.defineClip(kOfxImageEffectTransitionSourceFromClipName));
      components(desc.defineClip(kOfxImageEffectTransitionSourceToClipName));
      desc.defineDoubleParam(kOfxImageEffectTransitionParamName);
    }
    components(desc.defineClip(kOfxImageEffectOutputClipName));
    if (K == Kind::Transition) {
      return;
    }
    OFX::PageParamDescriptor* page = desc.definePageParam("Controles");
    OFX::DoubleParamDescriptor* value = desc.defineDoubleParam("valor");
    value->setLabels("Valor", "Valor", "Valor");
    value->setHint("Desenhado como round(valor * 1000).");
    value->setDefault(0.5);
    value->setRange(0.0, 1.0);
    value->setDisplayRange(0.0, 1.0);
    value->setAnimates(true);
    page->addChild(*value);
    OFX::PushButtonParamDescriptor* reset = desc.definePushButtonParam("zerar");
    reset->setLabels("Zerar", "Zerar", "Zerar");
    page->addChild(*reset);
    if (K == Kind::Filter) {
      OFX::ChoiceParamDescriptor* mode = desc.defineChoiceParam("modo");
      mode->setLabels("Modo", "Modo", "Modo");
      mode->appendOption("Copiar");
      mode->appendOption("Inverter");
      mode->setDefault(0);
      page->addChild(*mode);
      OFX::StringParamDescriptor* label = desc.defineStringParam("rotulo");
      label->setLabels("Rótulo", "Rótulo", "Rótulo");
      label->setDefault("");
      page->addChild(*label);
      OFX::Double2DParamDescriptor* centre = desc.defineDouble2DParam("centro");
      centre->setLabels("Centro", "Centro", "Centro");
      centre->setHint("Onde o overlay desenha o quadrado (pixels do quadro).");
      centre->setDefault(100.0, 100.0);
      centre->setAnimates(false);
      page->addChild(*centre);
    }
    if (K == Kind::Crash) {
      OFX::IntParamDescriptor* frame = desc.defineIntParam("quadro");
      frame->setLabels("Quadro", "Quadro", "Quadro");
      frame->setHint("O primeiro quadro em que o plugin falha.");
      frame->setDefault(5);
      frame->setRange(0, 1000000);
      frame->setAnimates(false);
      page->addChild(*frame);
      OFX::ChoiceParamDescriptor* failure = desc.defineChoiceParam("falha");
      failure->setLabels("Falha", "Falha", "Falha");
      failure->appendOption("Cair");
      failure->appendOption("Travar");
      failure->setDefault(0);
      failure->setAnimates(false);
      page->addChild(*failure);
    }
    if (K == Kind::Generator) {
      OFX::RGBAParamDescriptor* colour = desc.defineRGBAParam("cor");
      colour->setLabels("Cor", "Cor", "Cor");
      colour->setDefault(0.25, 0.5, 0.75, 1.0);
      page->addChild(*colour);
    }
  }

  OFX::ImageEffect* createInstance(OfxImageEffectHandle handle,
                                   OFX::ContextEnum /*context*/) override {
    return new TestEffect(handle, K);  // o OFX::Support destrói
  }
};

}  // namespace

namespace OFX::Plugin {

void getPluginIDs(OFX::PluginFactoryArray& ids) {
  static Factory<Kind::Filter> filter("net.naar.ofxtest.filter", 1, 0);
  static Factory<Kind::Generator> generator("net.naar.ofxtest.generator", 1, 0);
  static Factory<Kind::Transition> transition("net.naar.ofxtest.transition", 1, 0);
  static Factory<Kind::Bytes> bytes("net.naar.ofxtest.bytes", 1, 0);
  static Factory<Kind::Mix> mix("net.naar.ofxtest.mix", 1, 0);
  static Factory<Kind::Crash> crash("net.naar.ofxtest.crash", 1, 0);
  ids.push_back(&filter);
  ids.push_back(&generator);
  ids.push_back(&transition);
  ids.push_back(&bytes);
  ids.push_back(&mix);
  ids.push_back(&crash);
}

}  // namespace OFX::Plugin
