#include "ofx/overlay.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <string>
#include <utility>

#include "ofx/instance.h"
#include "ofx/plugin.h"

namespace naar::ofx {

namespace {

// Removida do OFX 1.4, mas plugins compilados com cabeçalhos antigos ainda a
// leem: o tamanho da área em pixels.
constexpr const char* kViewportSize = "OfxInteractPropViewportSize";

OfxStatus interactSwapBuffers(OfxInteractHandle handle) {
  return Interact::from(handle) != nullptr ? kOfxStatOK : kOfxStatErrBadHandle;
}

OfxStatus interactRedraw(OfxInteractHandle handle) {
  Interact* i = Interact::from(handle);
  if (i == nullptr) {
    return kOfxStatErrBadHandle;
  }
  if (i->owner != nullptr) {
    i->owner->requestRedraw();
  }
  return kOfxStatOK;
}

OfxStatus interactGetPropertySet(OfxInteractHandle handle, OfxPropertySetHandle* props) {
  Interact* i = Interact::from(handle);
  if (i == nullptr || props == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *props = i->props.handle();
  return kOfxStatOK;
}

const OfxInteractSuiteV1 kInteractSuite = {interactSwapBuffers, interactRedraw,
                                           interactGetPropertySet};

// O ponto de entrada do overlay, guardado pelo plugin como ponteiro.
OfxPluginEntryPoint* entryOf(const Effect* effect) {
  if (effect == nullptr) {
    return nullptr;
  }
  void* raw = effect->props.pointer(kOfxImageEffectPluginPropOverlayInteractV1);
  OfxPluginEntryPoint* entry = nullptr;
  static_assert(sizeof(entry) == sizeof(raw));
  std::memcpy(static_cast<void*>(&entry), static_cast<const void*>(&raw), sizeof(entry));
  return entry;
}

// Os valores de todos os parâmetros, para ver o que o plugin mudou.
std::vector<std::pair<std::vector<double>, std::string>> snapshot(const ParamSet& params) {
  std::vector<std::pair<std::vector<double>, std::string>> out;
  out.reserve(params.all().size());
  for (const auto& p : params.all()) {
    out.emplace_back(p->numbers(), p->text());
  }
  return out;
}

std::uint8_t toByte(float v) {
  return static_cast<std::uint8_t>(std::lrintf(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

}  // namespace

Interact* Interact::from(OfxInteractHandle h) {
  auto* i = reinterpret_cast<Interact*>(h);
  return i != nullptr && i->magic == kMagic ? i : nullptr;
}

const OfxInteractSuiteV1* interactSuite() {
  return &kInteractSuite;
}

Overlay::Overlay(Instance* instance, OfxPluginEntryPoint* entry)
    : instance_(instance), entry_(entry) {
  descriptor_.owner = this;
  interact_.owner = this;
}

std::unique_ptr<Overlay> Overlay::create(Instance* instance, std::string* error) {
  Plugin* p = instance->plugin();
  std::string ignored;
  OfxPluginEntryPoint* entry = entryOf(p->contextDescriptor(instance->context(), &ignored));
  if (entry == nullptr) {
    entry = entryOf(p->descriptor());
  }
  if (entry == nullptr) {
    return nullptr;  // sem overlay
  }
  std::unique_ptr<Overlay> o(new Overlay(instance, entry));  // NOLINT: construtor privado

  PropertySet& d = o->descriptor_.props;
  d.addInt(kOfxInteractPropHasAlpha, 1);
  d.addInt(kOfxInteractPropBitDepth, 8);
  OfxStatus st = o->call(kOfxActionDescribe, o->descriptor_, nullptr);
  if (st != kOfxStatOK && st != kOfxStatReplyDefault) {
    *error = std::format("o overlay de {} recusou a descrição ({})", p->id(), st);
    return nullptr;
  }

  PropertySet& i = o->interact_.props;
  i.merge(d);
  i.addPointer(kOfxPropEffectInstance, instance->handle());
  i.addPointer(kOfxPropInstanceData, nullptr);
  i.addDoubles(kOfxInteractPropPixelScale, {1.0, 1.0});
  i.addDoubles(kOfxInteractPropBackgroundColour, {0.0, 0.0, 0.0});
  i.addDoubles(kViewportSize,
               {static_cast<double>(instance->width()), static_cast<double>(instance->height())});
  i.addInt(kOfxInteractPropHasAlpha, 1);
  i.addInt(kOfxInteractPropBitDepth, 8);
  i.addStrings(kOfxInteractPropSlaveToParam, {});
  st = o->call(kOfxActionCreateInstance, o->interact_, nullptr);
  if (st != kOfxStatOK && st != kOfxStatReplyDefault) {
    *error = std::format("o overlay de {} não foi criado ({})", p->id(), st);
    return nullptr;
  }
  o->created_ = true;
  return o;
}

Overlay::~Overlay() {
  if (created_) {
    call(kOfxActionDestroyInstance, interact_, nullptr);
  }
  descriptor_.magic = 0;
  interact_.magic = 0;
}

OfxStatus Overlay::call(const char* action, Interact& interact, PropertySet* in) {
  const std::lock_guard<std::recursive_mutex> lock(instance_->plugin()->mutex());
  return entry_(action, interact.handle(), in != nullptr ? in->handle() : nullptr, nullptr);
}

PropertySet Overlay::args(const View& view) {
  const double sx = static_cast<double>(instance_->width()) / std::max(view.width, 1);
  const double sy = static_cast<double>(instance_->height()) / std::max(view.height, 1);
  // O plugin também lê a escala do pixel e o tamanho na própria instância.
  interact_.props.addDoubles(kOfxInteractPropPixelScale, {sx, sy});
  interact_.props.addDoubles(kViewportSize,
                             {static_cast<double>(view.width), static_cast<double>(view.height)});
  PropertySet in;
  in.addPointer(kOfxPropEffectInstance, instance_->handle());
  in.addDouble(kOfxPropTime, view.time);
  in.addDoubles(kOfxImageEffectPropRenderScale, {1.0, 1.0});
  in.addDoubles(kOfxInteractPropBackgroundColour, {0.0, 0.0, 0.0});
  in.addDoubles(kOfxInteractPropPixelScale, {sx, sy});
  in.addDoubles(kViewportSize, {static_cast<double>(view.width), static_cast<double>(view.height)});
  return in;
}

bool Overlay::draw(const View& view, std::vector<std::uint8_t>* rgba, std::string* error) {
  if (!gl::info().available) {
    *error = std::format("sem OpenGL 3.0 ({})", gl::info().reason);
    return false;
  }
  if (gl_ == nullptr) {
    gl_ = gl::Context::create(error);
    if (gl_ == nullptr) {
      return false;
    }
  }
  const gl::Context::Scope scope(*gl_);
  if (!scope.ok()) {
    *error = "o contexto OpenGL do overlay não ficou corrente";
    return false;
  }
  const int w = std::max(view.width, 1);
  const int h = std::max(view.height, 1);
  if (gl_->beginOutput(w, h) == 0) {
    gl_->endOutput();
    *error = std::format("sem framebuffer de {}x{} para o overlay", w, h);
    return false;
  }
  gl::Context::project(instance_->width(), instance_->height());
  PropertySet in = args(view);
  const OfxStatus st = call(kOfxInteractActionDraw, interact_, &in);
  video::CpuImage image;
  image.resize(w, h);
  gl_->readOutput(&image, 0, 0);
  gl_->endOutput();
  if (st != kOfxStatOK && st != kOfxStatReplyDefault) {
    *error = std::format("o overlay de {} falhou ao desenhar ({})", instance_->plugin()->id(), st);
    return false;
  }
  // O OpenGL lê de baixo para cima e o desenho fica pré-multiplicado sobre o
  // fundo transparente.
  rgba->resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
  for (int y = 0; y < h; ++y) {
    const float* src = image.row(h - 1 - y);
    std::uint8_t* dst =
        rgba->data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4;
    for (int x = 0; x < w; ++x) {
      const float* p = src + static_cast<std::size_t>(x) * 4;
      const float a = std::clamp(p[3], 0.0f, 1.0f);
      const float k = a > 0.0f ? 1.0f / a : 0.0f;
      std::uint8_t* q = dst + static_cast<std::size_t>(x) * 4;
      q[0] = toByte(p[0] * k);
      q[1] = toByte(p[1] * k);
      q[2] = toByte(p[2] * k);
      q[3] = toByte(a);
    }
  }
  redraw_ = false;
  return true;
}

bool Overlay::pen(PenEvent kind, const View& view, double x, double y, double pressure) {
  const char* action = kOfxInteractActionPenMotion;
  if (kind == PenEvent::Down) {
    action = kOfxInteractActionPenDown;
  } else if (kind == PenEvent::Up) {
    action = kOfxInteractActionPenUp;
  }
  PropertySet in = args(view);
  const double sx = static_cast<double>(instance_->width()) / std::max(view.width, 1);
  const double sy = static_cast<double>(instance_->height()) / std::max(view.height, 1);
  in.addDoubles(kOfxInteractPropPenPosition, {x, y});
  // Pixels da área, origem embaixo à esquerda.
  in.addInts(kOfxInteractPropPenViewportPosition,
             {static_cast<int>(x / sx), static_cast<int>(y / sy)});
  in.addDouble(kOfxInteractPropPenPressure, pressure);
  const auto before = snapshot(instance_->params);
  const OfxStatus st = call(action, interact_, &in);
  // Os parâmetros que o plugin mudou: InstanceChanged como edição do plugin.
  const auto& all = instance_->params.all();
  for (std::size_t k = 0; k < all.size() && k < before.size(); ++k) {
    if (all[k]->numbers() != before[k].first || all[k]->text() != before[k].second) {
      instance_->changed(all[k]->name(), view.time, kOfxChangePluginEdited);
      redraw_ = true;
    }
  }
  return st == kOfxStatOK;
}

void Overlay::focus(bool gain, const View& view) {
  PropertySet in = args(view);
  call(gain ? kOfxInteractActionGainFocus : kOfxInteractActionLoseFocus, interact_, &in);
}

bool Overlay::takeRedraw() {
  return std::exchange(redraw_, false);
}

}  // namespace naar::ofx
