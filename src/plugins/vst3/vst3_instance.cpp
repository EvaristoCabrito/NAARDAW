// Host VST3 (seção 6).
//
// - Módulo: VST3::Hosting::Module, compartilhado entre instâncias do mesmo
//   arquivo. Componente e controller: PlugProvider, que os conecta via
//   IConnectionPoint.
// - Parâmetros: a interface e o editor (performEdit) escrevem numa fila para
//   o processador; o processador devolve os parâmetros de saída por outra
//   fila, aplicados no controller em idle().
// - Toda chamada para dentro do plugin passa por callGuarded(): uma falha
//   marca a instância e ela deixa de ser chamada.

#include "plugins/vst3/vst3_instance.h"

#include <windows.h>

#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/gui/iplugviewcontentscalesupport.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivstmidicontrollers.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/vstspeaker.h>
#include <public.sdk/source/common/memorystream.h>
#include <public.sdk/source/vst/hosting/eventlist.h>
#include <public.sdk/source/vst/hosting/hostclasses.h>
#include <public.sdk/source/vst/hosting/module.h>
#include <public.sdk/source/vst/hosting/plugprovider.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <new>
#include <tuple>
#include <unordered_map>

#include "core/cpu_relax.h"
#include "core/log.h"
#include "core/log_codes.h"
#include "core/spsc_queue.h"
#include "naar_version.h"
#include "plugins/guarded_call.h"
#include "plugins/vst3/vst3_param_changes.h"

namespace naar::plugins::vst3 {

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;
using VST3::Hosting::ClassInfo;
using VST3::Hosting::Module;

constexpr int kMidiChannels = 16;
constexpr int kMidiControllers = 130;  // 0..127 + aftertouch (128) + pitch bend (129)
constexpr int kEventCapacity = 1024;
constexpr std::uint32_t kStateMagic = 0x5333564E;  // "NV3S"
constexpr std::uint32_t kStateVersion = 1;

std::string utf16ToUtf8(const TChar* text) {
  const auto* w = reinterpret_cast<const wchar_t*>(text);
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) {
    return {};
  }
  std::string out(static_cast<std::size_t>(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
  return out;
}

std::string crashText(std::uint32_t code) {
  return std::format("o plugin falhou (exceção 0x{:08X})", code);
}

// Host context único para todos os plugins (IHostApplication).
class NaarHostApplication final : public HostApplication {
 public:
  tresult PLUGIN_API getName(String128 name) override {
    const char16_t text[] = u"" NAAR_PRODUCT_NAME;
    std::memcpy(name, text, sizeof(text));
    return kResultTrue;
  }
};

FUnknown* hostContext() {
  static NaarHostApplication* app = [] {
    auto* a = new NaarHostApplication();  // vive até o fim do processo
    PluginContextFactory::instance().setPluginContext(a);
    return a;
  }();
  return app;
}

// Módulos carregados, compartilhados pelas instâncias. Só na thread da interface.
std::map<std::string, std::weak_ptr<Module>>& moduleRegistry() {
  static std::map<std::string, std::weak_ptr<Module>> registry;
  return registry;
}

// Módulos e objetos de plugins que falharam: nunca descarregados nem liberados,
// porque o código do plugin pode estar num estado inválido.
std::vector<std::shared_ptr<void>>& quarantine() {
  static auto* q = new std::vector<std::shared_ptr<void>>();
  return *q;
}

Module::Ptr loadModule(const std::string& path, std::string* error,
                       std::uint32_t* crashCode = nullptr) {
  auto& registry = moduleRegistry();
  if (auto it = registry.find(path); it != registry.end()) {
    if (Module::Ptr existing = it->second.lock()) {
      return existing;
    }
  }
  Module::Ptr module;
  std::string err;
  std::uint32_t code = 0;
  if (!guarded([&] { module = Module::create(path, err); }, &code)) {
    *error = "Ao carregar o módulo, " + crashText(code);
    if (crashCode != nullptr) {
      *crashCode = code;
    }
    return nullptr;
  }
  if (!module) {
    *error = "Não foi possível carregar o módulo: " + err;
    return nullptr;
  }
  registry[path] = module;
  return module;
}

class SpinLock {
 public:
  void lock() noexcept {
    while (flag_.test_and_set(std::memory_order_acquire)) {
      cpuRelax();
    }
  }
  void unlock() noexcept { flag_.clear(std::memory_order_release); }

 private:
  std::atomic_flag flag_;
};

class Vst3Instance;

// Objetos que o plugin chama: IComponentHandler(2) e IPlugFrame. Vivem dentro
// da instância; a contagem de referências não controla a vida deles.
class HostCallbacks final : public IComponentHandler, public IComponentHandler2, public IPlugFrame {
 public:
  explicit HostCallbacks(Vst3Instance& owner) : owner_(owner) {}

  tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override;
  tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API restartComponent(int32 flags) override;

  tresult PLUGIN_API setDirty(TBool) override { return kResultOk; }
  tresult PLUGIN_API requestOpenEditor(FIDString) override { return kResultFalse; }
  tresult PLUGIN_API startGroupEdit() override { return kResultOk; }
  tresult PLUGIN_API finishGroupEdit() override { return kResultOk; }

  tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override;

  tresult PLUGIN_API queryInterface(const TUID queried, void** obj) override {
    if (FUnknownPrivate::iidEqual(queried, IComponentHandler::iid) ||
        FUnknownPrivate::iidEqual(queried, FUnknown::iid)) {
      *obj = static_cast<IComponentHandler*>(this);
      return kResultOk;
    }
    if (FUnknownPrivate::iidEqual(queried, IComponentHandler2::iid)) {
      *obj = static_cast<IComponentHandler2*>(this);
      return kResultOk;
    }
    if (FUnknownPrivate::iidEqual(queried, IPlugFrame::iid)) {
      *obj = static_cast<IPlugFrame*>(this);
      return kResultOk;
    }
    *obj = nullptr;
    return kNoInterface;
  }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }

 private:
  Vst3Instance& owner_;
};

class Vst3Instance final : public IPluginInstance {
 public:
  Vst3Instance(PluginDescription description, Module::Ptr module)
      : desc_(std::move(description)), module_(std::move(module)) {}
  ~Vst3Instance() override;

  bool init(const ClassInfo& info, std::string* error);

  const PluginDescription& description() const override { return desc_; }
  void setListener(IPluginListener* listener) override { listener_ = listener; }

  bool prepare(double sampleRate, int maxBlock, ProcessMode mode) override;
  void release() override;
  void reset() override;
  bool isPrepared() const override { return prepared_; }

  void process(ProcessBlock& block) noexcept override;

  BusLayout busLayout() const override;
  bool setBusLayout(const BusLayout& layout) override;

  std::uint32_t paramCount() const override { return static_cast<std::uint32_t>(params_.size()); }
  ParamInfo paramInfo(std::uint32_t index) const override {
    return index < params_.size() ? params_[index] : ParamInfo{};
  }
  double paramValue(std::uint32_t id) const override;
  std::string paramText(std::uint32_t id, double value) const override;
  void setParam(std::uint32_t id, double value) override;
  std::uint64_t lastEdit() const override { return lastEdit_.load(std::memory_order_relaxed); }
  bool idle() override;

  std::vector<std::uint8_t> saveState() override;
  bool loadState(std::span<const std::uint8_t> state) override;

  std::uint32_t latencySamples() const override;
  std::uint32_t tailSamples() const override;

  bool hasEditor() const override { return hasEditor_; }
  bool openEditor(void* parentWindow, float contentScale) override;
  void closeEditor() override;
  bool editorOpen() const override { return static_cast<bool>(view_); }
  EditorSize editorSize() const override;
  bool editorResizable() const override;
  EditorSize constrainEditorSize(EditorSize proposed) override;
  void setEditorSize(EditorSize size) override;
  void setEditorScale(float contentScale) override;

  bool crashed() const override { return crashed_.load(std::memory_order_relaxed); }
  std::uint32_t crashCode() const override { return crashCode_.load(std::memory_order_relaxed); }

  // Vindos de HostCallbacks.
  void pushEdit(ParamID id, ParamValue value) noexcept;
  void addRestartFlags(int32 flags) noexcept { restartFlags_.fetch_or(flags); }
  tresult onResizeView(IPlugView* view, ViewRect* rect);

 private:
  struct Bus {
    std::string name;
    SpeakerArrangement arrangement = 0;
    int channels = 0;
    bool isMain = false;
  };

  template <typename F>
  bool call(F&& f) const noexcept {
    if (crashed_.load(std::memory_order_relaxed)) {
      return false;
    }
    std::uint32_t code = 0;
    if (guarded(std::forward<F>(f), &code)) {
      return true;
    }
    markCrashed(code);
    return false;
  }
  void markCrashed(std::uint32_t code) const noexcept {
    crashCode_.store(code, std::memory_order_relaxed);
    crashed_.store(true, std::memory_order_relaxed);
    log::code(log::kCodePluginCrashed, code, 0);
  }

  void readBuses();
  void readParams();
  void buildMidiMap();
  void readNoteExpressions();
  void addEvent(Event& e, const PluginEvent& ev) noexcept;
  void allocateBuffers();
  void fillContext(const TransportInfo* transport, int frames) noexcept;
  void convertEvents(const EventBuffer& events) noexcept;
  void zeroOutputs(ProcessBlock& block, int frames) noexcept;

  PluginDescription desc_;
  Module::Ptr module_;
  IPtr<PlugProvider> provider_;
  IPtr<IComponent> component_;
  IPtr<IEditController> controller_;
  IPtr<IAudioProcessor> processor_;
  IPtr<IMidiMapping> midiMapping_;
  HostCallbacks callbacks_{*this};
  IPluginListener* listener_ = nullptr;

  std::vector<ParamInfo> params_;
  std::vector<Bus> inBuses_;
  std::vector<Bus> outBuses_;
  int eventInBuses_ = 0;
  int eventOutBuses_ = 0;
  int mainIn_ = -1;
  int mainOut_ = -1;

  bool prepared_ = false;
  double sampleRate_ = 48000.0;
  int maxBlock_ = 0;
  ProcessMode mode_ = ProcessMode::Realtime;
  std::vector<float> scratch_;
  std::vector<float*> channelPtrs_;
  std::vector<AudioBusBuffers> inBuffers_;
  std::vector<AudioBusBuffers> outBuffers_;
  FixedParameterChanges inChanges_;
  FixedParameterChanges outChanges_;
  IPtr<EventList> inEvents_;
  IPtr<EventList> outEvents_;
  ProcessContext context_{};
  ProcessData data_{};
  // Tipos de Note Expression padrão (bit = NoteExpressionTypeID) que o
  // controller anuncia no barramento 0 (etapa 9). Refeito em
  // kNoteExpressionChanged, durante o áudio.
  std::atomic<std::uint32_t> noteExpressions_{0};
  // Mapa MIDI -> parâmetro (IMidiMapping); -1 = sem mapeamento. Atômico porque
  // pode ser refeito na interface (kMidiCCAssignmentChanged) durante o áudio.
  std::unique_ptr<std::atomic<std::int64_t>[]> midiMap_;

  SpscQueue<ParamChange, 4096> toAudio_;
  SpinLock toAudioLock_;  // performEdit pode vir de mais de uma thread
  SpscQueue<ParamChange, 4096> fromAudio_;
  std::atomic<int32> restartFlags_{0};
  std::atomic<std::uint64_t> lastEdit_{0};

  IPtr<IPlugView> view_;
  bool hasEditor_ = false;
  bool inResizeRequest_ = false;

  mutable std::atomic<bool> crashed_{false};
  mutable std::atomic<std::uint32_t> crashCode_{0};
};

tresult PLUGIN_API HostCallbacks::performEdit(ParamID id, ParamValue value) {
  owner_.pushEdit(id, value);
  return kResultOk;
}

tresult PLUGIN_API HostCallbacks::restartComponent(int32 flags) {
  owner_.addRestartFlags(flags);
  return kResultOk;
}

tresult PLUGIN_API HostCallbacks::resizeView(IPlugView* view, ViewRect* newSize) {
  return owner_.onResizeView(view, newSize);
}

bool Vst3Instance::init(const ClassInfo& info, std::string* error) {
  hostContext();
  bool ok = false;
  if (!call([&] {
        provider_ = owned(new PlugProvider(module_->getFactory(), info, true));
        ok = provider_->initialize();
      })) {
    *error = "Ao iniciar, " + crashText(crashCode());
    return false;
  }
  if (!ok) {
    *error = "O plugin não iniciou (IComponent::initialize falhou)";
    return false;
  }
  component_ = provider_->getComponentPtr();
  controller_ = provider_->getControllerPtr();
  if (!component_) {
    *error = "O plugin não tem componente de áudio";
    return false;
  }
  processor_ = FUnknownPtr<IAudioProcessor>(component_.get());
  if (!processor_) {
    *error = "O componente não implementa IAudioProcessor";
    return false;
  }
  bool probeOk = call([&] {
    if (controller_) {
      controller_->setComponentHandler(&callbacks_);
      midiMapping_ = FUnknownPtr<IMidiMapping>(controller_.get());
    }
    readBuses();
    readParams();
    // O editor é criado e descartado só para saber se existe.
    if (controller_) {
      IPlugView* probe = controller_->createView(ViewType::kEditor);
      if (probe != nullptr) {
        hasEditor_ = probe->isPlatformTypeSupported(kPlatformTypeHWND) == kResultTrue;
        probe->release();
      }
    }
  });
  if (!probeOk) {
    *error = "Ao ler barramentos e parâmetros, " + crashText(crashCode());
    return false;
  }
  desc_.hasEditor = hasEditor_ ? 1 : 0;
  desc_.mainInputChannels = mainIn_ >= 0 ? inBuses_[static_cast<std::size_t>(mainIn_)].channels : 0;
  desc_.mainOutputChannels =
      mainOut_ >= 0 ? outBuses_[static_cast<std::size_t>(mainOut_)].channels : 0;
  midiMap_ = std::make_unique<std::atomic<std::int64_t>[]>(static_cast<std::size_t>(kMidiChannels) *
                                                           kMidiControllers);
  buildMidiMap();
  readNoteExpressions();
  return true;
}

Vst3Instance::~Vst3Instance() {
  closeEditor();
  release();
  if (crashed()) {
    // Nada do plugin é chamado nem liberado depois de uma falha. Se nem a
    // quarentena couber na memória, os ponteiros vazam de propósito.
    try {
      auto keep = std::make_shared<
          std::tuple<IPtr<PlugProvider>, IPtr<IComponent>, IPtr<IEditController>,
                     IPtr<IAudioProcessor>, IPtr<IMidiMapping>, IPtr<IPlugView>, Module::Ptr>>(
          provider_, component_, controller_, processor_, midiMapping_, view_, module_);
      quarantine().push_back(std::move(keep));
      log::warn("Plugin \"{}\" ficou em quarentena após falha (0x{:08X})", desc_.name, crashCode());
    } catch (...) {
      // Sem memória nem para a quarentena: as referências vazam de propósito
      // (take() não chama release()) e o módulo fica carregado.
      (void)provider_.take();
      (void)component_.take();
      (void)controller_.take();
      (void)processor_.take();
      (void)midiMapping_.take();
      (void)view_.take();
      (void)new (std::nothrow) Module::Ptr(std::move(module_));  // NOLINT: vazamento proposital
    }
    return;
  }
  call([&] {
    if (controller_) {
      controller_->setComponentHandler(nullptr);
    }
    midiMapping_ = nullptr;
    processor_ = nullptr;
    controller_ = nullptr;
    component_ = nullptr;
    provider_ = nullptr;  // PlugProvider desconecta e termina os dois lados
  });
}

void Vst3Instance::readBuses() {
  inBuses_.clear();
  outBuses_.clear();
  mainIn_ = -1;
  mainOut_ = -1;
  for (const BusDirection dir : {kInput, kOutput}) {
    auto& list = dir == kInput ? inBuses_ : outBuses_;
    const int32 count = component_->getBusCount(kAudio, dir);
    for (int32 i = 0; i < count; ++i) {
      Vst::BusInfo info{};
      component_->getBusInfo(kAudio, dir, i, info);
      Bus bus;
      bus.name = utf16ToUtf8(info.name);
      bus.isMain = info.busType == kMain;
      SpeakerArrangement arr = 0;
      if (processor_->getBusArrangement(dir, i, arr) == kResultTrue) {
        bus.arrangement = arr;
        bus.channels = SpeakerArr::getChannelCount(arr);
      } else {
        bus.channels = info.channelCount;
      }
      int& main = dir == kInput ? mainIn_ : mainOut_;
      if (bus.isMain && main < 0) {
        main = i;
      }
      list.push_back(std::move(bus));
    }
  }
  eventInBuses_ = component_->getBusCount(kEvent, kInput);
  eventOutBuses_ = component_->getBusCount(kEvent, kOutput);
}

void Vst3Instance::readParams() {
  params_.clear();
  if (!controller_) {
    return;
  }
  const int32 count = controller_->getParameterCount();
  params_.reserve(static_cast<std::size_t>(std::max(count, 0)));
  for (int32 i = 0; i < count; ++i) {
    ParameterInfo pi{};
    if (controller_->getParameterInfo(i, pi) != kResultTrue) {
      continue;
    }
    ParamInfo p;
    p.id = pi.id;
    p.name = utf16ToUtf8(pi.title);
    p.units = utf16ToUtf8(pi.units);
    p.defaultValue = pi.defaultNormalizedValue;
    p.stepCount = pi.stepCount;
    p.automatable = (pi.flags & ParameterInfo::kCanAutomate) != 0;
    p.readOnly = (pi.flags & ParameterInfo::kIsReadOnly) != 0;
    p.isBypass = (pi.flags & ParameterInfo::kIsBypass) != 0;
    params_.push_back(std::move(p));
  }
}

void Vst3Instance::buildMidiMap() {
  for (int i = 0; i < kMidiChannels * kMidiControllers; ++i) {
    midiMap_[static_cast<std::size_t>(i)].store(-1, std::memory_order_relaxed);
  }
  if (!midiMapping_) {
    return;
  }
  call([&] {
    for (int16 ch = 0; ch < kMidiChannels; ++ch) {
      for (int cc = 0; cc < kMidiControllers; ++cc) {
        ParamID id = 0;
        if (midiMapping_->getMidiControllerAssignment(0, ch, static_cast<CtrlNumber>(cc), id) ==
            kResultTrue) {
          midiMap_[static_cast<std::size_t>(ch) * kMidiControllers + static_cast<std::size_t>(cc)]
              .store(id, std::memory_order_relaxed);
        }
      }
    }
  });
}

void Vst3Instance::readNoteExpressions() {
  std::uint32_t mask = 0;
  if (controller_ && eventInBuses_ > 0) {
    call([&] {
      FUnknownPtr<INoteExpressionController> nec(controller_.get());
      if (!nec) {
        return;
      }
      const int32 count = nec->getNoteExpressionCount(0, 0);
      for (int32 i = 0; i < count; ++i) {
        NoteExpressionTypeInfo info{};
        if (nec->getNoteExpressionInfo(0, 0, i, info) == kResultTrue && info.typeId < 32) {
          mask |= 1u << info.typeId;
        }
      }
    });
  }
  noteExpressions_.store(mask, std::memory_order_relaxed);
}

bool Vst3Instance::prepare(double sampleRate, int maxBlock, ProcessMode mode) {
  if (prepared_) {
    release();
  }
  if (crashed() || maxBlock <= 0) {
    return false;
  }
  sampleRate_ = sampleRate;
  maxBlock_ = maxBlock;
  mode_ = mode;
  bool ok = false;
  const bool survived = call([&] {
    // Barramentos principais em estéreo quando o plugin aceitar.
    std::vector<SpeakerArrangement> ins;
    std::vector<SpeakerArrangement> outs;
    ins.reserve(inBuses_.size());
    outs.reserve(outBuses_.size());
    for (std::size_t i = 0; i < inBuses_.size(); ++i) {
      ins.push_back(static_cast<int>(i) == mainIn_ ? SpeakerArr::kStereo : inBuses_[i].arrangement);
    }
    for (std::size_t i = 0; i < outBuses_.size(); ++i) {
      outs.push_back(static_cast<int>(i) == mainOut_ ? SpeakerArr::kStereo
                                                     : outBuses_[i].arrangement);
    }
    if (!ins.empty() || !outs.empty()) {
      processor_->setBusArrangements(
          ins.empty() ? nullptr : ins.data(), static_cast<int32>(ins.size()),
          outs.empty() ? nullptr : outs.data(), static_cast<int32>(outs.size()));
    }
    readBuses();  // o plugin pode ter recusado: vale o que ele informar agora
    for (std::size_t i = 0; i < inBuses_.size(); ++i) {
      component_->activateBus(kAudio, kInput, static_cast<int32>(i),
                              static_cast<int>(i) == mainIn_);
    }
    for (std::size_t i = 0; i < outBuses_.size(); ++i) {
      component_->activateBus(kAudio, kOutput, static_cast<int32>(i),
                              static_cast<int>(i) == mainOut_);
    }
    if (eventInBuses_ > 0) {
      component_->activateBus(kEvent, kInput, 0, true);
    }
    if (eventOutBuses_ > 0) {
      component_->activateBus(kEvent, kOutput, 0, true);
    }
    if (processor_->canProcessSampleSize(kSample32) != kResultTrue) {
      return;
    }
    ProcessSetup setup{};
    setup.processMode = mode == ProcessMode::Offline ? kOffline : kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = maxBlock;
    setup.sampleRate = sampleRate;
    if (processor_->setupProcessing(setup) != kResultTrue) {
      return;
    }
    if (component_->setActive(true) != kResultTrue) {
      return;
    }
    allocateBuffers();
    processor_->setProcessing(true);
    ok = true;
  });
  if (!survived) {
    log::error("Plugin \"{}\" falhou ao preparar ({})", desc_.name, crashText(crashCode()));
    return false;
  }
  if (!ok) {
    log::error("Plugin \"{}\" recusou {} Hz / bloco {} em 32 bits", desc_.name, sampleRate,
               maxBlock);
    return false;
  }
  prepared_ = true;
  return true;
}

void Vst3Instance::allocateBuffers() {
  std::size_t channels = 0;
  for (const Bus& b : inBuses_) {
    channels += static_cast<std::size_t>(b.channels);
  }
  for (const Bus& b : outBuses_) {
    channels += static_cast<std::size_t>(b.channels);
  }
  scratch_.assign(channels * static_cast<std::size_t>(maxBlock_), 0.0f);
  channelPtrs_.resize(channels);
  for (std::size_t c = 0; c < channels; ++c) {
    channelPtrs_[c] = scratch_.data() + c * static_cast<std::size_t>(maxBlock_);
  }
  std::size_t next = 0;
  auto assign = [&](const std::vector<Bus>& buses, std::vector<AudioBusBuffers>& buffers) {
    buffers.assign(buses.size(), AudioBusBuffers{});
    for (std::size_t i = 0; i < buses.size(); ++i) {
      buffers[i].numChannels = buses[i].channels;
      buffers[i].silenceFlags = 0;
      buffers[i].channelBuffers32 = buses[i].channels > 0 ? &channelPtrs_[next] : nullptr;
      next += static_cast<std::size_t>(buses[i].channels);
    }
  };
  assign(inBuses_, inBuffers_);
  assign(outBuses_, outBuffers_);

  const int capacity = std::clamp(static_cast<int>(params_.size()), 8, 4096);
  inChanges_.setCapacity(capacity);
  outChanges_.setCapacity(capacity);
  inEvents_ = owned(new EventList(kEventCapacity));
  outEvents_ = owned(new EventList(kEventCapacity));

  data_ = ProcessData{};
  data_.processMode = mode_ == ProcessMode::Offline ? kOffline : kRealtime;
  data_.symbolicSampleSize = kSample32;
  data_.numInputs = static_cast<int32>(inBuffers_.size());
  data_.numOutputs = static_cast<int32>(outBuffers_.size());
  data_.inputs = inBuffers_.empty() ? nullptr : inBuffers_.data();
  data_.outputs = outBuffers_.empty() ? nullptr : outBuffers_.data();
  data_.inputParameterChanges = &inChanges_;
  data_.outputParameterChanges = &outChanges_;
  data_.inputEvents = eventInBuses_ > 0 ? inEvents_.get() : nullptr;
  data_.outputEvents = eventOutBuses_ > 0 ? outEvents_.get() : nullptr;
  data_.processContext = &context_;
  context_ = ProcessContext{};
}

void Vst3Instance::release() {
  if (!prepared_) {
    return;
  }
  prepared_ = false;
  call([&] {
    processor_->setProcessing(false);
    component_->setActive(false);
  });
}

void Vst3Instance::reset() {
  // O VST3 não tem reset: desativar e reativar limpa o estado interno.
  // Só com o áudio fora desta instância.
  if (!prepared_) {
    return;
  }
  call([&] {
    processor_->setProcessing(false);
    component_->setActive(false);
    component_->setActive(true);
    processor_->setProcessing(true);
  });
}

void Vst3Instance::fillContext(const TransportInfo* t, int frames) noexcept {
  context_.sampleRate = sampleRate_;
  context_.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid |
                   ProcessContext::kProjectTimeMusicValid | ProcessContext::kBarPositionValid |
                   ProcessContext::kContTimeValid;
  if (t != nullptr) {
    if (t->playing) {
      context_.state |= ProcessContext::kPlaying;
    }
    if (t->looping) {
      context_.state |= ProcessContext::kCycleActive | ProcessContext::kCycleValid;
      context_.cycleStartMusic = t->loopStartPpq;
      context_.cycleEndMusic = t->loopEndPpq;
    }
    context_.tempo = t->tempo;
    context_.timeSigNumerator = t->timeSigNumerator;
    context_.timeSigDenominator = t->timeSigDenominator;
    context_.projectTimeSamples = t->samplePosition;
    context_.projectTimeMusic = t->ppqPosition;
    context_.barPositionMusic = t->barStartPpq;
  } else {
    context_.tempo = 120.0;
    context_.timeSigNumerator = 4;
    context_.timeSigDenominator = 4;
  }
  context_.continousTimeSamples += frames;
}

void Vst3Instance::addEvent(Event& e, const PluginEvent& ev) noexcept {
  if (eventInBuses_ == 0) {
    return;
  }
  e.busIndex = 0;
  e.sampleOffset = ev.sampleOffset;
  e.flags = Event::kIsLive;
  if (inEvents_->addEvent(e) != kResultOk) {
    log::code(log::kCodeQueueFull, ev.data1, 1);
  }
}

void Vst3Instance::convertEvents(const EventBuffer& events) noexcept {
  for (std::uint32_t i = 0; i < events.count; ++i) {
    const PluginEvent& ev = events.data[i];
    switch (ev.type) {
      case PluginEvent::Type::NoteOn:
      case PluginEvent::Type::NoteOff: {
        if (eventInBuses_ == 0) {
          break;
        }
        Event e{};
        e.busIndex = 0;
        e.sampleOffset = ev.sampleOffset;
        e.flags = Event::kIsLive;
        if (ev.type == PluginEvent::Type::NoteOn) {
          e.type = Event::kNoteOnEvent;
          e.noteOn.channel = ev.channel;
          e.noteOn.pitch = ev.data1;
          e.noteOn.velocity = ev.value;
          e.noteOn.noteId = ev.noteId;
        } else {
          e.type = Event::kNoteOffEvent;
          e.noteOff.channel = ev.channel;
          e.noteOff.pitch = ev.data1;
          e.noteOff.velocity = ev.value;
          e.noteOff.noteId = ev.noteId;
        }
        if (inEvents_->addEvent(e) != kResultOk) {
          log::code(log::kCodeQueueFull, ev.data1, 1);
        }
        break;
      }
      case PluginEvent::Type::PolyPressure: {
        Event e{};
        e.type = Event::kPolyPressureEvent;
        e.polyPressure.channel = ev.channel;
        e.polyPressure.pitch = ev.data1;
        e.polyPressure.pressure = ev.value;
        e.polyPressure.noteId = ev.noteId;
        addEvent(e, ev);
        break;
      }
      case PluginEvent::Type::NoteExpression: {
        // A pressão da nota é o PolyPressure do VST3; o resto, os tipos
        // padrão que o controller anuncia (unidades normalizadas).
        Event e{};
        if (ev.expression == NoteExpression::Pressure) {
          e.type = Event::kPolyPressureEvent;
          e.polyPressure.channel = ev.channel;
          e.polyPressure.pitch = ev.data1;
          e.polyPressure.pressure = ev.value;
          e.polyPressure.noteId = ev.noteId;
          addEvent(e, ev);
          break;
        }
        NoteExpressionTypeID type = kVolumeTypeID;
        double value = 0.0;
        switch (ev.expression) {
          case NoteExpression::Tuning:
            type = kTuningTypeID;
            value = 0.5 + ev.value / 240.0;
            break;
          case NoteExpression::Volume:
            type = kVolumeTypeID;
            value = ev.value / 4.0;
            break;
          case NoteExpression::Pan:
            type = kPanTypeID;
            value = ev.value;
            break;
          case NoteExpression::Brightness:
            type = kBrightnessTypeID;
            value = ev.value;
            break;
          case NoteExpression::Pressure:
            break;
        }
        if (ev.noteId < 0 ||
            (noteExpressions_.load(std::memory_order_relaxed) & (1u << type)) == 0) {
          break;
        }
        e.type = Event::kNoteExpressionValueEvent;
        e.noteExpressionValue.typeId = type;
        e.noteExpressionValue.noteId = ev.noteId;
        e.noteExpressionValue.value = std::clamp(value, 0.0, 1.0);
        addEvent(e, ev);
        break;
      }
      case PluginEvent::Type::ParamMod:
        break;  // o VST3 não tem modulação por nota de parâmetros
      case PluginEvent::Type::ControlChange:
      case PluginEvent::Type::PitchBend:
      case PluginEvent::Type::ChannelPressure: {
        const int cc = ev.type == PluginEvent::Type::PitchBend         ? kPitchBend
                       : ev.type == PluginEvent::Type::ChannelPressure ? kAfterTouch
                                                                       : ev.data1;
        if (ev.channel >= kMidiChannels || cc >= kMidiControllers) {
          break;
        }
        const std::int64_t id = midiMap_[static_cast<std::size_t>(ev.channel) * kMidiControllers +
                                         static_cast<std::size_t>(cc)]
                                    .load(std::memory_order_relaxed);
        if (id >= 0) {
          inChanges_.add(static_cast<ParamID>(id), ev.sampleOffset, ev.value);
          fromAudio_.tryPush({static_cast<ParamID>(id), ev.sampleOffset, ev.value});
        }
        break;
      }
    }
  }
}

void Vst3Instance::zeroOutputs(ProcessBlock& block, int frames) noexcept {
  for (int c = 0; c < block.numOutputChannels; ++c) {
    std::fill_n(block.outputs[c], frames, 0.0f);
  }
}

void Vst3Instance::process(ProcessBlock& block) noexcept {
  const int frames = std::min(block.numFrames, maxBlock_);
  if (!prepared_ || crashed() || frames <= 0) {
    zeroOutputs(block, std::max(block.numFrames, 0));
    return;
  }
  inChanges_.clear();
  outChanges_.clear();
  inEvents_->clear();
  outEvents_->clear();

  ParamChange pc;
  while (toAudio_.tryPop(pc)) {
    if (!inChanges_.add(pc.id, 0, pc.value)) {
      log::code(log::kCodeQueueFull, pc.id, 0);
    }
  }
  if (block.inParams != nullptr) {
    const ParamChangeBuffer& in = *block.inParams;
    for (std::uint32_t i = 0; i < in.count; ++i) {
      const ParamChange& c = in.data[i];
      inChanges_.add(c.id, c.sampleOffset, c.value);
      // Automação e controladores MIDI também movem o editor: o último valor
      // de cada sequência do mesmo parâmetro vai para o controller em idle().
      if (i + 1 == in.count || in.data[i + 1].id != c.id) {
        fromAudio_.tryPush(c);
      }
    }
  }
  if (block.inEvents != nullptr) {
    convertEvents(*block.inEvents);
  }

  // Entrada principal; as auxiliares recebem silêncio.
  for (std::size_t b = 0; b < inBuffers_.size(); ++b) {
    AudioBusBuffers& bus = inBuffers_[b];
    for (int32 c = 0; c < bus.numChannels; ++c) {
      float* dst = bus.channelBuffers32[c];
      const bool main = static_cast<int>(b) == mainIn_ && block.numInputChannels > 0;
      if (main) {
        const float* src = block.inputs[std::min<int>(c, block.numInputChannels - 1)];
        std::copy_n(src, frames, dst);
      } else {
        std::fill_n(dst, frames, 0.0f);
      }
    }
    bus.silenceFlags = 0;
  }
  for (AudioBusBuffers& bus : outBuffers_) {
    bus.silenceFlags = 0;
  }

  fillContext(block.transport, frames);
  data_.numSamples = frames;
  if (!call([this] { processor_->process(data_); })) {
    zeroOutputs(block, block.numFrames);
    return;
  }

  // Saída principal; um plugin mono é duplicado nos dois canais.
  if (mainOut_ >= 0 && outBuffers_[static_cast<std::size_t>(mainOut_)].numChannels > 0) {
    const AudioBusBuffers& bus = outBuffers_[static_cast<std::size_t>(mainOut_)];
    for (int c = 0; c < block.numOutputChannels; ++c) {
      const float* src = bus.channelBuffers32[std::min<int32>(c, bus.numChannels - 1)];
      std::copy_n(src, frames, block.outputs[c]);
    }
  } else {
    zeroOutputs(block, frames);
  }
  if (frames < block.numFrames) {
    for (int c = 0; c < block.numOutputChannels; ++c) {
      std::fill(block.outputs[c] + frames, block.outputs[c] + block.numFrames, 0.0f);
    }
  }

  // Parâmetros de saída: para a interface e para quem chamou.
  const int32 outCount = outChanges_.getParameterCount();
  for (int32 i = 0; i < outCount; ++i) {
    IParamValueQueue* q = outChanges_.getParameterData(i);
    const int32 points = q->getPointCount();
    for (int32 p = 0; p < points; ++p) {
      int32 offset = 0;
      ParamValue value = 0.0;
      q->getPoint(p, offset, value);
      if (block.outParams != nullptr) {
        block.outParams->push({q->getParameterId(), offset, value});
      }
      if (p == points - 1) {
        fromAudio_.tryPush({q->getParameterId(), offset, value});
      }
    }
  }
  if (block.outEvents != nullptr && eventOutBuses_ > 0) {
    const int32 n = outEvents_->getEventCount();
    for (int32 i = 0; i < n; ++i) {
      Event e{};
      if (outEvents_->getEvent(i, e) != kResultOk) {
        continue;
      }
      PluginEvent out;
      out.sampleOffset = e.sampleOffset;
      if (e.type == Event::kNoteOnEvent) {
        out.type = PluginEvent::Type::NoteOn;
        out.channel = static_cast<std::uint8_t>(e.noteOn.channel);
        out.data1 = static_cast<std::uint8_t>(e.noteOn.pitch);
        out.value = e.noteOn.velocity;
        out.noteId = e.noteOn.noteId;
      } else if (e.type == Event::kNoteOffEvent) {
        out.type = PluginEvent::Type::NoteOff;
        out.channel = static_cast<std::uint8_t>(e.noteOff.channel);
        out.data1 = static_cast<std::uint8_t>(e.noteOff.pitch);
        out.value = e.noteOff.velocity;
        out.noteId = e.noteOff.noteId;
      } else if (e.type == Event::kLegacyMIDICCOutEvent) {
        if (e.midiCCOut.controlNumber == kPitchBend) {
          out.type = PluginEvent::Type::PitchBend;
          const int bend = (e.midiCCOut.value & 0x7F) | ((e.midiCCOut.value2 & 0x7F) << 7);
          out.value = static_cast<float>(bend) / 16383.0f;
        } else if (e.midiCCOut.controlNumber < 128) {
          out.type = PluginEvent::Type::ControlChange;
          out.data1 = e.midiCCOut.controlNumber;
          out.value = static_cast<float>(e.midiCCOut.value & 0x7F) / 127.0f;
        } else {
          continue;
        }
        out.channel = static_cast<std::uint8_t>(e.midiCCOut.channel & 0x0F);
      } else {
        continue;
      }
      block.outEvents->push(out);
    }
  }
}

BusLayout Vst3Instance::busLayout() const {
  BusLayout layout;
  for (std::size_t i = 0; i < inBuses_.size(); ++i) {
    layout.inputs.push_back({inBuses_[i].name, inBuses_[i].channels, inBuses_[i].isMain,
                             static_cast<int>(i) == mainIn_});
  }
  for (std::size_t i = 0; i < outBuses_.size(); ++i) {
    layout.outputs.push_back({outBuses_[i].name, outBuses_[i].channels, outBuses_[i].isMain,
                              static_cast<int>(i) == mainOut_});
  }
  return layout;
}

bool Vst3Instance::setBusLayout(const BusLayout& layout) {
  // Etapa 1: só o número de canais dos barramentos; vale no próximo prepare().
  if (prepared_ || layout.inputs.size() != inBuses_.size() ||
      layout.outputs.size() != outBuses_.size()) {
    return false;
  }
  std::vector<SpeakerArrangement> ins;
  std::vector<SpeakerArrangement> outs;
  ins.reserve(layout.inputs.size());
  outs.reserve(layout.outputs.size());
  for (const plugins::BusInfo& b : layout.inputs) {
    ins.push_back(b.channels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo);
  }
  for (const plugins::BusInfo& b : layout.outputs) {
    outs.push_back(b.channels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo);
  }
  tresult result = kResultFalse;
  call([&] {
    result = processor_->setBusArrangements(
        ins.empty() ? nullptr : ins.data(), static_cast<int32>(ins.size()),
        outs.empty() ? nullptr : outs.data(), static_cast<int32>(outs.size()));
    readBuses();
  });
  return result == kResultTrue;
}

double Vst3Instance::paramValue(std::uint32_t id) const {
  double v = 0.0;
  if (controller_) {
    call([&] { v = controller_->getParamNormalized(id); });
  }
  return v;
}

std::string Vst3Instance::paramText(std::uint32_t id, double value) const {
  String128 text{};
  std::string out;
  if (controller_) {
    call([&] {
      if (controller_->getParamStringByValue(id, value, text) == kResultTrue) {
        out = utf16ToUtf8(text);
      }
    });
  }
  return out;
}

void Vst3Instance::pushEdit(ParamID id, ParamValue value) noexcept {
  const std::uint64_t serial = (lastEdit_.load(std::memory_order_relaxed) >> 32) + 1;
  lastEdit_.store(serial << 32 | id, std::memory_order_relaxed);
  toAudioLock_.lock();
  const bool ok = toAudio_.tryPush({id, 0, value});
  toAudioLock_.unlock();
  if (!ok) {
    log::code(log::kCodeQueueFull, id, 2);
  }
}

void Vst3Instance::setParam(std::uint32_t id, double value) {
  value = std::clamp(value, 0.0, 1.0);
  if (controller_) {
    call([&] { controller_->setParamNormalized(id, value); });
  }
  pushEdit(id, value);
}

bool Vst3Instance::idle() {
  if (crashed()) {
    return false;
  }
  bool changed = false;
  ParamChange pc;
  while (fromAudio_.tryPop(pc)) {
    if (controller_) {
      call([&] { controller_->setParamNormalized(pc.id, pc.value); });
    }
    changed = true;
  }
  const int32 flags = restartFlags_.exchange(0);
  if (flags != 0) {
    changed = true;
    if ((flags & (kParamValuesChanged | kParamTitlesChanged)) != 0) {
      call([&] { readParams(); });
      if (listener_ != nullptr) {
        listener_->parametersChanged();
      }
    }
    if ((flags & kMidiCCAssignmentChanged) != 0) {
      buildMidiMap();
    }
    if ((flags & kNoteExpressionChanged) != 0) {
      readNoteExpressions();
    }
    if ((flags & kLatencyChanged) != 0 && listener_ != nullptr) {
      listener_->latencyChanged();
    }
    if ((flags & (kIoChanged | kIoTitlesChanged)) != 0 && listener_ != nullptr) {
      listener_->busesChanged();
    }
    if ((flags & kReloadComponent) != 0 && listener_ != nullptr) {
      listener_->restartRequested();
    }
  }
  return changed;
}

std::vector<std::uint8_t> Vst3Instance::saveState() {
  std::vector<std::uint8_t> out;
  IPtr<MemoryStream> comp = owned(new MemoryStream());
  IPtr<MemoryStream> ctrl = owned(new MemoryStream());
  int64 compSize = 0;
  int64 ctrlSize = 0;
  const bool ok = call([&] {
    if (component_->getState(comp) == kResultTrue) {
      comp->tell(&compSize);
    }
    if (controller_ && controller_->getState(ctrl) == kResultTrue) {
      ctrl->tell(&ctrlSize);
    }
  });
  if (!ok) {
    return out;
  }
  auto put32 = [&](std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
      out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
  };
  put32(kStateMagic);
  put32(kStateVersion);
  put32(static_cast<std::uint32_t>(compSize));
  out.insert(out.end(), comp->getData(), comp->getData() + compSize);
  put32(static_cast<std::uint32_t>(ctrlSize));
  out.insert(out.end(), ctrl->getData(), ctrl->getData() + ctrlSize);
  return out;
}

bool Vst3Instance::loadState(std::span<const std::uint8_t> state) {
  std::size_t pos = 0;
  auto get32 = [&](std::uint32_t& v) {
    if (pos + 4 > state.size()) {
      return false;
    }
    v = 0;
    for (int i = 0; i < 4; ++i) {
      v |= static_cast<std::uint32_t>(state[pos + static_cast<std::size_t>(i)]) << (8 * i);
    }
    pos += 4;
    return true;
  };
  std::uint32_t magic = 0;
  std::uint32_t version = 0;
  std::uint32_t compSize = 0;
  if (!get32(magic) || magic != kStateMagic || !get32(version) || version != kStateVersion ||
      !get32(compSize) || pos + compSize > state.size()) {
    return false;
  }
  std::vector<std::uint8_t> comp(state.begin() + static_cast<std::ptrdiff_t>(pos),
                                 state.begin() + static_cast<std::ptrdiff_t>(pos + compSize));
  pos += compSize;
  std::uint32_t ctrlSize = 0;
  if (!get32(ctrlSize) || pos + ctrlSize > state.size()) {
    return false;
  }
  std::vector<std::uint8_t> ctrl(state.begin() + static_cast<std::ptrdiff_t>(pos),
                                 state.begin() + static_cast<std::ptrdiff_t>(pos + ctrlSize));
  bool ok = true;
  const bool survived = call([&] {
    IPtr<MemoryStream> compStream =
        owned(new MemoryStream(comp.data(), static_cast<TSize>(comp.size())));
    if (component_->setState(compStream) != kResultTrue) {
      ok = false;
    }
    if (controller_) {
      compStream->seek(0, IBStream::kIBSeekSet, nullptr);
      controller_->setComponentState(compStream);
      if (!ctrl.empty()) {
        IPtr<MemoryStream> ctrlStream =
            owned(new MemoryStream(ctrl.data(), static_cast<TSize>(ctrl.size())));
        controller_->setState(ctrlStream);
      }
    }
  });
  return survived && ok;
}

std::uint32_t Vst3Instance::latencySamples() const {
  std::uint32_t v = 0;
  call([&] { v = processor_->getLatencySamples(); });
  return v;
}

std::uint32_t Vst3Instance::tailSamples() const {
  std::uint32_t v = 0;
  call([&] { v = processor_->getTailSamples(); });
  return v;  // kInfiniteTail = 0xFFFFFFFF: quem chamar trata como "nunca suspender"
}

bool Vst3Instance::openEditor(void* parentWindow, float contentScale) {
  if (view_) {
    return true;
  }
  if (!controller_ || !hasEditor_) {
    return false;
  }
  bool ok = false;
  call([&] {
    IPlugView* v = controller_->createView(ViewType::kEditor);
    if (v == nullptr) {
      return;
    }
    view_ = owned(v);
    view_->setFrame(&callbacks_);
    FUnknownPtr<IPlugViewContentScaleSupport> scale(view_.get());
    if (scale) {
      scale->setContentScaleFactor(contentScale);
    }
    ok = view_->attached(parentWindow, kPlatformTypeHWND) == kResultTrue;
    if (ok && scale) {
      scale->setContentScaleFactor(contentScale);
    }
  });
  if (!ok) {
    if (view_ && !crashed()) {
      call([&] { view_->setFrame(nullptr); });
    }
    if (!crashed()) {
      view_ = nullptr;
    }
    return false;
  }
  return true;
}

void Vst3Instance::closeEditor() {
  if (!view_ || crashed()) {
    return;
  }
  call([&] {
    view_->removed();
    view_->setFrame(nullptr);
    view_ = nullptr;
  });
}

EditorSize Vst3Instance::editorSize() const {
  EditorSize size;
  if (view_) {
    call([&] {
      ViewRect r{};
      if (view_->getSize(&r) == kResultTrue) {
        size = {r.getWidth(), r.getHeight()};
      }
    });
  }
  return size;
}

bool Vst3Instance::editorResizable() const {
  bool resizable = false;
  if (view_) {
    call([&] { resizable = view_->canResize() == kResultTrue; });
  }
  return resizable;
}

EditorSize Vst3Instance::constrainEditorSize(EditorSize proposed) {
  if (!view_) {
    return proposed;
  }
  call([&] {
    ViewRect r{0, 0, proposed.width, proposed.height};
    if (view_->checkSizeConstraint(&r) == kResultTrue) {
      proposed = {r.getWidth(), r.getHeight()};
    }
  });
  return proposed;
}

void Vst3Instance::setEditorSize(EditorSize size) {
  if (!view_ || inResizeRequest_) {
    return;
  }
  call([&] {
    ViewRect r{0, 0, size.width, size.height};
    view_->onSize(&r);
  });
}

void Vst3Instance::setEditorScale(float contentScale) {
  if (!view_) {
    return;
  }
  call([&] {
    FUnknownPtr<IPlugViewContentScaleSupport> scale(view_.get());
    if (scale) {
      scale->setContentScaleFactor(contentScale);
    }
  });
}

tresult Vst3Instance::onResizeView(IPlugView* view, ViewRect* rect) {
  if (rect == nullptr || view == nullptr || view != view_.get()) {
    return kInvalidArgument;
  }
  const ViewRect requested = *rect;
  // O host redimensiona a janela e só depois avisa o editor (onSize).
  inResizeRequest_ = true;
  if (listener_ != nullptr) {
    listener_->editorResizeRequested({requested.getWidth(), requested.getHeight()});
  }
  inResizeRequest_ = false;
  ViewRect r = requested;
  view_->onSize(&r);
  return kResultTrue;
}

bool findClass(const Module::Ptr& module, const std::string& id, ClassInfo& out) {
  const auto uid = VST3::UID::fromString(id);
  if (!uid) {
    return false;
  }
  for (const ClassInfo& ci : module->getFactory().classInfos()) {
    if (ci.category() == kVstAudioEffectClass && ci.ID() == *uid) {
      out = ci;
      return true;
    }
  }
  return false;
}

}  // namespace

std::unique_ptr<IPluginInstance> createInstance(const PluginDescription& description,
                                                std::string* error) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  Module::Ptr module = loadModule(description.path, error);
  if (!module) {
    return nullptr;
  }
  ClassInfo info;
  if (!findClass(module, description.id, info)) {
    *error = "A classe " + description.id + " não existe no módulo";
    return nullptr;
  }
  auto instance = std::make_unique<Vst3Instance>(description, module);
  if (!instance->init(info, error)) {
    return nullptr;
  }
  return instance;
}

bool describeModule(const std::string& path, bool instantiate, std::vector<PluginDescription>& out,
                    std::string* error, std::uint32_t* crashCode) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  std::uint32_t code = 0;
  auto crashed = [&](const std::string& where) {
    *error = where + ", " + crashText(code);
    if (crashCode != nullptr) {
      *crashCode = code;
    }
    return false;
  };
  Module::Ptr module = loadModule(path, error, &code);
  if (!module) {
    return code != 0 ? crashed("Ao carregar o módulo") : false;
  }
  std::string factoryVendor;
  std::vector<ClassInfo> classes;
  if (!guarded(
          [&] {
            factoryVendor = module->getFactory().info().vendor();
            classes = module->getFactory().classInfos();
          },
          &code)) {
    return crashed("Ao ler a fábrica");
  }
  for (const ClassInfo& ci : classes) {
    if (ci.category() != kVstAudioEffectClass) {
      continue;
    }
    PluginDescription d;
    d.format = PluginFormat::Vst3;
    d.id = ci.ID().toString();
    d.name = ci.name();
    d.vendor = ci.vendor().empty() ? factoryVendor : ci.vendor();
    d.version = ci.version();
    d.category = ci.subCategoriesString();
    d.isInstrument = d.category.find("Instrument") != std::string::npos;
    d.path = path;
    if (instantiate) {
      std::string err;
      auto inst = std::make_unique<Vst3Instance>(d, module);
      const bool ok = inst->init(ci, &err);
      if (inst->crashed()) {
        code = inst->crashCode();
        return crashed(d.name + ": ao criar o plugin");
      }
      if (!ok) {
        *error = d.name + ": " + err;
        return false;
      }
      d = inst->description();
    }
    out.push_back(std::move(d));
  }
  if (out.empty()) {
    *error = "Nenhuma classe de áudio VST3 no módulo";
    return false;
  }
  return true;
}

}  // namespace naar::plugins::vst3
