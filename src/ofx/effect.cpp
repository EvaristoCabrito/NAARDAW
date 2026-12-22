// Efeitos OFX: descritores e instâncias, a suíte de efeitos de imagem e a
// renderização de uma instância.

#include <ofxImageEffect.h>
#include <ofxMultiThread.h>
#include <ofxOpenGLRender.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "core/log.h"
#include "ofx/instance.h"
#include "ofx/plugin.h"

namespace naar::ofx {

namespace {

bool ok(OfxStatus s) {
  return s == kOfxStatOK || s == kOfxStatReplyDefault;
}

constexpr int kTexture2D = 0x0DE1;  // GL_TEXTURE_2D

int bytesPerComponent(const std::string& depth) {
  if (depth == kOfxBitDepthByte) {
    return 1;
  }
  if (depth == kOfxBitDepthShort) {
    return 2;
  }
  return 4;
}

int componentCount(const std::string& components) {
  if (components == kOfxImageComponentAlpha) {
    return 1;
  }
  return components == kOfxImageComponentRGB ? 3 : 4;
}

std::string bestDepth(const PropertySet& props) {
  const PropertySet::Property* p = props.find(kOfxImageEffectPropSupportedPixelDepths);
  if (p == nullptr || p->strings.empty()) {
    return kOfxBitDepthFloat;
  }
  for (const char* d : {kOfxBitDepthFloat, kOfxBitDepthShort, kOfxBitDepthByte}) {
    if (std::find(p->strings.begin(), p->strings.end(), d) != p->strings.end()) {
      return d;
    }
  }
  return {};
}

std::string bestComponents(const PropertySet& clipProps) {
  const PropertySet::Property* p = clipProps.find(kOfxImageEffectPropSupportedComponents);
  if (p == nullptr || p->strings.empty()) {
    return kOfxImageComponentRGBA;
  }
  // Só alfa: as máscaras do contexto geral (etapa 9).
  for (const char* c : {kOfxImageComponentRGBA, kOfxImageComponentRGB, kOfxImageComponentAlpha}) {
    if (std::find(p->strings.begin(), p->strings.end(), c) != p->strings.end()) {
      return c;
    }
  }
  return {};
}

bool knownDepth(const std::string& d) {
  return d == kOfxBitDepthFloat || d == kOfxBitDepthShort || d == kOfxBitDepthByte;
}

bool knownComponents(const std::string& c) {
  return c == kOfxImageComponentRGBA || c == kOfxImageComponentRGB || c == kOfxImageComponentAlpha;
}

std::size_t pixelCount(const video::CpuImage& img) {
  return static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height);
}

// float RGBA -> o formato do plugin. Só alfa: o canal alfa.
void encode(const video::CpuImage& src, int bytes, int comps, unsigned char* dst) {
  const std::size_t pixels = pixelCount(src);
  const auto n = static_cast<std::size_t>(comps);
  const std::size_t first = n == 1 ? 3 : 0;
  for (std::size_t i = 0; i < pixels; ++i) {
    const float* s = &src.pixels[i * 4];
    for (std::size_t c = 0; c < n; ++c) {
      const float v = s[first + c];
      const std::size_t at = i * n + c;
      if (bytes == 1) {
        dst[at] = static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
      } else if (bytes == 2) {
        const auto u =
            static_cast<unsigned short>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f));
        std::memcpy(dst + at * 2, &u, 2);
      } else {
        std::memcpy(dst + at * 4, &v, 4);
      }
    }
  }
}

// O formato do plugin -> float RGBA. Só alfa: cinza com o mesmo alfa.
void decode(const unsigned char* src, int bytes, int comps, video::CpuImage* dst) {
  const std::size_t pixels = pixelCount(*dst);
  const auto n = static_cast<std::size_t>(comps);
  for (std::size_t i = 0; i < pixels; ++i) {
    float* d = &dst->pixels[i * 4];
    d[3] = 1.0f;
    if (n == 1) {
      float v = 0.0f;
      if (bytes == 1) {
        v = static_cast<float>(src[i]) / 255.0f;
      } else if (bytes == 2) {
        unsigned short u = 0;
        std::memcpy(&u, src + i * 2, 2);
        v = static_cast<float>(u) / 65535.0f;
      } else {
        std::memcpy(&v, src + i * 4, 4);
      }
      d[0] = d[1] = d[2] = d[3] = v;
      continue;
    }
    for (std::size_t c = 0; c < n; ++c) {
      const std::size_t at = i * n + c;
      if (bytes == 1) {
        d[c] = static_cast<float>(src[at]) / 255.0f;
      } else if (bytes == 2) {
        unsigned short u = 0;
        std::memcpy(&u, src + at * 2, 2);
        d[c] = static_cast<float>(u) / 65535.0f;
      } else {
        std::memcpy(&d[c], src + at * 4, 4);
      }
    }
  }
}

void clear(video::CpuImage* img) {
  std::fill(img->pixels.begin(), img->pixels.end(), 0.0f);
}

}  // namespace

// --- Effect -----------------------------------------------------------------

Effect::Effect(Plugin* plugin, Kind kind) : plugin_(plugin), kind_(kind) {}

Effect::~Effect() = default;

Effect* Effect::from(OfxImageEffectHandle h) {
  auto* e = reinterpret_cast<Effect*>(h);
  return e != nullptr && e->magic_ == kMagic ? e : nullptr;
}

Clip* Clip::from(OfxImageClipHandle h) {
  auto* c = reinterpret_cast<Clip*>(h);
  return c != nullptr && c->magic_ == kMagic ? c : nullptr;
}

Clip* Effect::defineClip(const std::string& name) {
  if (Clip* c = clip(name)) {
    return c;
  }
  auto c = std::make_unique<Clip>(this, name);
  PropertySet& p = c->props;
  p.addString(kOfxPropType, kOfxTypeClip);
  p.addString(kOfxPropName, name);
  p.addString(kOfxPropLabel, name);
  p.addString(kOfxPropShortLabel, name);
  p.addString(kOfxPropLongLabel, name);
  p.addStrings(kOfxImageEffectPropSupportedComponents, {});
  p.addInt(kOfxImageEffectPropTemporalClipAccess, 0);
  p.addInt(kOfxImageClipPropOptional, 0);
  p.addString(kOfxImageClipPropFieldExtraction, kOfxImageFieldDoubled);
  p.addInt(kOfxImageClipPropIsMask, 0);
  p.addInt(kOfxImageEffectPropSupportsTiles, 1);
  clips_.push_back(std::move(c));
  return clips_.back().get();
}

Clip* Effect::clip(const std::string& name) {
  for (const auto& c : clips_) {
    if (c->name() == name) {
      return c.get();
    }
  }
  return nullptr;
}

OfxStatus Effect::clipImage(Clip* /*clip*/, double /*time*/, OfxPropertySetHandle* /*image*/) {
  return kOfxStatErrBadHandle;  // descritor
}

OfxStatus Effect::clipRegion(Clip* /*clip*/, double /*time*/, OfxRectD* /*bounds*/) {
  return kOfxStatErrBadHandle;
}

OfxStatus Effect::clipTexture(Clip* /*clip*/, double /*time*/, OfxPropertySetHandle* /*texture*/) {
  return kOfxStatErrBadHandle;
}

void Effect::releaseTexture(Image* texture) {
  releaseImage(texture);
}

Image* Effect::newImage() {
  const std::lock_guard<Mutex> lock(imagesMutex_);
  images_.push_back(std::make_unique<Image>());
  images_.back()->owner = this;
  return images_.back().get();
}

void Effect::releaseImage(Image* image) {
  const std::lock_guard<Mutex> lock(imagesMutex_);
  std::erase_if(images_, [&](const std::unique_ptr<Image>& i) { return i.get() == image; });
}

void Effect::releaseAllImages() {
  const std::lock_guard<Mutex> lock(imagesMutex_);
  images_.clear();
}

// --- Suíte de efeitos de imagem ---------------------------------------------

namespace {

OfxStatus getPropertySet(OfxImageEffectHandle effect, OfxPropertySetHandle* props) {
  Effect* e = Effect::from(effect);
  if (e == nullptr || props == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *props = e->props.handle();
  return kOfxStatOK;
}

OfxStatus getParamSet(OfxImageEffectHandle effect, OfxParamSetHandle* params) {
  Effect* e = Effect::from(effect);
  if (e == nullptr || params == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *params = e->params.handle();
  return kOfxStatOK;
}

OfxStatus clipDefine(OfxImageEffectHandle effect, const char* name, OfxPropertySetHandle* props) {
  Effect* e = Effect::from(effect);
  if (e == nullptr || name == nullptr || e->kind() != Effect::Kind::Descriptor) {
    return kOfxStatErrBadHandle;
  }
  Clip* c = e->defineClip(name);
  if (props != nullptr) {
    *props = c->props.handle();
  }
  return kOfxStatOK;
}

OfxStatus clipGetHandle(OfxImageEffectHandle effect, const char* name, OfxImageClipHandle* clip,
                        OfxPropertySetHandle* props) {
  Effect* e = Effect::from(effect);
  if (e == nullptr || name == nullptr) {
    return kOfxStatErrBadHandle;
  }
  Clip* c = e->clip(name);
  if (c == nullptr) {
    return kOfxStatErrUnknown;
  }
  if (clip != nullptr) {
    *clip = c->handle();
  }
  if (props != nullptr) {
    *props = c->props.handle();
  }
  return kOfxStatOK;
}

OfxStatus clipGetPropertySet(OfxImageClipHandle clip, OfxPropertySetHandle* props) {
  Clip* c = Clip::from(clip);
  if (c == nullptr || props == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *props = c->props.handle();
  return kOfxStatOK;
}

OfxStatus clipGetImage(OfxImageClipHandle clip, OfxTime time, const OfxRectD* /*region*/,
                       OfxPropertySetHandle* image) {
  Clip* c = Clip::from(clip);
  if (c == nullptr || image == nullptr) {
    return kOfxStatErrBadHandle;
  }
  return c->effect()->clipImage(c, time, image);
}

OfxStatus clipReleaseImage(OfxPropertySetHandle image) {
  PropertySet* p = PropertySet::from(image);
  if (p == nullptr || p->string(kOfxPropType) != kOfxTypeImage) {
    return kOfxStatErrBadHandle;
  }
  // Toda imagem com esse tipo foi criada pelo Effect::newImage.
  auto* img = static_cast<Image*>(p);
  img->owner->releaseImage(img);
  return kOfxStatOK;
}

OfxStatus clipGetRegionOfDefinition(OfxImageClipHandle clip, OfxTime time, OfxRectD* bounds) {
  Clip* c = Clip::from(clip);
  if (c == nullptr || bounds == nullptr) {
    return kOfxStatErrBadHandle;
  }
  return c->effect()->clipRegion(c, time, bounds);
}

int abortRender(OfxImageEffectHandle effect) {
  Effect* e = Effect::from(effect);
  return e != nullptr && e->aborted() ? 1 : 0;
}

struct ImageMemory {
  static constexpr std::uint32_t kMagic = 0x4E4D454Du;  // "NMEM"
  std::uint32_t magic = kMagic;
  std::vector<unsigned char> bytes;
};

OfxStatus imageMemoryAlloc(OfxImageEffectHandle /*effect*/, std::size_t bytes,
                           OfxImageMemoryHandle* memory) {
  if (memory == nullptr) {
    return kOfxStatErrBadHandle;
  }
  auto* m = new ImageMemory;  // NOLINT(cppcoreguidelines-owning-memory): o plugin libera
  m->bytes.resize(std::max<std::size_t>(bytes, 1));
  *memory = reinterpret_cast<OfxImageMemoryHandle>(m);
  return kOfxStatOK;
}

ImageMemory* memoryFrom(OfxImageMemoryHandle h) {
  auto* m = reinterpret_cast<ImageMemory*>(h);
  return m != nullptr && m->magic == ImageMemory::kMagic ? m : nullptr;
}

OfxStatus imageMemoryFree(OfxImageMemoryHandle memory) {
  ImageMemory* m = memoryFrom(memory);
  if (m == nullptr) {
    return kOfxStatErrBadHandle;
  }
  m->magic = 0;
  delete m;  // NOLINT(cppcoreguidelines-owning-memory)
  return kOfxStatOK;
}

OfxStatus imageMemoryLock(OfxImageMemoryHandle memory, void** data) {
  ImageMemory* m = memoryFrom(memory);
  if (m == nullptr || data == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *data = m->bytes.data();
  return kOfxStatOK;
}

OfxStatus imageMemoryUnlock(OfxImageMemoryHandle memory) {
  return memoryFrom(memory) == nullptr ? kOfxStatErrBadHandle : kOfxStatOK;
}

const OfxImageEffectSuiteV1 kImageEffectSuite = {
    getPropertySet,     getParamSet,      clipDefine,       clipGetHandle,
    clipGetPropertySet, clipGetImage,     clipReleaseImage, clipGetRegionOfDefinition,
    abortRender,        imageMemoryAlloc, imageMemoryFree,  imageMemoryLock,
    imageMemoryUnlock};

// --- Suíte de renderização OpenGL -------------------------------------------

// O formato e a região pedidos não mudam nada: a textura é sempre float RGBA
// com a imagem inteira.
OfxStatus clipLoadTexture(OfxImageClipHandle clip, OfxTime time, const char* /*format*/,
                          const OfxRectD* /*region*/, OfxPropertySetHandle* texture) {
  Clip* c = Clip::from(clip);
  if (c == nullptr || texture == nullptr) {
    return kOfxStatErrBadHandle;
  }
  return c->effect()->clipTexture(c, time, texture);
}

OfxStatus clipFreeTexture(OfxPropertySetHandle texture) {
  PropertySet* p = PropertySet::from(texture);
  if (p == nullptr || p->string(kOfxPropType) != kOfxTypeImage) {
    return kOfxStatErrBadHandle;
  }
  auto* img = static_cast<Image*>(p);
  img->owner->releaseTexture(img);
  return kOfxStatOK;
}

OfxStatus flushResources() {
  return kOfxStatReplyDefault;  // o host não guarda nada na GPU entre renderizações
}

const OfxImageEffectOpenGLRenderSuiteV1 kOpenGlRenderSuite = {clipLoadTexture, clipFreeTexture,
                                                              flushResources};

}  // namespace

const OfxImageEffectSuiteV1* imageEffectSuite() {
  return &kImageEffectSuite;
}

const OfxImageEffectOpenGLRenderSuiteV1* openGlRenderSuite() {
  return &kOpenGlRenderSuite;
}

// --- Instance ---------------------------------------------------------------

Instance::Instance(Plugin* plugin, Setup setup)
    : Effect(plugin, Kind::Instance), setup_(std::move(setup)) {}

std::unique_ptr<Instance> Instance::create(Plugin* plugin, const Setup& setup,
                                           const video::EffectRef& effect, std::string* error) {
  std::unique_ptr<Instance> i(new Instance(plugin, setup));  // NOLINT: construtor privado
  if (!i->start(effect, error)) {
    return nullptr;
  }
  return i;
}

bool Instance::start(const video::EffectRef& effect, std::string* error) {
  Plugin* p = plugin();
  const std::lock_guard<std::recursive_mutex> lock(p->mutex());
  Effect* d = p->contextDescriptor(setup_.context, error);
  if (d == nullptr) {
    return false;
  }
  const double fps = setup_.rate.den > 0 ? static_cast<double>(setup_.rate.num) /
                                               static_cast<double>(setup_.rate.den)
                                         : 30.0;
  const double first = static_cast<double>(setup_.firstFrame);
  const double last = first + static_cast<double>(std::max<std::int64_t>(setup_.frames, 1) - 1);
  props.merge(d->props);
  props.addString(kOfxImageEffectPropContext, setup_.context);
  props.addPointer(kOfxPropInstanceData, nullptr);
  props.addDoubles(kOfxImageEffectPropProjectSize,
                   {static_cast<double>(setup_.width), static_cast<double>(setup_.height)});
  props.addDoubles(kOfxImageEffectPropProjectOffset, {0.0, 0.0});
  props.addDoubles(kOfxImageEffectPropProjectExtent,
                   {static_cast<double>(setup_.width), static_cast<double>(setup_.height)});
  props.addDouble(kOfxImageEffectPropProjectPixelAspectRatio, 1.0);
  props.addDouble(kOfxImageEffectInstancePropEffectDuration, last - first + 1.0);
  props.addInt(kOfxImageEffectInstancePropSequentialRender, 0);
  props.addDouble(kOfxImageEffectPropFrameRate, fps);
  props.addInt(kOfxPropIsInteractive, 0);
  const double project[2] = {static_cast<double>(setup_.width), static_cast<double>(setup_.height)};
  params.copyFrom(d->params, setup_.rate, project);
  for (const auto& dc : d->clips()) {
    defineClip(dc->name());
  }
  const std::string main = mainInput();
  for (const auto& dc : d->clips()) {
    Clip* c = clip(dc->name());
    c->props.merge(dc->props);
    const bool general =
        setup_.context == kOfxImageEffectContextGeneral &&
        (dc->name() == main || std::find(setup_.connected.begin(), setup_.connected.end(),
                                         dc->name()) != setup_.connected.end());
    const bool connected = dc->name() == kOfxImageEffectOutputClipName || general ||
                           (setup_.context == kOfxImageEffectContextFilter &&
                            dc->name() == kOfxImageEffectSimpleSourceClipName) ||
                           (setup_.context == kOfxImageEffectContextTransition &&
                            (dc->name() == kOfxImageEffectTransitionSourceFromClipName ||
                             dc->name() == kOfxImageEffectTransitionSourceToClipName));
    PropertySet& cp = c->props;
    cp.addString(kOfxImageEffectPropPixelDepth, kOfxBitDepthFloat);
    cp.addString(kOfxImageEffectPropComponents, kOfxImageComponentRGBA);
    cp.addString(kOfxImageClipPropUnmappedPixelDepth, kOfxBitDepthFloat);
    cp.addString(kOfxImageClipPropUnmappedComponents, kOfxImageComponentRGBA);
    cp.addString(kOfxImageEffectPropPreMultiplication, kOfxImageUnPreMultiplied);
    cp.addDouble(kOfxImagePropPixelAspectRatio, 1.0);
    cp.addDouble(kOfxImageEffectPropFrameRate, fps);
    cp.addDoubles(kOfxImageEffectPropFrameRange, {first, last});
    cp.addString(kOfxImageClipPropFieldOrder, kOfxImageFieldNone);
    cp.addInt(kOfxImageClipPropConnected, connected ? 1 : 0);
    cp.addDoubles(kOfxImageEffectPropUnmappedFrameRange, {first, last});
    cp.addDouble(kOfxImageEffectPropUnmappedFrameRate, fps);
    cp.addInt(kOfxImageClipPropContinuousSamples, 0);
  }
  // Os valores do projeto entram antes do CreateInstance.
  for (const video::ParamSetting& s : effect.params) {
    if (Param* prm = params.find(s.name)) {
      if (prm->isText()) {
        prm->setText(s.text);
      } else {
        prm->setNumbers(s.numbers);
      }
    }
  }
  for (const video::ParamCurve& c : effect.curves) {
    if (Param* prm = params.find(c.name)) {
      prm->setCurve(c.component, c.points);
    }
  }
  const OfxStatus s = p->action(kOfxActionCreateInstance, handle(), nullptr, nullptr);
  if (!ok(s)) {
    *error = std::format("{}: CreateInstance falhou ({})", p->id(), s);
    return false;
  }
  created_ = true;
  if (!clipPreferences(error)) {
    return false;
  }
  if (setup_.context == kOfxImageEffectContextGenerator) {
    PropertySet out;
    out.addDoubles(kOfxImageEffectPropFrameRange, {first, last});
    if (p->action(kOfxImageEffectActionGetTimeDomain, handle(), nullptr, &out) == kOfxStatOK) {
      timeDomain_ = std::make_pair(out.number(kOfxImageEffectPropFrameRange, 0),
                                   out.number(kOfxImageEffectPropFrameRange, 1));
    }
  }
  return true;
}

std::string Instance::mainInput() const {
  if (setup_.context != kOfxImageEffectContextGeneral) {
    return kOfxImageEffectSimpleSourceClipName;
  }
  std::string first;
  for (const auto& c : clips()) {
    if (c->name() == kOfxImageEffectSimpleSourceClipName) {
      return c->name();
    }
    if (first.empty() && c->name() != kOfxImageEffectOutputClipName) {
      first = c->name();
    }
  }
  return first;
}

bool Instance::clipPreferences(std::string* error) {
  Plugin* p = plugin();
  const std::string depth = bestDepth(props);
  if (depth.empty()) {
    *error = std::format("{}: nenhuma profundidade de cor que o host converta", p->id());
    return false;
  }
  PropertySet out;
  for (const auto& c : clips()) {
    const std::string comps = bestComponents(c->props);
    if (comps.empty()) {
      if (c->props.integer(kOfxImageClipPropConnected) != 0) {
        *error = std::format("{}: o clip {} não aceita RGBA nem RGB", p->id(), c->name());
        return false;
      }
      continue;
    }
    out.addString(("OfxImageClipPropComponents_" + c->name()).c_str(), comps);
    out.addString(("OfxImageClipPropDepth_" + c->name()).c_str(), depth);
    out.addDouble(("OfxImageClipPropPAR_" + c->name()).c_str(), 1.0);
  }
  out.addDouble(kOfxImageEffectPropFrameRate, props.number(kOfxImageEffectPropFrameRate));
  out.addString(kOfxImageClipPropFieldOrder, kOfxImageFieldNone);
  out.addString(kOfxImageEffectPropPreMultiplication, kOfxImageUnPreMultiplied);
  out.addInt(kOfxImageClipPropContinuousSamples, 0);
  out.addInt(kOfxImageEffectFrameVarying, 0);
  const OfxStatus s = p->action(kOfxImageEffectActionGetClipPreferences, handle(), nullptr, &out);
  if (!ok(s)) {
    *error = std::format("{}: GetClipPreferences falhou ({})", p->id(), s);
    return false;
  }
  for (const auto& c : clips()) {
    const std::string comps = out.string(("OfxImageClipPropComponents_" + c->name()).c_str());
    const std::string d = out.string(("OfxImageClipPropDepth_" + c->name()).c_str());
    if (comps.empty()) {
      continue;
    }
    if (!knownComponents(comps) || !knownDepth(d)) {
      *error = std::format("{}: o clip {} pediu {} {}", p->id(), c->name(), comps, d);
      return false;
    }
    c->props.addString(kOfxImageEffectPropComponents, comps);
    c->props.addString(kOfxImageEffectPropPixelDepth, d);
  }
  const std::string premult =
      out.string(kOfxImageEffectPropPreMultiplication, 0, kOfxImageUnPreMultiplied);
  outputPremultiplied_ = premult == kOfxImagePreMultiplied;
  if (Clip* o = clip(kOfxImageEffectOutputClipName)) {
    o->props.addString(kOfxImageEffectPropPreMultiplication, premult);
  }
  return true;
}

PropertySet Instance::sequenceArgs(const double scale[2]) const {
  PropertySet seq;
  const auto first = static_cast<double>(setup_.firstFrame);
  seq.addDoubles(
      kOfxImageEffectPropFrameRange,
      {first, first + static_cast<double>(std::max<std::int64_t>(setup_.frames, 1) - 1)});
  seq.addDouble(kOfxImageEffectPropFrameStep, 1.0);
  seq.addInt(kOfxPropIsInteractive, 0);
  seq.addDoubles(kOfxImageEffectPropRenderScale, {scale[0], scale[1]});
  seq.addInt(kOfxImageEffectPropSequentialRenderStatus, 0);
  seq.addInt(kOfxImageEffectPropInteractiveRenderStatus, 0);
  seq.addInt(kOfxImageEffectPropOpenGLEnabled, glSequence_ ? 1 : 0);
  return seq;
}

void Instance::endSequence() {
  if (inSequence_) {
    PropertySet in = sequenceArgs(sequenceScale_);
    plugin()->action(kOfxImageEffectActionEndSequenceRender, handle(), &in, nullptr);
    inSequence_ = false;
  }
}

bool Instance::wantsOpenGl() const {
  const std::string s = props.string(kOfxImageEffectPropOpenGLRenderSupported, 0, "false");
  return (s == "true" || s == "needed") && gl::info().available;
}

bool Instance::needsOpenGl() const {
  return props.string(kOfxImageEffectPropOpenGLRenderSupported, 0, "false") == "needed" ||
         props.string(kCpuRenderSupported, 0, "true") == "false";
}

Instance::~Instance() {
  if (!created_) {
    return;
  }
  try {
    Plugin* p = plugin();
    const std::lock_guard<std::recursive_mutex> lock(p->mutex());
    {
      // O fim da sequência e o desligamento do OpenGL, com o contexto da
      // instância corrente, como no começo.
      std::optional<gl::Context::Scope> scope;
      if (gl_ != nullptr) {
        scope.emplace(*gl_);
      }
      endSequence();
      if (glAttached_) {
        p->action(kOfxActionOpenGLContextDetached, handle(), nullptr, nullptr);
      }
    }
    p->action(kOfxActionDestroyInstance, handle(), nullptr, nullptr);
    releaseAllImages();
  } catch (...) {
    // Sem memória para os argumentos ou a trava falhou: a instância fica
    // sem o DestroyInstance, que o Unload do binário recolhe no fim.
    OutputDebugStringA("NAAR: instância OFX não destruída\n");
  }
}

void Instance::purge() {
  Plugin* p = plugin();
  const std::lock_guard<std::recursive_mutex> lock(p->mutex());
  p->action(kOfxActionPurgeCaches, handle(), nullptr, nullptr);
}

void Instance::changed(const std::string& param, double time, const char* why) {
  Plugin* p = plugin();
  const std::lock_guard<std::recursive_mutex> lock(p->mutex());
  PropertySet reason;
  reason.addString(kOfxPropChangeReason, why);
  PropertySet in;
  in.addString(kOfxPropType, kOfxTypeParameter);
  in.addString(kOfxPropName, param);
  in.addString(kOfxPropChangeReason, why);
  in.addDouble(kOfxPropTime, time);
  in.addDoubles(kOfxImageEffectPropRenderScale, {1.0, 1.0});
  p->action(kOfxActionBeginInstanceChanged, handle(), &reason, nullptr);
  p->action(kOfxActionInstanceChanged, handle(), &in, nullptr);
  p->action(kOfxActionEndInstanceChanged, handle(), &reason, nullptr);
}

void Instance::sync() {
  Plugin* p = plugin();
  const std::lock_guard<std::recursive_mutex> lock(p->mutex());
  p->action(kOfxActionSyncPrivateData, handle(), nullptr, nullptr);
}

Instance::Plane* Instance::plane(Clip* clip) {
  const auto it = planes_.find(clip);
  return it == planes_.end() ? nullptr : &it->second;
}

void* Instance::prepare(Plane& p, int* rowBytes) {
  video::CpuImage* img = p.output != nullptr ? p.output : const_cast<video::CpuImage*>(p.input);
  const int bytes = bytesPerComponent(p.depth);
  const int comps = componentCount(p.components);
  *rowBytes = img->width * bytes * comps;
  if (bytes == 4 && comps == 4) {
    return img->pixels.data();  // float RGBA: a própria imagem
  }
  if (!p.prepared) {
    p.buffer.assign(static_cast<std::size_t>(*rowBytes) * static_cast<std::size_t>(img->height), 0);
    if (p.input != nullptr) {
      encode(*p.input, bytes, comps, p.buffer.data());
    }
    p.prepared = true;
  }
  return p.buffer.data();
}

void Instance::finishOutput(Plane& p) const {
  const int bytes = bytesPerComponent(p.depth);
  const int comps = componentCount(p.components);
  if ((bytes != 4 || comps != 4) && p.prepared) {
    decode(p.buffer.data(), bytes, comps, p.output);
  }
  unpremultiply(p.output);
}

void Instance::unpremultiply(video::CpuImage* out) const {
  if (!outputPremultiplied_) {
    return;
  }
  for (std::size_t i = 0; i < out->pixels.size(); i += 4) {
    const float a = out->pixels[i + 3];
    if (a > 0.0f) {
      out->pixels[i] /= a;
      out->pixels[i + 1] /= a;
      out->pixels[i + 2] /= a;
    }
  }
}

OfxStatus Instance::clipImage(Clip* clip, double time, OfxPropertySetHandle* image) {
  const std::lock_guard<std::mutex> lock(planesMutex_);
  if (!rendering_) {
    return kOfxStatFailed;  // fora da renderização não há imagem
  }
  Plane* p = plane(clip);
  if (p == nullptr) {
    return kOfxStatFailed;  // clip não conectado
  }
  int rowBytes = 0;
  void* data = prepare(*p, &rowBytes);
  const video::CpuImage& img = p->output != nullptr ? *p->output : *p->input;
  Image* out = newImage();
  out->addString(kOfxPropType, kOfxTypeImage);
  out->addString(kOfxImageEffectPropPixelDepth, p->depth);
  out->addString(kOfxImageEffectPropComponents, p->components);
  out->addString(
      kOfxImageEffectPropPreMultiplication,
      clip->props.string(kOfxImageEffectPropPreMultiplication, 0, kOfxImageUnPreMultiplied));
  out->addDoubles(kOfxImageEffectPropRenderScale, {scale_[0], scale_[1]});
  out->addDouble(kOfxImagePropPixelAspectRatio, 1.0);
  out->addPointer(kOfxImagePropData, data);
  out->addInts(kOfxImagePropBounds, {0, 0, img.width, img.height});
  out->addInts(kOfxImagePropRegionOfDefinition, {0, 0, img.width, img.height});
  out->addInt(kOfxImagePropRowBytes, rowBytes);
  out->addString(kOfxImagePropField, kOfxImageFieldNone);
  out->addString(kOfxImagePropUniqueIdentifier,
                 std::format("{}:{}:{}", clip->name(), time, ++imageCount_));
  *image = out->handle();
  return kOfxStatOK;
}

OfxStatus Instance::clipTexture(Clip* clip, double time, OfxPropertySetHandle* texture) {
  const std::lock_guard<std::mutex> lock(planesMutex_);
  if (!rendering_ || !glRendering_) {
    return kOfxStatFailed;  // só na renderização por OpenGL
  }
  Plane* p = plane(clip);
  if (p == nullptr) {
    return kOfxStatFailed;  // clip não conectado
  }
  Image* out = newImage();
  std::vector<int> bounds;
  unsigned index = 0;
  if (p->output != nullptr) {
    // A saída já é o alvo do desenho (Context::beginOutput).
    index = glOutput_;
    bounds = {glWindow_[0], glWindow_[1], glWindow_[2], glWindow_[3]};
  } else {
    index = gl_->upload(*p->input);
    if (index == 0) {
      releaseImage(out);
      return kOfxStatErrMemory;
    }
    out->texture = index;
    glTextures_.push_back(index);
    bounds = {0, 0, p->input->width, p->input->height};
  }
  out->addString(kOfxPropType, kOfxTypeImage);
  out->addInt(kOfxImageEffectPropOpenGLTextureIndex, static_cast<int>(index));
  out->addInt(kOfxImageEffectPropOpenGLTextureTarget, kTexture2D);
  out->addString(kOfxImageEffectPropPixelDepth, kOfxBitDepthFloat);
  out->addString(kOfxImageEffectPropComponents, kOfxImageComponentRGBA);
  out->addString(
      kOfxImageEffectPropPreMultiplication,
      clip->props.string(kOfxImageEffectPropPreMultiplication, 0, kOfxImageUnPreMultiplied));
  out->addDoubles(kOfxImageEffectPropRenderScale, {scale_[0], scale_[1]});
  out->addDouble(kOfxImagePropPixelAspectRatio, 1.0);
  out->addInts(kOfxImagePropBounds, bounds);
  out->addInts(kOfxImagePropRegionOfDefinition, bounds);
  out->addInt(kOfxImagePropRowBytes, (bounds[2] - bounds[0]) * 16);
  out->addString(kOfxImagePropField, kOfxImageFieldNone);
  out->addString(kOfxImagePropUniqueIdentifier,
                 std::format("{}:{}:{}", clip->name(), time, ++imageCount_));
  *texture = out->handle();
  return kOfxStatOK;
}

void Instance::releaseTexture(Image* texture) {
  {
    const std::lock_guard<std::mutex> lock(planesMutex_);
    if (texture->texture != 0) {
      gl::Context::destroy(texture->texture);
      std::erase(glTextures_, texture->texture);
    }
  }
  releaseImage(texture);
}

OfxStatus Instance::clipRegion(Clip* /*clip*/, double /*time*/, OfxRectD* bounds) {
  *bounds = {0.0, 0.0, static_cast<double>(setup_.width), static_cast<double>(setup_.height)};
  return kOfxStatOK;
}

OfxStatus Instance::renderWindow(double time, const int window[4], double sx, double sy) {
  PropertySet in;
  in.addDouble(kOfxPropTime, time);
  in.addString(kOfxImageEffectPropFieldToRender, kOfxImageFieldNone);
  in.addInts(kOfxImageEffectPropRenderWindow, {window[0], window[1], window[2], window[3]});
  in.addDoubles(kOfxImageEffectPropRenderScale, {sx, sy});
  in.addInt(kOfxImageEffectPropSequentialRenderStatus, 0);
  in.addInt(kOfxImageEffectPropInteractiveRenderStatus, 0);
  in.addInt(kOfxImageEffectPropRenderQualityDraft, 0);
  in.addInt(kOfxImageEffectPropOpenGLEnabled, glRendering_ ? 1 : 0);
  return plugin()->action(kOfxImageEffectActionRender, handle(), &in, nullptr);
}

OfxStatus Instance::renderOpenGl(double time, const int window[4], double sx, double sy,
                                 video::CpuImage* out, std::string* error) {
  const unsigned target = gl_->beginOutput(window[2] - window[0], window[3] - window[1]);
  if (target == 0) {
    *error = std::format("{}: framebuffer OpenGL incompleto", plugin()->id());
    return kOfxStatFailed;
  }
  {
    const std::lock_guard<std::mutex> lock(planesMutex_);
    glRendering_ = true;
    glOutput_ = target;
    std::copy(window, window + 4, glWindow_);
  }
  const OfxStatus s = renderWindow(time, window, sx, sy);
  if (s == kOfxStatOK) {
    gl_->readOutput(out, window[0], window[1]);
  }
  {
    // Entradas que o plugin não devolveu.
    const std::lock_guard<std::mutex> lock(planesMutex_);
    for (const unsigned t : glTextures_) {
      gl::Context::destroy(t);
    }
    glTextures_.clear();
    glRendering_ = false;
    glOutput_ = 0;
  }
  gl_->endOutput();
  if (s == kOfxStatOK) {
    unpremultiply(out);
  }
  return s;
}

namespace {

// Uma faixa do quadro por thread, quando o plugin pede que o host divida.
struct Strips {
  Instance* self = nullptr;
  OfxStatus (Instance::*render)(double, const int[4], double, double) = nullptr;
  double time = 0.0;
  int window[4] = {0, 0, 0, 0};
  double sx = 1.0;
  double sy = 1.0;
  std::atomic<int> failed{0};
};

}  // namespace

bool Instance::render(double time, double progress, const video::CpuImage* a,
                      const video::CpuImage* b, video::CpuImage* out, std::string* error,
                      std::span<const video::EffectInputImage> extras) {
  Plugin* p = plugin();
  const std::lock_guard<std::recursive_mutex> instanceLock(renderMutex_);
  // "unsafe": uma renderização por vez no plugin inteiro.
  std::unique_lock<std::recursive_mutex> pluginLock(p->mutex(), std::defer_lock);
  if (p->renderUnsafe()) {
    pluginLock.lock();
  }
  if (timeDomain_ && (time < timeDomain_->first || time > timeDomain_->second)) {
    clear(out);
    return true;
  }
  // Por OpenGL quando o plugin renderiza por ele e há OpenGL 3.0; o contexto
  // da instância fica corrente nesta thread até o fim.
  const bool useGl = wantsOpenGl();
  if (!useGl && needsOpenGl()) {
    *error = std::format("{}: só renderiza por OpenGL, e não há OpenGL 3.0 ({})", p->id(),
                         gl::info().reason);
    return false;
  }
  std::optional<gl::Context::Scope> glScope;
  if (useGl) {
    if (gl_ == nullptr) {
      std::string why;
      gl_ = gl::Context::create(&why);
      if (gl_ == nullptr) {
        *error = std::format("{}: OpenGL: {}", p->id(), why);
        return false;
      }
    }
    glScope.emplace(*gl_);
    if (!glScope->ok()) {
      *error = std::format("{}: o contexto OpenGL não ficou corrente", p->id());
      return false;
    }
    if (!glAttached_) {
      const std::lock_guard<std::recursive_mutex> lock(p->mutex());
      const OfxStatus s = p->action(kOfxActionOpenGLContextAttached, handle(), nullptr, nullptr);
      if (!ok(s)) {
        *error = std::format("{}: OpenGLContextAttached falhou ({})", p->id(), s);
        return false;
      }
      glAttached_ = true;
    }
  }
  const double sx = static_cast<double>(out->width) / std::max(setup_.width, 1);
  const double sy = static_cast<double>(out->height) / std::max(setup_.height, 1);
  if (!inSequence_ || sequenceScale_[0] != sx || sequenceScale_[1] != sy || glSequence_ != useGl) {
    const std::lock_guard<std::recursive_mutex> lock(p->mutex());
    endSequence();
    glSequence_ = useGl;
    const double scale[2] = {sx, sy};
    PropertySet begin = sequenceArgs(scale);
    const OfxStatus s =
        p->action(kOfxImageEffectActionBeginSequenceRender, handle(), &begin, nullptr);
    if (!ok(s)) {
      *error = std::format("{}: BeginSequenceRender falhou ({})", p->id(), s);
      return false;
    }
    inSequence_ = true;
    sequenceScale_[0] = sx;
    sequenceScale_[1] = sy;
  }
  Param* transition = setup_.context == kOfxImageEffectContextTransition
                          ? params.find(kOfxImageEffectTransitionParamName)
                          : nullptr;
  if (transition != nullptr) {
    transition->force(progress);
  }
  {
    const std::lock_guard<std::mutex> lock(planesMutex_);
    planes_.clear();
    const auto add = [&](const char* name, const video::CpuImage* input, video::CpuImage* output) {
      if (Clip* c = clip(name)) {
        Plane pl;
        pl.input = input;
        pl.output = output;
        pl.depth = c->props.string(kOfxImageEffectPropPixelDepth, 0, kOfxBitDepthFloat);
        pl.components = c->props.string(kOfxImageEffectPropComponents, 0, kOfxImageComponentRGBA);
        planes_.emplace(c, std::move(pl));
      }
    };
    add(kOfxImageEffectOutputClipName, nullptr, out);
    if (setup_.context == kOfxImageEffectContextGeneral) {
      if (a != nullptr) {
        add(mainInput().c_str(), a, nullptr);
      }
      for (const video::EffectInputImage& x : extras) {
        if (x.image != nullptr) {
          add(x.clip.c_str(), x.image, nullptr);
        }
      }
    } else if (setup_.context == kOfxImageEffectContextFilter && a != nullptr) {
      add(kOfxImageEffectSimpleSourceClipName, a, nullptr);
    } else if (setup_.context == kOfxImageEffectContextTransition && a != nullptr && b != nullptr) {
      add(kOfxImageEffectTransitionSourceFromClipName, a, nullptr);
      add(kOfxImageEffectTransitionSourceToClipName, b, nullptr);
    }
    rendering_ = true;
    scale_[0] = sx;
    scale_[1] = sy;
  }
  const auto finish = [&](bool result) {
    {
      const std::lock_guard<std::mutex> lock(planesMutex_);
      rendering_ = false;
      planes_.clear();
    }
    releaseAllImages();
    if (transition != nullptr) {
      transition->force(std::nullopt);
    }
    return result;
  };

  // Região de definição: fora dela a saída é transparente.
  PropertySet rodIn;
  rodIn.addDouble(kOfxPropTime, time);
  rodIn.addDoubles(kOfxImageEffectPropRenderScale, {sx, sy});
  PropertySet rodOut;
  rodOut.addDoubles(
      kOfxImageEffectPropRegionOfDefinition,
      {0.0, 0.0, static_cast<double>(setup_.width), static_cast<double>(setup_.height)});
  p->action(kOfxImageEffectActionGetRegionOfDefinition, handle(), &rodIn, &rodOut);
  const auto edge = [&](int index, double scale, bool up, int limit) {
    const double v = rodOut.number(kOfxImageEffectPropRegionOfDefinition, index) * scale;
    const double r = up ? std::ceil(v) : std::floor(v);
    return static_cast<int>(std::clamp(r, 0.0, static_cast<double>(limit)));
  };
  const int window[4] = {edge(0, sx, false, out->width), edge(1, sy, false, out->height),
                         edge(2, sx, true, out->width), edge(3, sy, true, out->height)};
  // O plugin preenche a janela inteira; fora dela, transparente.
  if (window[0] > 0 || window[1] > 0 || window[2] < out->width || window[3] < out->height) {
    clear(out);
  }
  if (window[2] <= window[0] || window[3] <= window[1]) {
    return finish(true);
  }
  // Regiões de interesse: o host entrega a imagem inteira de cada entrada.
  const std::vector<double> roi = {window[0] / sx, window[1] / sy, window[2] / sx, window[3] / sy};
  PropertySet roiIn;
  roiIn.addDouble(kOfxPropTime, time);
  roiIn.addDoubles(kOfxImageEffectPropRenderScale, {sx, sy});
  roiIn.addDoubles(kOfxImageEffectPropRegionOfInterest, roi);
  PropertySet roiOut;
  for (const auto& c : clips()) {
    if (c->name() != kOfxImageEffectOutputClipName) {
      roiOut.addDoubles(("OfxImageClipPropRoI_" + c->name()).c_str(), roi);
    }
  }
  p->action(kOfxImageEffectActionGetRegionsOfInterest, handle(), &roiIn, &roiOut);

  // Identidade: copia a entrada que o plugin indicar.
  PropertySet idIn;
  idIn.addDouble(kOfxPropTime, time);
  idIn.addString(kOfxImageEffectPropFieldToRender, kOfxImageFieldNone);
  idIn.addInts(kOfxImageEffectPropRenderWindow, {window[0], window[1], window[2], window[3]});
  idIn.addDoubles(kOfxImageEffectPropRenderScale, {sx, sy});
  PropertySet idOut;
  idOut.addString(kOfxPropName, "");
  idOut.addDouble(kOfxPropTime, time);
  if (p->action(kOfxImageEffectActionIsIdentity, handle(), &idIn, &idOut) == kOfxStatOK) {
    if (Clip* c = clip(idOut.string(kOfxPropName))) {
      const Plane* pl = plane(c);
      if (pl != nullptr && pl->input != nullptr && pl->input->width == out->width &&
          pl->input->height == out->height) {
        out->pixels = pl->input->pixels;
        return finish(true);
      }
    }
  }

  OfxStatus status = kOfxStatOK;
  const int rows = window[3] - window[1];
  if (useGl) {
    status = renderOpenGl(time, window, sx, sy, out, error);
    if (status != kOfxStatOK) {
      if (error->empty()) {
        *error = std::format("{}: Render por OpenGL falhou ({})", p->id(), status);
      }
      return finish(false);
    }
    return finish(true);
  }
  if (p->hostFrameThreading() && p->renderFullySafe() && rows >= 64) {
    // O plugin pediu que o host divida o quadro: faixas em paralelo.
    Strips strips;
    strips.self = this;
    strips.render = &Instance::renderWindow;
    strips.time = time;
    std::copy(window, window + 4, strips.window);
    strips.sx = sx;
    strips.sy = sy;
    const auto* mt = static_cast<const OfxMultiThreadSuiteV1*>(
        hostStruct()->fetchSuite(hostStruct()->host, kOfxMultiThreadSuite, 1));
    unsigned n = 1;
    mt->multiThreadNumCPUs(&n);
    n = std::clamp(n, 1u, static_cast<unsigned>(rows / 32));
    mt->multiThread(
        [](unsigned i, unsigned count, void* arg) {
          auto* s = static_cast<Strips*>(arg);
          const long long h = s->window[3] - s->window[1];
          const int w[4] = {s->window[0], s->window[1] + static_cast<int>(h * i / count),
                            s->window[2], s->window[1] + static_cast<int>(h * (i + 1) / count)};
          if ((s->self->*(s->render))(s->time, w, s->sx, s->sy) != kOfxStatOK) {
            s->failed = 1;
          }
        },
        n, &strips);
    status = strips.failed != 0 ? kOfxStatFailed : kOfxStatOK;
  } else {
    status = renderWindow(time, window, sx, sy);
  }
  if (status != kOfxStatOK) {
    *error = std::format("{}: Render falhou ({})", p->id(), status);
    return finish(false);
  }
  {
    const std::lock_guard<std::mutex> lock(planesMutex_);
    if (Clip* o = clip(kOfxImageEffectOutputClipName)) {
      if (Plane* pl = plane(o)) {
        finishOutput(*pl);
      }
    }
  }
  return finish(true);
}

}  // namespace naar::ofx
