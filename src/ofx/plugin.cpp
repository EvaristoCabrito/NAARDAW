#include "ofx/plugin.h"

#include <ofxImageEffect.h>
#include <ofxOpenGLRender.h>

#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "core/log.h"
#include "core/mutex.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace naar::ofx {

namespace {

using GetCount = int(__cdecl*)();
using GetPlugin = OfxPlugin*(__cdecl*)(int);

// FARPROC é um ponteiro de função genérico; o tipo verdadeiro é o que a
// especificação dá ao nome exportado.
template <typename F>
F procAddress(HMODULE module, const char* name) {
  const FARPROC p = GetProcAddress(module, name);
  F f = nullptr;
  static_assert(sizeof(f) == sizeof(p));
  std::memcpy(static_cast<void*>(&f), static_cast<const void*>(&p), sizeof(f));
  return f;
}

Mutex gRegistryMutex;
std::map<std::wstring, std::shared_ptr<Module>>& registry() {
  static std::map<std::wstring, std::shared_ptr<Module>> r;
  return r;
}

std::string statusText(OfxStatus s) {
  switch (s) {
    case kOfxStatOK:
      return "ok";
    case kOfxStatFailed:
      return "falhou";
    case kOfxStatErrFatal:
      return "erro fatal";
    case kOfxStatErrUnknown:
      return "desconhecido";
    case kOfxStatErrMissingHostFeature:
      return "o host não tem um recurso exigido";
    case kOfxStatErrUnsupported:
      return "não suportado";
    case kOfxStatErrMemory:
      return "sem memória";
    case kOfxStatErrImageFormat:
      return "formato de imagem";
    case kOfxStatErrValue:
      return "valor inválido";
    default:
      return std::format("status {}", s);
  }
}

// Descritor do efeito antes do Describe: as propriedades da especificação
// com o valor padrão.
void defaultEffectProperties(PropertySet& p, const std::string& file) {
  p.addString(kOfxPropType, kOfxTypeImageEffect);
  p.addString(kOfxPropLabel, "");
  p.addString(kOfxPropShortLabel, "");
  p.addString(kOfxPropLongLabel, "");
  p.addString(kOfxPropVersionLabel, "");
  p.addString(kOfxPropPluginDescription, "");
  p.addString(kOfxImageEffectPluginPropGrouping, "");
  p.addStrings(kOfxImageEffectPropSupportedContexts, {});
  p.addStrings(kOfxImageEffectPropSupportedPixelDepths, {});
  p.addInt(kOfxImageEffectPluginPropSingleInstance, 0);
  p.addString(kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderInstanceSafe);
  p.addInt(kOfxImageEffectPluginPropHostFrameThreading, 1);
  p.addPointer(kOfxImageEffectPluginPropOverlayInteractV1, nullptr);
  p.addInt(kOfxImageEffectPropSupportsMultiResolution, 1);
  p.addInt(kOfxImageEffectPropSupportsTiles, 1);
  p.addInt(kOfxImageEffectPropTemporalClipAccess, 0);
  p.addInt(kOfxImageEffectPluginPropFieldRenderTwiceAlways, 1);
  p.addInt(kOfxImageEffectPropSupportsMultipleClipDepths, 0);
  p.addInt(kOfxImageEffectPropSupportsMultipleClipPARs, 0);
  p.addStrings(kOfxImageEffectPropClipPreferencesSlaveParam, {});
  p.addString(kOfxImageEffectPropOpenGLRenderSupported, "false");
  p.addString(kCpuRenderSupported, "true");
  p.addString(kOfxPluginPropFilePath, file);
  p.addInt(kOfxImageEffectInstancePropSequentialRender, 0);
}

}  // namespace

// --- Plugin -----------------------------------------------------------------

Plugin::ActionLock::ActionLock(Plugin& plugin)
    : plugin_(plugin.mutex_), module_(plugin.binary_->module().mutex) {}

Plugin::Plugin(Binary* binary, OfxPlugin* api)
    : binary_(binary),
      api_(api),
      id_(api->pluginIdentifier != nullptr ? api->pluginIdentifier : ""),
      major_(static_cast<int>(api->pluginVersionMajor)),
      minor_(static_cast<int>(api->pluginVersionMinor)),
      imageEffect_(api->pluginApi != nullptr &&
                   std::string(api->pluginApi) == kOfxImageEffectPluginApi &&
                   api->apiVersion == 1) {}

Plugin::~Plugin() {
  unload();
}

OfxStatus Plugin::action(const char* name, const void* handle, PropertySet* in, PropertySet* out) {
  if (api_->mainEntry == nullptr) {
    return kOfxStatErrFatal;
  }
  return api_->mainEntry(name, handle, in != nullptr ? in->handle() : nullptr,
                         out != nullptr ? out->handle() : nullptr);
}

bool Plugin::describe(std::string* error) {
  const ActionLock lock(*this);
  if (failed_) {
    *error = failure_;
    return false;
  }
  if (descriptor_ != nullptr) {
    return true;
  }
  const auto fail = [&](std::string why) {
    failed_ = true;
    failure_ = std::format("{}: {}", id_, why);
    *error = failure_;
    return false;
  };
  if (!imageEffect_) {
    return fail("não é um plugin de efeito de imagem 1.x");
  }
  if (api_->setHost != nullptr) {
    api_->setHost(hostStruct());
  }
  OfxStatus s = action(kOfxActionLoad, nullptr, nullptr, nullptr);
  if (s != kOfxStatOK && s != kOfxStatReplyDefault) {
    return fail(std::format("Load: {}", statusText(s)));
  }
  loaded_ = true;
  auto d = std::make_unique<Effect>(this, Effect::Kind::Descriptor);
  const std::u8string bundle = binary_->bundle().u8string();
  defaultEffectProperties(d->props, std::string(bundle.begin(), bundle.end()));
  s = action(kOfxActionDescribe, d->handle(), nullptr, nullptr);
  if (s != kOfxStatOK && s != kOfxStatReplyDefault) {
    return fail(std::format("Describe: {}", statusText(s)));
  }
  descriptor_ = std::move(d);
  return true;
}

bool Plugin::supports(const std::string& context) const {
  if (descriptor_ == nullptr) {
    return false;
  }
  const PropertySet::Property* p = descriptor_->props.find(kOfxImageEffectPropSupportedContexts);
  if (p == nullptr) {
    return false;
  }
  for (const std::string& c : p->strings) {
    if (c == context) {
      return true;
    }
  }
  return false;
}

Effect* Plugin::contextDescriptor(const std::string& context, std::string* error) {
  const ActionLock lock(*this);
  if (!describe(error)) {
    return nullptr;
  }
  if (const auto it = contexts_.find(context); it != contexts_.end()) {
    if (it->second == nullptr) {
      *error = std::format("{}: DescribeInContext({}) falhou", id_, context);
    }
    return it->second.get();
  }
  if (!supports(context)) {
    *error = std::format("{} não trabalha no contexto {}", id_, context);
    return nullptr;
  }
  auto d = std::make_unique<Effect>(this, Effect::Kind::Descriptor);
  d->props.merge(descriptor_->props);
  PropertySet in;
  in.addString(kOfxImageEffectPropContext, context);
  const OfxStatus s = action(kOfxImageEffectActionDescribeInContext, d->handle(), &in, nullptr);
  if (s != kOfxStatOK && s != kOfxStatReplyDefault) {
    *error = std::format("{}: DescribeInContext({}): {}", id_, context, statusText(s));
    log::warn("OFX {}", *error);
    contexts_.emplace(context, nullptr);
    return nullptr;
  }
  return contexts_.emplace(context, std::move(d)).first->second.get();
}

bool Plugin::renderUnsafe() const {
  return descriptor_ != nullptr &&
         descriptor_->props.string(kOfxImageEffectPluginRenderThreadSafety) ==
             kOfxImageEffectRenderUnsafe;
}

bool Plugin::renderFullySafe() const {
  return descriptor_ != nullptr &&
         descriptor_->props.string(kOfxImageEffectPluginRenderThreadSafety) ==
             kOfxImageEffectRenderFullySafe;
}

bool Plugin::hostFrameThreading() const {
  return descriptor_ != nullptr &&
         descriptor_->props.integer(kOfxImageEffectPluginPropHostFrameThreading) != 0;
}

void Plugin::unload() {
  const ActionLock lock(*this);
  contexts_.clear();
  descriptor_.reset();
  if (loaded_) {
    loaded_ = false;
    action(kOfxActionUnload, nullptr, nullptr, nullptr);
  }
}

// --- Binary -----------------------------------------------------------------

std::shared_ptr<Binary> Binary::open(const std::filesystem::path& path, std::string* error) {
  std::error_code ec;
  std::filesystem::path full = std::filesystem::weakly_canonical(path, ec);
  if (ec) {
    full = path;
  }
  std::shared_ptr<Module> shared;
  {
    const std::lock_guard<Mutex> lock(gRegistryMutex);
    std::shared_ptr<Module>& entry = registry()[full.wstring()];
    if (entry == nullptr) {
      entry = std::make_shared<Module>();
    }
    shared = entry;
  }
  std::unique_lock<std::recursive_mutex> lock(shared->mutex);
  for (;;) {
    if (std::shared_ptr<Binary> b = shared->binary.lock()) {
      return b;
    }
    if (!shared->loaded) {
      break;
    }
    // O último dono já soltou o binário e ele ainda vai descarregar: o Unload
    // dele zeraria as globais que esta abertura usaria.
    shared->unloaded.wait(lock);
  }
  // As DLLs que o plugin traz na própria pasta também carregam.
  HMODULE module = LoadLibraryExW(
      full.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (module == nullptr) {
    *error = std::format("não carregou ({})", GetLastError());
    return nullptr;
  }
  // As duas funções que a especificação do OpenFX manda exportar.
  const auto count = procAddress<GetCount>(module, "OfxGetNumberOfPlugins");
  const auto get = procAddress<GetPlugin>(module, "OfxGetPlugin");
  if (count == nullptr || get == nullptr) {
    FreeLibrary(module);
    *error = "não exporta OfxGetNumberOfPlugins e OfxGetPlugin";
    return nullptr;
  }
  std::shared_ptr<Binary> b(new Binary);  // NOLINT: construtor privado
  b->path_ = full;
  b->module_ = shared;
  b->library_ = module;
  shared->loaded = true;
  const int n = count();
  for (int i = 0; i < n; ++i) {
    if (OfxPlugin* api = get(i)) {
      b->plugins_.push_back(std::make_unique<Plugin>(b.get(), api));
    }
  }
  shared->binary = b;
  return b;
}

Binary::~Binary() {
  if (module_ == nullptr) {
    return;  // a abertura parou antes de carregar
  }
  {
    const std::lock_guard<std::recursive_mutex> lock(module_->mutex);
    plugins_.clear();  // Unload de cada plugin carregado
    FreeLibrary(static_cast<HMODULE>(library_));
    module_->loaded = false;
  }
  module_->unloaded.notify_all();
}

std::filesystem::path Binary::bundle() const {
  // <nome>.ofx.bundle/Contents/Win64/<nome>.ofx
  const std::filesystem::path b = path_.parent_path().parent_path().parent_path();
  const std::wstring name = b.filename().wstring();
  return name.size() > 11 && name.ends_with(L".ofx.bundle") ? b : std::filesystem::path();
}

Plugin* Binary::find(const std::string& id, int versionMajor) const {
  Plugin* best = nullptr;
  for (const auto& p : plugins_) {
    if (p->id() == id && p->versionMajor() == versionMajor &&
        (best == nullptr || p->versionMinor() > best->versionMinor())) {
      best = p.get();
    }
  }
  return best;
}

}  // namespace naar::ofx
