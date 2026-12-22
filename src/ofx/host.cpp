#include "ofx/host.h"

#include <ofxImageEffect.h>
#include <ofxParam.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "core/log.h"
#include "ofx/instance.h"
#include "ofx/isolated.h"
#include "ofx/overlay.h"
#include "ofx/plugin.h"

namespace naar::ofx {

namespace {

struct KindName {
  ParamKind kind;
  const char* ofx;
  const char* name;
};

constexpr std::array<KindName, 16> kKinds = {{
    {ParamKind::Integer, kOfxParamTypeInteger, "integer"},
    {ParamKind::Double, kOfxParamTypeDouble, "double"},
    {ParamKind::Boolean, kOfxParamTypeBoolean, "boolean"},
    {ParamKind::Choice, kOfxParamTypeChoice, "choice"},
    {ParamKind::Rgba, kOfxParamTypeRGBA, "rgba"},
    {ParamKind::Rgb, kOfxParamTypeRGB, "rgb"},
    {ParamKind::Double2D, kOfxParamTypeDouble2D, "double2d"},
    {ParamKind::Integer2D, kOfxParamTypeInteger2D, "integer2d"},
    {ParamKind::Double3D, kOfxParamTypeDouble3D, "double3d"},
    {ParamKind::Integer3D, kOfxParamTypeInteger3D, "integer3d"},
    {ParamKind::String, kOfxParamTypeString, "string"},
    {ParamKind::Custom, kOfxParamTypeCustom, "custom"},
    {ParamKind::PushButton, kOfxParamTypePushButton, "button"},
    {ParamKind::Group, kOfxParamTypeGroup, "group"},
    {ParamKind::Page, kOfxParamTypePage, "page"},
    {ParamKind::StrChoice, kParamTypeStrChoice, "strchoice"},
}};

const char* contextName(video::EffectHost::Context c) {
  switch (c) {
    case video::EffectHost::Context::Filter:
      return kOfxImageEffectContextFilter;
    case video::EffectHost::Context::Generator:
      return kOfxImageEffectContextGenerator;
    case video::EffectHost::Context::Transition:
      return kOfxImageEffectContextTransition;
    case video::EffectHost::Context::General:
      return kOfxImageEffectContextGeneral;
  }
  return kOfxImageEffectContextFilter;
}

// As entradas de imagem do descritor no contexto geral, com a principal
// primeiro: "Source", se houver, senão a primeira que o plugin definiu.
std::vector<InputInfo> inputsOf(const Effect& d) {
  std::vector<InputInfo> out;
  for (const auto& c : d.clips()) {
    if (c->name() == kOfxImageEffectOutputClipName) {
      continue;
    }
    InputInfo i;
    i.name = c->name();
    i.label = c->props.string(kOfxPropLabel, 0, c->name());
    i.optional = c->props.integer(kOfxImageClipPropOptional) != 0;
    i.mask = c->props.integer(kOfxImageClipPropIsMask) != 0;
    out.push_back(std::move(i));
  }
  const auto source = std::find_if(out.begin(), out.end(), [](const InputInfo& i) {
    return i.name == kOfxImageEffectSimpleSourceClipName;
  });
  if (source != out.end()) {
    std::rotate(out.begin(), source, source + 1);
  }
  return out;
}

ParamInfo infoOf(const Param& p) {
  ParamInfo i;
  i.name = p.name();
  i.label = p.props.string(kOfxPropLabel, 0, p.name());
  if (i.label.empty()) {
    i.label = p.name();
  }
  i.hint = p.props.string(kOfxParamPropHint);
  i.parent = p.props.string(kOfxParamPropParent);
  for (const KindName& k : kKinds) {
    if (p.type() == k.ofx) {
      i.kind = k.kind;
    }
  }
  i.dimension = p.dimension();
  i.secret = p.props.integer(kOfxParamPropSecret) != 0;
  i.enabled = p.props.integer(kOfxParamPropEnabled, 0, 1) != 0;
  i.animates = !p.isText() && i.dimension > 0 && p.props.integer(kOfxParamPropAnimates) != 0;
  i.integer = p.isInteger();
  if (p.isText()) {
    i.defaultText = p.props.string(kOfxParamPropDefault);
    i.multiline = p.props.string(kOfxParamPropStringMode) == kOfxParamStringIsMultiLine;
  } else {
    for (int c = 0; c < i.dimension; ++c) {
      i.defaults.push_back(p.props.number(kOfxParamPropDefault, c, 0.0));
      const ParamRange r = p.range(c);
      i.low.push_back(r.low);
      i.high.push_back(r.high);
    }
  }
  i.options = p.options();
  i.optionValues = p.optionValues();
  if (const PropertySet::Property* l = p.props.find(kOfxParamPropDimensionLabel)) {
    i.dimensionLabels = l->strings;
  }
  i.digits = p.props.integer(kOfxParamPropDigits, 0, 2);
  return i;
}

std::vector<ParamInfo> infosOf(const ParamSet& set, video::EffectHost::Context context) {
  std::vector<ParamInfo> out;
  for (const auto& p : set.all()) {
    out.push_back(infoOf(*p));
    // Na transição, "Transition" é do host (o progresso), nunca um controle.
    if (context == video::EffectHost::Context::Transition &&
        p->name() == kOfxImageEffectTransitionParamName) {
      out.back().secret = true;
    }
  }
  return out;
}

// Valores que diferem do padrão, como o projeto guarda.
std::vector<video::ParamSetting> changedValues(const ParamSet& set) {
  std::vector<video::ParamSetting> out;
  for (const auto& p : set.all()) {
    if (p->dimension() == 0 || p->props.integer(kOfxParamPropPersistant, 0, 1) == 0) {
      continue;
    }
    video::ParamSetting s;
    s.name = p->name();
    if (p->isText()) {
      if (p->text() == p->props.string(kOfxParamPropDefault)) {
        continue;
      }
      s.text = p->text();
    } else {
      bool same = true;
      for (int c = 0; c < p->dimension(); ++c) {
        same = same && p->numbers()[static_cast<std::size_t>(c)] ==
                           p->props.number(kOfxParamPropDefault, c, 0.0);
      }
      if (same) {
        continue;
      }
      s.numbers = p->numbers();
    }
    out.push_back(std::move(s));
  }
  return out;
}

Instance::Setup instanceSetup(video::EffectHost::Context context, int width, int height,
                              Rational rate, std::int64_t firstFrame, std::int64_t frames,
                              const video::EffectRef* effect = nullptr) {
  Instance::Setup s;
  s.context = contextName(context);
  if (effect != nullptr) {
    for (const video::EffectInput& i : effect->inputs) {
      if (i.track >= 0) {
        s.connected.push_back(i.clip);
      }
    }
  }
  s.width = std::max(width, 1);
  s.height = std::max(height, 1);
  s.rate = rate.num > 0 && rate.den > 0 ? rate : Rational{30, 1};
  s.firstFrame = firstFrame;
  s.frames = std::max<std::int64_t>(frames, 1);
  return s;
}

using Frame = video::EffectChain::Frame;

// Um efeito da cadeia: a instância aqui ou o processo isolado.
struct Stage {
  std::shared_ptr<Binary> binary;
  std::unique_ptr<Instance> instance;  // antes do binário (ordem inversa na destruição)
  std::unique_ptr<IsolatedStage> isolated;
  std::uint64_t slot = 0;

  bool render(const Frame& frame, const video::CpuImage* a, const video::CpuImage* b,
              video::CpuImage* out, std::string* error,
              std::span<const video::EffectInputImage> extras) const {
    if (isolated != nullptr) {
      Frame f = frame;
      f.inputs = extras;
      return isolated->render(f, a, b, out, error);
    }
    return instance->render(frame.time, frame.progress, a, b, out, error, extras);
  }
};

// A cadeia de uma camada: os filtros em ordem, o gerador ou a transição.
class Chain final : public video::EffectChain {
 public:
  Chain(video::EffectHost::Context context, std::vector<Stage> stages)
      : context_(context), stages_(std::move(stages)) {}

  bool render(const Frame& frame, const video::CpuImage* from, const video::CpuImage* to,
              video::CpuImage* out, std::string* error) override {
    switch (context_) {
      case video::EffectHost::Context::Generator:
        return stages_.front().render(frame, nullptr, nullptr, out, error, {});
      case video::EffectHost::Context::Transition:
        if (from == nullptr || to == nullptr) {
          *error = "transição sem as duas imagens";
          return false;
        }
        return stages_.front().render(frame, from, to, out, error, {});
      case video::EffectHost::Context::Filter:
      case video::EffectHost::Context::General:
        break;
    }
    if (from == nullptr) {
      *error = "filtro sem imagem de entrada";
      return false;
    }
    const video::CpuImage* in = from;
    for (std::size_t i = 0; i < stages_.size(); ++i) {
      video::CpuImage* dst = i + 1 == stages_.size() ? out : &scratch_[i % 2];
      if (dst != out) {
        dst->resize(from->width, from->height);
      }
      // As entradas extras deste efeito (contexto geral).
      extras_.clear();
      for (const video::EffectInputImage& x : frame.inputs) {
        if (x.slot == stages_[i].slot) {
          extras_.push_back(x);
        }
      }
      if (!stages_[i].render(frame, in, nullptr, dst, error, extras_)) {
        return false;
      }
      in = dst;
    }
    return true;
  }

  void purge() override {
    for (const Stage& s : stages_) {
      if (s.isolated != nullptr) {
        s.isolated->purge();
      } else {
        s.instance->purge();
      }
    }
  }

 private:
  video::EffectHost::Context context_;
  std::vector<Stage> stages_;
  video::CpuImage scratch_[2];
  std::vector<video::EffectInputImage> extras_;
};

}  // namespace

const char* paramKindName(ParamKind kind) {
  for (const KindName& k : kKinds) {
    if (k.kind == kind) {
      return k.name;
    }
  }
  return "double";
}

bool parseParamKind(const std::string& name, ParamKind* kind) {
  for (const KindName& k : kKinds) {
    if (name == k.name) {
      *kind = k.kind;
      return true;
    }
  }
  return false;
}

double ParamInfo::fromUnit(int component, double unit) const {
  const auto c = static_cast<std::size_t>(component);
  if (c >= low.size()) {
    return 0.0;
  }
  const double v = low[c] + std::clamp(unit, 0.0, 1.0) * (high[c] - low[c]);
  return integer ? std::round(v) : v;
}

double ParamInfo::toUnit(int component, double value) const {
  const auto c = static_cast<std::size_t>(component);
  if (c >= low.size() || high[c] <= low[c]) {
    return 0.0;
  }
  return std::clamp((value - low[c]) / (high[c] - low[c]), 0.0, 1.0);
}

const PluginInfo::Context* PluginInfo::find(video::EffectHost::Context context) const {
  for (const Context& c : contexts) {
    if (c.context == context) {
      return &c;
    }
  }
  return nullptr;
}

std::vector<std::filesystem::path> pluginFolders() {
  std::vector<std::filesystem::path> out;
  const auto env = [](const wchar_t* name) {
    wchar_t* value = nullptr;
    std::size_t size = 0;
    std::wstring s;
    if (_wdupenv_s(&value, &size, name) == 0 && value != nullptr) {
      s = value;
    }
    std::free(value);
    return s;
  };
  if (const std::wstring common = env(L"CommonProgramFiles"); !common.empty()) {
    out.push_back(std::filesystem::path(common) / L"OFX" / L"Plugins");
  }
  const std::wstring extra = env(L"OFX_PLUGIN_PATH");
  std::size_t start = 0;
  while (start <= extra.size()) {
    const std::size_t end = std::min(extra.find(L';', start), extra.size());
    if (end > start) {
      out.emplace_back(extra.substr(start, end - start));
    }
    start = end + 1;
  }
  return out;
}

std::vector<std::filesystem::path> findBinaries(std::span<const std::filesystem::path> folders) {
  std::set<std::filesystem::path> found;
  for (const std::filesystem::path& folder : folders) {
    std::error_code ec;
    auto it = std::filesystem::recursive_directory_iterator(
        folder, std::filesystem::directory_options::skip_permission_denied, ec);
    for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      const std::filesystem::path& p = it->path();
      std::wstring name = p.filename().wstring();
      std::transform(name.begin(), name.end(), name.begin(), ::towlower);
      if (!name.ends_with(L".ofx.bundle") || !it->is_directory(ec)) {
        continue;
      }
      it.disable_recursion_pending();  // nada de bundles dentro de bundles
      // <nome>.ofx.bundle/Contents/Win64/<nome>.ofx
      const std::filesystem::path win64 = p / L"Contents" / L"Win64";
      std::error_code ec2;
      for (const auto& f : std::filesystem::directory_iterator(win64, ec2)) {
        std::wstring ext = f.path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext == L".ofx" && f.is_regular_file(ec2)) {
          found.insert(std::filesystem::weakly_canonical(f.path(), ec2));
        }
      }
    }
  }
  return {found.begin(), found.end()};
}

bool describeBinary(const std::filesystem::path& file, std::vector<PluginInfo>* plugins,
                    std::string* error) {
  std::shared_ptr<Binary> b = Binary::open(file, error);
  if (b == nullptr) {
    return false;
  }
  const std::u8string path = b->path().u8string();
  for (const auto& p : b->plugins()) {
    std::string why;
    if (!p->describe(&why)) {
      log::warn("OFX {}: {}", file.string(), why);
      continue;
    }
    PluginInfo info;
    info.id = p->id();
    info.versionMajor = p->versionMajor();
    info.versionMinor = p->versionMinor();
    const PropertySet& d = p->descriptor()->props;
    info.label = d.string(kOfxPropLabel);
    if (info.label.empty()) {
      info.label = info.id;
    }
    info.grouping = d.string(kOfxImageEffectPluginPropGrouping);
    info.description = d.string(kOfxPropPluginDescription);
    info.path.assign(path.begin(), path.end());
    for (const auto c :
         {video::EffectHost::Context::Filter, video::EffectHost::Context::Generator,
          video::EffectHost::Context::Transition, video::EffectHost::Context::General}) {
      if (!p->supports(contextName(c))) {
        continue;
      }
      Effect* ctx = p->contextDescriptor(contextName(c), &why);
      if (ctx == nullptr) {
        continue;
      }
      PluginInfo::Context pc{c, infosOf(ctx->params, c), {}};
      if (c == video::EffectHost::Context::General) {
        pc.inputs = inputsOf(*ctx);
        if (pc.inputs.empty()) {
          continue;  // sem entrada: não é um filtro
        }
      }
      info.contexts.push_back(std::move(pc));
    }
    if (!info.contexts.empty()) {
      plugins->push_back(std::move(info));
    }
  }
  return true;
}

// --- Editor -----------------------------------------------------------------

Editor::~Editor() {
  overlay_.reset();   // antes da instância
  instance_.reset();  // antes do binário
}

const std::string& Editor::lost() const {
  static const std::string kNone;
  return remote_ != nullptr ? remote_->lost() : kNone;
}

int Editor::width() const {
  return remote_ != nullptr ? remote_->width() : instance_->width();
}

int Editor::height() const {
  return remote_ != nullptr ? remote_->height() : instance_->height();
}

bool Editor::hasOverlay() {
  if (remote_ != nullptr) {
    return remote_->hasOverlay(&overlayError_);
  }
  if (!overlayTried_) {
    overlayTried_ = true;
    overlay_ = Overlay::create(instance_.get(), &overlayError_);
  }
  return overlay_ != nullptr;
}

bool Editor::drawOverlay(double time, int w, int h, std::vector<std::uint8_t>* rgba,
                         std::string* error) {
  if (!hasOverlay()) {
    *error = overlayError_.empty() ? "o plugin não tem overlay" : overlayError_;
    return false;
  }
  if (remote_ != nullptr) {
    return remote_->drawOverlay(time, w, h, rgba, error);
  }
  return overlay_->draw({w, h, time}, rgba, error);
}

bool Editor::pen(PenEvent kind, double time, int w, int h, double x, double y) {
  if (remote_ != nullptr) {
    return remote_->pen(kind, time, w, h, x, y);
  }
  if (!hasOverlay()) {
    return false;
  }
  return overlay_->pen(kind, {w, h, time}, x, y, kind == PenEvent::Motion ? 0.0 : 1.0);
}

void Editor::focus(bool gain, double time, int w, int h) {
  if (remote_ != nullptr) {
    remote_->focus(gain, time, w, h);
  } else if (hasOverlay()) {
    overlay_->focus(gain, {w, h, time});
  }
}

bool Editor::overlayChanged() {
  if (remote_ != nullptr) {
    return remote_->overlayChanged();
  }
  return hasOverlay() && overlay_->takeRedraw();
}

std::vector<ParamInfo> Editor::params() const {
  if (remote_ != nullptr) {
    return remote_->params();
  }
  return infosOf(instance_->params, context_);
}

std::vector<video::ParamSetting> Editor::set(const video::ParamSetting& value, double time) {
  if (remote_ != nullptr) {
    return remote_->set(value, time);
  }
  if (Param* p = instance_->params.find(value.name)) {
    if (p->isText()) {
      p->setText(value.text);
    } else {
      p->setNumbers(value.numbers);
    }
    instance_->changed(value.name, time);
    if (overlay_ != nullptr) {
      overlay_->requestRedraw();
    }
  }
  return values();
}

std::vector<video::ParamSetting> Editor::press(const std::string& button, double time) {
  if (remote_ != nullptr) {
    return remote_->press(button, time);
  }
  if (instance_->params.find(button) != nullptr) {
    instance_->changed(button, time);
    if (overlay_ != nullptr) {
      overlay_->requestRedraw();
    }
  }
  return values();
}

std::vector<video::ParamSetting> Editor::values() {
  if (remote_ != nullptr) {
    return remote_->values();
  }
  instance_->sync();
  return changedValues(instance_->params);
}

// --- Host -------------------------------------------------------------------

Host::Host() {
  isolation_.exe = defaultOfxHostExe();
}

void Host::setIsolation(IsolationOptions isolation) {
  const std::lock_guard<Mutex> lock(mutex_);
  isolation_ = std::move(isolation);
}

IsolationOptions Host::isolation() const {
  const std::lock_guard<Mutex> lock(mutex_);
  return isolation_;
}

Host::~Host() = default;

std::shared_ptr<Binary> Host::binary(const std::string& path, std::string* error) {
  const std::lock_guard<Mutex> lock(mutex_);
  if (const auto it = binaries_.find(path); it != binaries_.end()) {
    return it->second;
  }
  const std::u8string u8(path.begin(), path.end());
  std::shared_ptr<Binary> b = Binary::open(std::filesystem::path(u8), error);
  if (b == nullptr) {
    *error = std::format("{}: {}", path, *error);
    return nullptr;
  }
  binaries_.emplace(path, b);
  return b;
}

std::unique_ptr<video::EffectChain> Host::create(const Setup& setup, std::string* error) {
  if (setup.effects.empty()) {
    *error = "cadeia sem efeitos";
    return nullptr;
  }
  // O filtro trabalha na imagem da fonte, antes da transformação: o quadro
  // dele é o da fonte. Gerador e transição usam o do projeto.
  int width = setup.projectWidth;
  int height = setup.projectHeight;
  if (setup.context == Context::Filter && setup.sourceWidth > 0 && setup.sourceHeight > 0) {
    width = setup.sourceWidth;
    height = setup.sourceHeight;
  }
  std::vector<Stage> stages;
  for (const video::EffectRef& e : setup.effects) {
    Stage st;
    st.slot = e.slot;
    if (e.isolated) {
      Setup one = setup;
      one.effects = std::span<const video::EffectRef>(&e, 1);
      st.isolated = IsolatedStage::create(isolation(), one, error);
      if (st.isolated == nullptr) {
        return nullptr;
      }
      stages.push_back(std::move(st));
      continue;
    }
    // Um filtro da cadeia pode estar no contexto geral (EffectRef::general).
    const Context context =
        setup.context == Context::Filter && e.general ? Context::General : setup.context;
    const Instance::Setup is =
        instanceSetup(context, width, height, setup.frameRate, setup.firstFrame, setup.frames, &e);
    std::shared_ptr<Binary> b = binary(e.path, error);
    if (b == nullptr) {
      return nullptr;
    }
    Plugin* p = b->find(e.pluginId, e.versionMajor);
    if (p == nullptr) {
      *error = std::format("{} v{} não está em {}", e.pluginId, e.versionMajor, e.path);
      return nullptr;
    }
    st.instance = Instance::create(p, is, e, error);
    if (st.instance == nullptr) {
      return nullptr;
    }
    st.binary = std::move(b);
    stages.push_back(std::move(st));
  }
  return std::make_unique<Chain>(setup.context, std::move(stages));
}

std::unique_ptr<Editor> Host::edit(const video::EffectRef& effect, Context context, int width,
                                   int height, Rational rate, std::int64_t frames,
                                   std::string* error) {
  if (effect.isolated) {
    std::unique_ptr<IsolatedEditor> remote =
        IsolatedEditor::create(isolation(), effect, context, width, height, rate, frames, error);
    if (remote == nullptr) {
      return nullptr;
    }
    std::unique_ptr<Editor> ed(new Editor);  // NOLINT: construtor privado
    ed->context_ = context;
    ed->remote_ = std::move(remote);
    return ed;
  }
  std::shared_ptr<Binary> b = binary(effect.path, error);
  if (b == nullptr) {
    return nullptr;
  }
  Plugin* p = b->find(effect.pluginId, effect.versionMajor);
  if (p == nullptr) {
    *error =
        std::format("{} v{} não está em {}", effect.pluginId, effect.versionMajor, effect.path);
    return nullptr;
  }
  std::unique_ptr<Instance> i = Instance::create(
      p, instanceSetup(context, width, height, rate, 0, frames, &effect), effect, error);
  if (i == nullptr) {
    return nullptr;
  }
  std::unique_ptr<Editor> ed(new Editor);  // NOLINT: construtor privado
  ed->binary_ = std::move(b);
  ed->context_ = context;
  ed->instance_ = std::move(i);
  return ed;
}

}  // namespace naar::ofx
