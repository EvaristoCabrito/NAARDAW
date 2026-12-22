// Host CLAP (seção 6).
//
// - Módulo: LoadLibrary + clap_entry, compartilhado entre instâncias do mesmo
//   arquivo; init() na primeira carga, deinit() quando a última instância sai.
// - Extensões do host: log, thread-check, params (com request_flush), state,
//   latency, audio-ports, note-ports, gui (win32 embutido), timer-support e
//   tail. Pedidos do plugin feitos fora da thread da interface (callback,
//   reinício, novo tamanho do editor) viram flags atendidas em idle() ou numa
//   janela de mensagens da thread da interface, que também dá os timers.
// - Regras de thread: [main-thread] só na thread que criou a instância;
//   [audio-thread] na thread que chama process(). release() e reset() fazem o
//   papel de thread de áudio na thread da interface, com o áudio fora da
//   instância (a espec do CLAP permite: o papel é simbólico e não concorrente).
// - Parâmetros: o CLAP usa valores reais (min..max); a interface do NAAR usa
//   0..1. A conversão usa a faixa lida em init() e em rescan(ALL), que só
//   acontece com o plugin desativado.
// - Toda chamada para dentro do plugin passa por callGuarded(): uma falha marca
//   a instância e ela deixa de ser chamada.

#include "plugins/clap/clap_instance.h"

#include <windows.h>

#include <clap/clap.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <new>
#include <unordered_map>

#include "core/log.h"
#include "core/log_codes.h"
#include "core/spsc_queue.h"
#include "naar_version.h"
#include "plugins/guarded_call.h"

namespace naar::plugins::clap {

namespace {

constexpr int kEventCapacity = 1024;
constexpr int kUiQueueCapacity = 4096;

// setParam() da interface para o processador (valor real do CLAP).
struct UiChange {
  clap_id id = 0;
  double plain = 0.0;
};
constexpr std::uint32_t kStateMagic = 0x504C434E;  // "NCLP"
constexpr std::uint32_t kStateVersion = 1;
constexpr UINT kMsgCallback = WM_APP + 1;

std::string crashText(std::uint32_t code) {
  return std::format("o plugin falhou (exceção 0x{:08X})", code);
}

std::wstring widen(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n > 0 ? n - 1 : 0), L'\0');
  if (n > 1) {
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  }
  return w;
}

std::string text(const char* s) {
  return s != nullptr ? std::string(s) : std::string();
}

// --- Módulos -----------------------------------------------------------------

struct Module {
  HMODULE handle = nullptr;
  const clap_plugin_entry_t* entry = nullptr;
  const clap_plugin_factory_t* factory = nullptr;
  bool keepLoaded = false;  // um plugin dele falhou: nunca descarregar

  ~Module() {
    if (keepLoaded || handle == nullptr) {
      return;
    }
    std::uint32_t code = 0;
    if (entry != nullptr && !guarded([&] { entry->deinit(); }, &code)) {
      log::warn("Módulo CLAP falhou em deinit (0x{:08X}); fica carregado", code);
      return;
    }
    FreeLibrary(handle);
  }
};

std::map<std::string, std::weak_ptr<Module>>& moduleRegistry() {
  static std::map<std::string, std::weak_ptr<Module>> registry;
  return registry;
}

std::shared_ptr<Module> loadModule(const std::string& path, std::string* error,
                                   std::uint32_t* crashCode = nullptr) {
  auto& registry = moduleRegistry();
  if (auto it = registry.find(path); it != registry.end()) {
    if (std::shared_ptr<Module> existing = it->second.lock()) {
      return existing;
    }
  }
  auto module = std::make_shared<Module>();
  std::uint32_t code = 0;
  const std::wstring wide = widen(path);
  bool initOk = false;
  const bool survived = guarded(
      [&] {
        module->handle = LoadLibraryExW(wide.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module->handle == nullptr) {
          return;
        }
        module->entry = reinterpret_cast<const clap_plugin_entry_t*>(  // NOLINT
            GetProcAddress(module->handle, "clap_entry"));
        if (module->entry == nullptr || !clap_version_is_compatible(module->entry->clap_version)) {
          return;
        }
        initOk = module->entry->init(path.c_str());
        if (initOk) {
          module->factory = static_cast<const clap_plugin_factory_t*>(
              module->entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        }
      },
      &code);
  if (!survived) {
    module->keepLoaded = true;
    *error = "Ao carregar o módulo, " + crashText(code);
    if (crashCode != nullptr) {
      *crashCode = code;
    }
    // O módulo fica carregado e nunca é liberado (estado inválido).
    (void)new (std::nothrow) std::shared_ptr<Module>(module);  // NOLINT: vazamento proposital
    return nullptr;
  }
  if (module->handle == nullptr) {
    *error = std::format("Não foi possível carregar o módulo (erro {})", GetLastError());
    return nullptr;
  }
  if (module->entry == nullptr) {
    *error = "O módulo não exporta clap_entry";
    module->entry = nullptr;
    return nullptr;
  }
  if (!clap_version_is_compatible(module->entry->clap_version)) {
    *error =
        std::format("Versão do CLAP incompatível ({}.{}.{})", module->entry->clap_version.major,
                    module->entry->clap_version.minor, module->entry->clap_version.revision);
    module->entry = nullptr;
    return nullptr;
  }
  if (!initOk) {
    *error = "clap_entry.init falhou";
    module->entry = nullptr;  // sem init, sem deinit
    return nullptr;
  }
  if (module->factory == nullptr) {
    *error = "O módulo não tem clap.plugin-factory";
    return nullptr;
  }
  registry[path] = module;
  return module;
}

// Objetos de plugins que falharam: nunca liberados.
std::vector<std::shared_ptr<void>>& quarantine() {
  static auto* q = new std::vector<std::shared_ptr<void>>();
  return *q;
}

// Papel de thread de áudio (thread-check). Contador: pode aninhar.
thread_local int tAudioRole = 0;

struct AudioRole {
  AudioRole() noexcept { ++tAudioRole; }
  ~AudioRole() { --tAudioRole; }
  AudioRole(const AudioRole&) = delete;
  AudioRole& operator=(const AudioRole&) = delete;
};

// Eventos de entrada e saída de um bloco, em memória fixa.
union EventStorage {
  clap_event_header_t header;
  clap_event_note_t note;
  clap_event_param_value_t param;
  clap_event_param_mod_t mod;
  clap_event_note_expression_t expression;
  clap_event_midi_t midi;
};

class ClapInstance;

// --- Janela de mensagens da thread da interface: timers e callbacks ------------

struct Hub {
  HWND hwnd = nullptr;
  DWORD thread = 0;
  std::vector<ClapInstance*> instances;
  std::unordered_map<UINT_PTR, std::pair<ClapInstance*, clap_id>> timers;
  UINT_PTR nextTimer = 1;
};

Hub& hub() {
  static Hub h;
  return h;
}

LRESULT CALLBACK hubProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

HWND hubWindow() {
  Hub& h = hub();
  if (h.hwnd != nullptr) {
    return h.hwnd;
  }
  HINSTANCE instance = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = &hubProc;
  wc.hInstance = instance;
  wc.lpszClassName = L"NaarClapHost";
  RegisterClassExW(&wc);  // falha inofensiva se já registrada
  h.hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance,
                           nullptr);
  h.thread = GetCurrentThreadId();
  return h.hwnd;
}

// --- Instância ----------------------------------------------------------------

class ClapInstance final : public IPluginInstance {
 public:
  ClapInstance(PluginDescription description, std::shared_ptr<Module> module)
      : desc_(std::move(description)), module_(std::move(module)) {
    mainThread_ = GetCurrentThreadId();
    host_.clap_version = CLAP_VERSION;
    host_.host_data = this;
    host_.name = NAAR_PRODUCT_NAME;
    host_.vendor = NAAR_COMPANY_NAME;
    host_.url = "https://github.com/EvaristoCabrito/NAARDAW";
    host_.version = NAAR_VERSION;
    host_.get_extension = &ClapInstance::hostGetExtension;
    host_.request_restart = [](const clap_host_t* h) { self(h)->restartRequested_ = true; };
    host_.request_process = [](const clap_host_t* h) { self(h)->processRequested_ = true; };
    host_.request_callback = [](const clap_host_t* h) { self(h)->requestCallback(); };
    hubWindow();
    hub().instances.push_back(this);
  }
  ~ClapInstance() override;

  bool init(std::string* error);

  const PluginDescription& description() const override { return desc_; }
  void setListener(IPluginListener* listener) override { listener_ = listener; }

  bool prepare(double sampleRate, int maxBlock, ProcessMode mode) override;
  void release() override;
  void reset() override;
  bool isPrepared() const override { return prepared_; }

  void process(ProcessBlock& block) noexcept override;

  BusLayout busLayout() const override { return layout_; }
  bool setBusLayout(const BusLayout& layout) override;

  std::uint32_t paramCount() const override { return static_cast<std::uint32_t>(params_.size()); }
  ParamInfo paramInfo(std::uint32_t index) const override {
    return index < params_.size() ? params_[index] : ParamInfo{};
  }
  double paramValue(std::uint32_t id) const override;
  std::string paramText(std::uint32_t id, double value) const override;
  void setParam(std::uint32_t id, double value) override;
  std::uint64_t lastEdit() const override { return lastEdit_.load(std::memory_order_relaxed); }
  bool takeProcessRequest() noexcept override {
    return processRequested_.exchange(false, std::memory_order_relaxed);
  }
  bool idle() override;

  std::vector<std::uint8_t> saveState() override;
  bool loadState(std::span<const std::uint8_t> state) override;

  std::uint32_t latencySamples() const override;
  std::uint32_t tailSamples() const override;

  bool hasEditor() const override { return hasEditor_; }
  bool openEditor(void* parentWindow, float contentScale) override;
  void closeEditor() override;
  bool editorOpen() const override { return editorOpen_; }
  EditorSize editorSize() const override;
  bool editorResizable() const override;
  EditorSize constrainEditorSize(EditorSize proposed) override;
  void setEditorSize(EditorSize size) override;
  void setEditorScale(float contentScale) override;

  bool crashed() const override { return crashed_.load(std::memory_order_relaxed); }
  std::uint32_t crashCode() const override { return crashCode_.load(std::memory_order_relaxed); }

  // Vindos da janela de mensagens (thread da interface).
  void serviceCallbacks();
  void onTimer(clap_id id) {
    if (timerExt_ != nullptr) {
      call([&] { timerExt_->on_timer(plugin_, id); });
    }
  }

  const clap_plugin_descriptor_t* pluginDescriptor() const { return plugin_->desc; }

 private:
  struct Range {
    double min = 0.0;
    double max = 1.0;
    bool stepped = false;
    bool polyphonic = false;  // aceita CLAP_EVENT_PARAM_MOD por nota
    // Devolvido em todo evento do parâmetro. A espec permite nulo, mas há
    // plugins (clap-juce-extensions antigo, Odin 2) que caem sem ele.
    void* cookie = nullptr;
  };
  struct Port {
    std::string name;
    std::uint32_t channels = 0;
    bool isMain = false;
  };

  static ClapInstance* self(const clap_host_t* h) {
    return static_cast<ClapInstance*>(h->host_data);
  }
  static const void* hostGetExtension(const clap_host_t* h, const char* id);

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
    module_->keepLoaded = true;
    log::code(log::kCodePluginCrashed, code, 0);
  }

  template <typename T>
  const T* extension(const char* id) {
    const void* p = nullptr;
    call([&] { p = plugin_->get_extension(plugin_, id); });
    return static_cast<const T*>(p);
  }

  void readPorts();
  void readParams();
  void allocateBuffers();
  void requestCallback() {
    callbackRequested_ = true;
    if (hub().hwnd != nullptr) {
      PostMessageW(hub().hwnd, kMsgCallback, 0, 0);
    }
  }

  double toNormalized(clap_id id, double plain) const noexcept {
    const auto it = ranges_.find(id);
    if (it == ranges_.end() || it->second.max <= it->second.min) {
      return std::clamp(plain, 0.0, 1.0);
    }
    return std::clamp((plain - it->second.min) / (it->second.max - it->second.min), 0.0, 1.0);
  }
  void* cookie(clap_id id) const noexcept {
    const auto it = ranges_.find(id);
    return it != ranges_.end() ? it->second.cookie : nullptr;
  }
  double toPlain(clap_id id, double normalized) const noexcept {
    const auto it = ranges_.find(id);
    if (it == ranges_.end()) {
      return normalized;
    }
    double v =
        it->second.min + std::clamp(normalized, 0.0, 1.0) * (it->second.max - it->second.min);
    if (it->second.stepped) {
      v = std::round(v);
    }
    return v;
  }
  void noteEdit(clap_id id) noexcept {
    const std::uint64_t serial = (lastEdit_.load(std::memory_order_relaxed) >> 32) + 1;
    lastEdit_.store(serial << 32 | id, std::memory_order_relaxed);
  }

  // Eventos de entrada (ordenados por tempo) e de saída.
  bool addInput(const EventStorage& e) noexcept;
  void sortInputs() noexcept;
  void convertEvent(const PluginEvent& ev) noexcept;
  bool perNoteEvent(const PluginEvent& ev, std::uint32_t time, EventStorage* e) const noexcept;
  void readOutputs(ProcessBlock* block) noexcept;
  void fillTransport(const TransportInfo* t) noexcept;
  void zeroOutputs(ProcessBlock& block, int frames) noexcept;
  void flushOnMainThread();
  static std::uint32_t inSize(const clap_input_events_t* list) {
    return static_cast<const ClapInstance*>(list->ctx)->inCount_;
  }
  static const clap_event_header_t* inGet(const clap_input_events_t* list, std::uint32_t index) {
    const auto* me = static_cast<const ClapInstance*>(list->ctx);
    if (index >= me->inCount_) {
      return nullptr;
    }
    return &me->inItems_[static_cast<std::size_t>(me->inKeys_[index] & 0xFFFFFFFFu)].header;
  }
  static bool outPush(const clap_output_events_t* list, const clap_event_header_t* e) {
    auto* me = static_cast<ClapInstance*>(list->ctx);
    if (e == nullptr || e->size > sizeof(EventStorage) || me->outCount_ >= me->outItems_.size()) {
      return false;
    }
    std::memcpy(&me->outItems_[me->outCount_++], e, e->size);
    return true;
  }

  PluginDescription desc_;
  std::shared_ptr<Module> module_;
  clap_host_t host_{};
  const clap_plugin_t* plugin_ = nullptr;
  IPluginListener* listener_ = nullptr;
  DWORD mainThread_ = 0;

  const clap_plugin_params_t* paramsExt_ = nullptr;
  const clap_plugin_state_t* stateExt_ = nullptr;
  const clap_plugin_latency_t* latencyExt_ = nullptr;
  const clap_plugin_tail_t* tailExt_ = nullptr;
  const clap_plugin_audio_ports_t* audioPortsExt_ = nullptr;
  const clap_plugin_note_ports_t* notePortsExt_ = nullptr;
  const clap_plugin_gui_t* guiExt_ = nullptr;
  const clap_plugin_timer_support_t* timerExt_ = nullptr;
  const clap_plugin_render_t* renderExt_ = nullptr;

  std::vector<ParamInfo> params_;
  std::unordered_map<clap_id, Range> ranges_;
  std::vector<Port> inPorts_;
  std::vector<Port> outPorts_;
  BusLayout layout_;
  int mainIn_ = -1;
  int mainOut_ = -1;
  bool noteIn_ = false;
  std::uint32_t noteDialects_ = 0;

  bool prepared_ = false;
  bool processing_ = false;
  double sampleRate_ = 48000.0;
  int maxBlock_ = 0;
  std::int64_t steadyTime_ = 0;
  std::vector<float> scratch_;
  std::vector<float*> channelPtrs_;
  std::vector<clap_audio_buffer_t> inBuffers_;
  std::vector<clap_audio_buffer_t> outBuffers_;
  clap_event_transport_t transport_{};
  clap_process_t process_{};

  std::vector<EventStorage> inItems_;
  std::vector<std::uint64_t> inKeys_;  // (tempo << 32) | índice: ordem estável
  std::uint32_t inCount_ = 0;
  std::vector<EventStorage> outItems_;
  std::uint32_t outCount_ = 0;
  clap_input_events_t inEvents_{};
  clap_output_events_t outEvents_{};

  SpscQueue<UiChange, kUiQueueCapacity> toAudio_;
  std::atomic<std::uint64_t> lastEdit_{0};

  std::atomic<bool> callbackRequested_{false};
  std::atomic<bool> restartRequested_{false};
  std::atomic<bool> flushRequested_{false};
  std::atomic<bool> processRequested_{false};
  std::atomic<bool> paramsRescan_{false};
  std::atomic<bool> portsRescan_{false};
  std::atomic<std::uint64_t> pendingResize_{0};  // (largura << 32) | altura; 0 = nenhum

  bool hasEditor_ = false;
  bool editorOpen_ = false;
  bool editorResizable_ = false;  // lido ao abrir; set_size só se for
  bool inResizeRequest_ = false;
  std::vector<clap_id> timers_;

  mutable std::atomic<bool> crashed_{false};
  mutable std::atomic<std::uint32_t> crashCode_{0};
};

// --- Extensões do host ---------------------------------------------------------

const void* ClapInstance::hostGetExtension(const clap_host_t* h, const char* id) {
  if (id == nullptr) {
    return nullptr;
  }
  static const clap_host_log_t hostLog{
      [](const clap_host_t* host, clap_log_severity severity, const char* msg) {
        const std::string& name = self(host)->desc_.name;
        switch (severity) {
          case CLAP_LOG_DEBUG:
            log::debug("CLAP \"{}\": {}", name, text(msg));
            break;
          case CLAP_LOG_INFO:
            log::info("CLAP \"{}\": {}", name, text(msg));
            break;
          case CLAP_LOG_WARNING:
            log::warn("CLAP \"{}\": {}", name, text(msg));
            break;
          default:
            log::error("CLAP \"{}\" ({}): {}", name, static_cast<int>(severity), text(msg));
            break;
        }
      }};
  static const clap_host_thread_check_t threadCheck{
      [](const clap_host_t* host) { return GetCurrentThreadId() == self(host)->mainThread_; },
      [](const clap_host_t*) { return tAudioRole > 0; }};
  static const clap_host_params_t params{
      [](const clap_host_t* host, clap_param_rescan_flags flags) {
        if ((flags & (CLAP_PARAM_RESCAN_ALL | CLAP_PARAM_RESCAN_INFO)) != 0) {
          self(host)->paramsRescan_ = true;
        }
      },
      [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
      [](const clap_host_t* host) {
        self(host)->flushRequested_ = true;
        self(host)->processRequested_ = true;
        self(host)->requestCallback();
      }};
  static const clap_host_state_t state{[](const clap_host_t*) {}};
  // A latência só muda durante activate(); quem prepara lê latencySamples() depois.
  static const clap_host_latency_t latency{[](const clap_host_t*) {}};
  static const clap_host_tail_t tail{[](const clap_host_t*) {}};
  static const clap_host_audio_ports_t audioPorts{
      [](const clap_host_t*, uint32_t) { return true; },
      [](const clap_host_t* host, uint32_t) { self(host)->portsRescan_ = true; }};
  static const clap_host_note_ports_t notePorts{
      [](const clap_host_t*) -> uint32_t {
        return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
      },
      [](const clap_host_t* host, uint32_t) { self(host)->portsRescan_ = true; }};
  static const clap_host_gui_t gui{
      [](const clap_host_t*) {},
      [](const clap_host_t* host, uint32_t width, uint32_t height) {
        if (width == 0 || height == 0) {
          return false;
        }
        self(host)->pendingResize_ = (static_cast<std::uint64_t>(width) << 32) | height;
        if (GetCurrentThreadId() == self(host)->mainThread_) {
          self(host)->serviceCallbacks();
        } else {
          self(host)->requestCallback();
        }
        return true;
      },
      [](const clap_host_t*) { return false; }, [](const clap_host_t*) { return false; },
      [](const clap_host_t* host, bool wasDestroyed) {
        if (wasDestroyed) {
          self(host)->editorOpen_ = false;
        }
      }};
  static const clap_host_timer_support_t timer{
      [](const clap_host_t* host, uint32_t periodMs, clap_id* timerId) {
        Hub& hb = hub();
        if (hb.hwnd == nullptr || timerId == nullptr) {
          return false;
        }
        const UINT_PTR id = hb.nextTimer++;
        if (SetTimer(hb.hwnd, id, std::max<uint32_t>(periodMs, 10), nullptr) == 0) {
          return false;
        }
        hb.timers[id] = {self(host), static_cast<clap_id>(id)};
        self(host)->timers_.push_back(static_cast<clap_id>(id));
        *timerId = static_cast<clap_id>(id);
        return true;
      },
      [](const clap_host_t* host, clap_id timerId) {
        Hub& hb = hub();
        const auto it = hb.timers.find(timerId);
        if (it == hb.timers.end() || it->second.first != self(host)) {
          return false;
        }
        KillTimer(hb.hwnd, timerId);
        hb.timers.erase(it);
        std::erase(self(host)->timers_, timerId);
        return true;
      }};

  const std::string_view ext(id);
  if (ext == CLAP_EXT_LOG) {
    return &hostLog;
  }
  if (ext == CLAP_EXT_THREAD_CHECK) {
    return &threadCheck;
  }
  if (ext == CLAP_EXT_PARAMS) {
    return &params;
  }
  if (ext == CLAP_EXT_STATE) {
    return &state;
  }
  if (ext == CLAP_EXT_LATENCY) {
    return &latency;
  }
  if (ext == CLAP_EXT_TAIL) {
    return &tail;
  }
  if (ext == CLAP_EXT_AUDIO_PORTS) {
    return &audioPorts;
  }
  if (ext == CLAP_EXT_NOTE_PORTS) {
    return &notePorts;
  }
  if (ext == CLAP_EXT_GUI) {
    return &gui;
  }
  if (ext == CLAP_EXT_TIMER_SUPPORT) {
    return &timer;
  }
  (void)h;  // as tabelas são as mesmas para todas as instâncias
  return nullptr;
}

LRESULT CALLBACK hubProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Hub& h = hub();
  if (msg == WM_TIMER) {
    const auto it = h.timers.find(wp);
    if (it != h.timers.end()) {
      it->second.first->onTimer(it->second.second);
    }
    return 0;
  }
  if (msg == kMsgCallback) {
    // Cópia: um callback pode criar ou destruir instâncias.
    const std::vector<ClapInstance*> list = h.instances;
    for (ClapInstance* inst : list) {
      if (std::find(h.instances.begin(), h.instances.end(), inst) != h.instances.end()) {
        inst->serviceCallbacks();
      }
    }
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// --- Ciclo de vida ------------------------------------------------------------

bool ClapInstance::init(std::string* error) {
  bool ok = false;
  if (!call([&] {
        plugin_ = module_->factory->create_plugin(module_->factory, &host_, desc_.id.c_str());
        if (plugin_ != nullptr) {
          ok = plugin_->init(plugin_);
        }
      })) {
    *error = "Ao iniciar, " + crashText(crashCode());
    return false;
  }
  if (plugin_ == nullptr) {
    *error = "A fábrica não criou o plugin " + desc_.id;
    return false;
  }
  if (!ok) {
    *error = "O plugin não iniciou (clap_plugin.init falhou)";
    call([&] { plugin_->destroy(plugin_); });
    plugin_ = nullptr;
    return false;
  }
  paramsExt_ = extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
  stateExt_ = extension<clap_plugin_state_t>(CLAP_EXT_STATE);
  latencyExt_ = extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
  tailExt_ = extension<clap_plugin_tail_t>(CLAP_EXT_TAIL);
  audioPortsExt_ = extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
  notePortsExt_ = extension<clap_plugin_note_ports_t>(CLAP_EXT_NOTE_PORTS);
  guiExt_ = extension<clap_plugin_gui_t>(CLAP_EXT_GUI);
  timerExt_ = extension<clap_plugin_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
  renderExt_ = extension<clap_plugin_render_t>(CLAP_EXT_RENDER);
  const bool probeOk = call([&] {
    readPorts();
    readParams();
    hasEditor_ =
        guiExt_ != nullptr && guiExt_->is_api_supported(plugin_, CLAP_WINDOW_API_WIN32, false);
  });
  if (!probeOk) {
    *error = "Ao ler barramentos e parâmetros, " + crashText(crashCode());
    return false;
  }
  desc_.hasEditor = hasEditor_ ? 1 : 0;
  desc_.mainInputChannels =
      mainIn_ >= 0 ? static_cast<int>(inPorts_[static_cast<std::size_t>(mainIn_)].channels) : 0;
  desc_.mainOutputChannels =
      mainOut_ >= 0 ? static_cast<int>(outPorts_[static_cast<std::size_t>(mainOut_)].channels) : 0;
  inEvents_.ctx = this;
  inEvents_.size = &ClapInstance::inSize;
  inEvents_.get = &ClapInstance::inGet;
  outEvents_.ctx = this;
  outEvents_.try_push = &ClapInstance::outPush;
  return true;
}

ClapInstance::~ClapInstance() {
  try {
    Hub& h = hub();
    for (const clap_id id : timers_) {
      KillTimer(h.hwnd, id);
      h.timers.erase(id);
    }
    std::erase(h.instances, this);
    if (plugin_ == nullptr) {
      return;
    }
    closeEditor();
    release();
    if (crashed()) {
      // Nada do plugin é chamado nem liberado depois de uma falha.
      quarantine().push_back(module_);
      log::warn("Plugin \"{}\" ficou em quarentena após falha (0x{:08X})", desc_.name, crashCode());
      return;
    }
    call([&] { plugin_->destroy(plugin_); });
  } catch (...) {
    // Sem memória nem para a quarentena: o módulo fica carregado de propósito.
    (void)new (std::nothrow) std::shared_ptr<Module>(module_);  // NOLINT: vazamento proposital
  }
}

void ClapInstance::readPorts() {
  inPorts_.clear();
  outPorts_.clear();
  mainIn_ = -1;
  mainOut_ = -1;
  if (audioPortsExt_ != nullptr) {
    for (const bool isInput : {true, false}) {
      auto& list = isInput ? inPorts_ : outPorts_;
      int& main = isInput ? mainIn_ : mainOut_;
      const std::uint32_t count = audioPortsExt_->count(plugin_, isInput);
      for (std::uint32_t i = 0; i < count; ++i) {
        clap_audio_port_info_t info{};
        if (!audioPortsExt_->get(plugin_, i, isInput, &info)) {
          continue;
        }
        Port p;
        p.name = info.name;
        p.channels = info.channel_count;
        p.isMain = (info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0;
        if (p.isMain && main < 0) {
          main = static_cast<int>(list.size());
        }
        list.push_back(std::move(p));
      }
      if (main < 0 && !list.empty()) {
        main = 0;  // sem porta marcada como principal: a primeira
      }
    }
  }
  noteIn_ = false;
  noteDialects_ = 0;
  if (notePortsExt_ != nullptr && notePortsExt_->count(plugin_, true) > 0) {
    clap_note_port_info_t info{};
    if (notePortsExt_->get(plugin_, 0, true, &info)) {
      noteIn_ = true;
      noteDialects_ = info.supported_dialects;
    }
  }
  layout_ = BusLayout{};
  for (std::size_t i = 0; i < inPorts_.size(); ++i) {
    layout_.inputs.push_back({inPorts_[i].name, static_cast<int>(inPorts_[i].channels),
                              inPorts_[i].isMain, static_cast<int>(i) == mainIn_});
  }
  for (std::size_t i = 0; i < outPorts_.size(); ++i) {
    layout_.outputs.push_back({outPorts_[i].name, static_cast<int>(outPorts_[i].channels),
                               outPorts_[i].isMain, static_cast<int>(i) == mainOut_});
  }
}

void ClapInstance::readParams() {
  params_.clear();
  ranges_.clear();
  if (paramsExt_ == nullptr) {
    return;
  }
  const std::uint32_t count = paramsExt_->count(plugin_);
  params_.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    clap_param_info_t info{};
    if (!paramsExt_->get_info(plugin_, i, &info)) {
      continue;
    }
    Range r;
    r.min = info.min_value;
    r.max = info.max_value;
    r.stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
    r.polyphonic = (info.flags & CLAP_PARAM_IS_MODULATABLE) != 0 &&
                   (info.flags & (CLAP_PARAM_IS_MODULATABLE_PER_NOTE_ID |
                                  CLAP_PARAM_IS_MODULATABLE_PER_KEY)) != 0;
    r.cookie = info.cookie;
    ranges_[info.id] = r;
    if ((info.flags & CLAP_PARAM_IS_HIDDEN) != 0) {
      continue;
    }
    ParamInfo p;
    p.id = info.id;
    p.name = info.name;
    p.defaultValue =
        r.max > r.min ? std::clamp((info.default_value - r.min) / (r.max - r.min), 0.0, 1.0) : 0.0;
    p.stepCount = r.stepped ? static_cast<int>(std::lround(r.max - r.min)) : 0;
    p.automatable = (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0;
    p.readOnly = (info.flags & CLAP_PARAM_IS_READONLY) != 0;
    p.isBypass = (info.flags & CLAP_PARAM_IS_BYPASS) != 0;
    p.polyphonic = r.polyphonic;
    params_.push_back(std::move(p));
  }
}

bool ClapInstance::prepare(double sampleRate, int maxBlock, ProcessMode mode) {
  if (prepared_) {
    release();
  }
  if (crashed() || maxBlock <= 0 || plugin_ == nullptr) {
    return false;
  }
  sampleRate_ = sampleRate;
  maxBlock_ = maxBlock;
  bool ok = false;
  const bool survived = call([&] {
    if (renderExt_ != nullptr) {
      renderExt_->set(plugin_,
                      mode == ProcessMode::Offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME);
    }
    ok = plugin_->activate(plugin_, sampleRate, 1, static_cast<std::uint32_t>(maxBlock));
    if (ok) {
      readPorts();  // vale o que o plugin informar depois de ativado
    }
  });
  if (!survived) {
    log::error("Plugin \"{}\" falhou ao preparar ({})", desc_.name, crashText(crashCode()));
    return false;
  }
  if (!ok) {
    log::error("Plugin \"{}\" recusou {} Hz / bloco {}", desc_.name, sampleRate, maxBlock);
    return false;
  }
  allocateBuffers();
  processing_ = false;
  steadyTime_ = 0;
  prepared_ = true;
  return true;
}

void ClapInstance::allocateBuffers() {
  std::size_t channels = 0;
  for (const Port& p : inPorts_) {
    channels += p.channels;
  }
  for (const Port& p : outPorts_) {
    channels += p.channels;
  }
  scratch_.assign(channels * static_cast<std::size_t>(maxBlock_), 0.0f);
  channelPtrs_.resize(channels);
  for (std::size_t c = 0; c < channels; ++c) {
    channelPtrs_[c] = scratch_.data() + c * static_cast<std::size_t>(maxBlock_);
  }
  std::size_t next = 0;
  auto assign = [&](const std::vector<Port>& ports, std::vector<clap_audio_buffer_t>& buffers) {
    buffers.assign(ports.size(), clap_audio_buffer_t{});
    for (std::size_t i = 0; i < ports.size(); ++i) {
      buffers[i].data32 = ports[i].channels > 0 ? &channelPtrs_[next] : nullptr;
      buffers[i].channel_count = ports[i].channels;
      next += ports[i].channels;
    }
  };
  assign(inPorts_, inBuffers_);
  assign(outPorts_, outBuffers_);

  const std::size_t capacity = static_cast<std::size_t>(kEventCapacity) + kUiQueueCapacity +
                               std::clamp<std::size_t>(params_.size(), 8, 4096);
  inItems_.assign(capacity, EventStorage{});
  inKeys_.assign(capacity, 0);
  outItems_.assign(static_cast<std::size_t>(kEventCapacity) + 4096, EventStorage{});

  process_ = clap_process_t{};
  process_.audio_inputs = inBuffers_.empty() ? nullptr : inBuffers_.data();
  process_.audio_outputs = outBuffers_.empty() ? nullptr : outBuffers_.data();
  process_.audio_inputs_count = static_cast<std::uint32_t>(inBuffers_.size());
  process_.audio_outputs_count = static_cast<std::uint32_t>(outBuffers_.size());
  process_.in_events = &inEvents_;
  process_.out_events = &outEvents_;
  process_.transport = &transport_;
}

void ClapInstance::release() {
  if (!prepared_) {
    return;
  }
  prepared_ = false;
  call([&] {
    if (processing_) {
      const AudioRole role;
      plugin_->stop_processing(plugin_);
    }
    plugin_->deactivate(plugin_);
  });
  processing_ = false;
}

void ClapInstance::reset() {
  if (!prepared_) {
    return;
  }
  const AudioRole role;
  call([&] { plugin_->reset(plugin_); });
}

// --- Áudio ----------------------------------------------------------------------

bool ClapInstance::addInput(const EventStorage& e) noexcept {
  if (inCount_ >= inItems_.size()) {
    return false;
  }
  inItems_[inCount_] = e;
  inKeys_[inCount_] = (static_cast<std::uint64_t>(e.header.time) << 32) | inCount_;
  ++inCount_;
  return true;
}

void ClapInstance::sortInputs() noexcept {
  // Já em ordem na maioria dos blocos; std::sort não aloca.
  if (!std::is_sorted(inKeys_.begin(), inKeys_.begin() + inCount_)) {
    std::sort(inKeys_.begin(), inKeys_.begin() + inCount_);
  }
}

// NoteExpression e ParamMod (etapa 9) na nota ev.noteId. As unidades da
// expressão são as do CLAP; o ParamMod vem em -1..1 da faixa do parâmetro.
bool ClapInstance::perNoteEvent(const PluginEvent& ev, std::uint32_t time,
                                EventStorage* e) const noexcept {
  if (ev.type == PluginEvent::Type::NoteExpression) {
    clap_event_note_expression_t& x = e->expression;
    x.header.size = sizeof(clap_event_note_expression_t);
    x.header.time = time;
    x.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    x.header.type = CLAP_EVENT_NOTE_EXPRESSION;
    x.header.flags = CLAP_EVENT_IS_LIVE;
    switch (ev.expression) {
      case NoteExpression::Tuning:
        x.expression_id = CLAP_NOTE_EXPRESSION_TUNING;
        break;
      case NoteExpression::Volume:
        x.expression_id = CLAP_NOTE_EXPRESSION_VOLUME;
        break;
      case NoteExpression::Pan:
        x.expression_id = CLAP_NOTE_EXPRESSION_PAN;
        break;
      case NoteExpression::Pressure:
        x.expression_id = CLAP_NOTE_EXPRESSION_PRESSURE;
        break;
      case NoteExpression::Brightness:
        x.expression_id = CLAP_NOTE_EXPRESSION_BRIGHTNESS;
        break;
    }
    x.note_id = ev.noteId;
    x.port_index = 0;
    x.channel = ev.channel;
    x.key = ev.data1;
    x.value = ev.value;
    return true;
  }
  const auto it = ranges_.find(ev.param);
  if (it == ranges_.end() || !it->second.polyphonic) {
    return false;
  }
  clap_event_param_mod_t& m = e->mod;
  m.header.size = sizeof(clap_event_param_mod_t);
  m.header.time = time;
  m.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
  m.header.type = CLAP_EVENT_PARAM_MOD;
  m.header.flags = CLAP_EVENT_IS_LIVE;
  m.param_id = ev.param;
  m.cookie = it->second.cookie;
  m.note_id = ev.noteId;
  m.port_index = 0;
  m.channel = ev.channel;
  m.key = ev.data1;
  m.amount = static_cast<double>(ev.value) * (it->second.max - it->second.min);
  return true;
}

void ClapInstance::convertEvent(const PluginEvent& ev) noexcept {
  if (!noteIn_) {
    return;
  }
  EventStorage e{};
  const bool clapNotes = (noteDialects_ & CLAP_NOTE_DIALECT_CLAP) != 0;
  const bool midi = (noteDialects_ & CLAP_NOTE_DIALECT_MIDI) != 0;
  const auto time = static_cast<std::uint32_t>(std::max(ev.sampleOffset, 0));
  const bool isNote = ev.type == PluginEvent::Type::NoteOn || ev.type == PluginEvent::Type::NoteOff;
  if (ev.type == PluginEvent::Type::NoteExpression || ev.type == PluginEvent::Type::ParamMod) {
    if (!clapNotes || !perNoteEvent(ev, time, &e)) {
      return;  // por nota só no dialeto CLAP; o MIDI não tem como dizer
    }
  } else if (isNote && clapNotes) {
    e.note.header.size = sizeof(clap_event_note_t);
    e.note.header.time = time;
    e.note.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e.note.header.type = static_cast<std::uint16_t>(
        ev.type == PluginEvent::Type::NoteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF);
    e.note.header.flags = CLAP_EVENT_IS_LIVE;
    e.note.note_id = ev.noteId;
    e.note.port_index = 0;
    e.note.channel = ev.channel;
    e.note.key = ev.data1;
    e.note.velocity = ev.value;
  } else if (midi) {
    std::uint8_t status = 0;
    std::uint8_t d1 = ev.data1;
    std::uint8_t d2 = 0;
    const auto to7 = [](float v) {
      return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 127.0f));
    };
    switch (ev.type) {
      case PluginEvent::Type::NoteOn:
        status = 0x90;
        d2 = std::max<std::uint8_t>(to7(ev.value), 1);
        break;
      case PluginEvent::Type::NoteOff:
        status = 0x80;
        d2 = to7(ev.value);
        break;
      case PluginEvent::Type::ControlChange:
        status = 0xB0;
        d2 = to7(ev.value);
        break;
      case PluginEvent::Type::PitchBend: {
        status = 0xE0;
        const auto bend =
            static_cast<int>(std::lround(std::clamp(ev.value, 0.0f, 1.0f) * 16383.0f));
        d1 = static_cast<std::uint8_t>(bend & 0x7F);
        d2 = static_cast<std::uint8_t>((bend >> 7) & 0x7F);
        break;
      }
      case PluginEvent::Type::ChannelPressure:
        status = 0xD0;
        d1 = to7(ev.value);
        break;
      case PluginEvent::Type::PolyPressure:
        status = 0xA0;
        d2 = to7(ev.value);
        break;
      case PluginEvent::Type::NoteExpression:
      case PluginEvent::Type::ParamMod:
        return;  // tratados acima
    }
    e.midi.header.size = sizeof(clap_event_midi_t);
    e.midi.header.time = time;
    e.midi.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e.midi.header.type = CLAP_EVENT_MIDI;
    e.midi.header.flags = CLAP_EVENT_IS_LIVE;
    e.midi.port_index = 0;
    e.midi.data[0] = static_cast<std::uint8_t>(status | (ev.channel & 0x0F));
    e.midi.data[1] = static_cast<std::uint8_t>(d1 & 0x7F);
    e.midi.data[2] = static_cast<std::uint8_t>(d2 & 0x7F);
  } else {
    return;  // só notas CLAP e o evento não é nota
  }
  if (!addInput(e)) {
    log::code(log::kCodeQueueFull, ev.data1, 1);
  }
}

void ClapInstance::fillTransport(const TransportInfo* t) noexcept {
  transport_ = clap_event_transport_t{};
  transport_.header.size = sizeof(clap_event_transport_t);
  transport_.header.type = CLAP_EVENT_TRANSPORT;
  transport_.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
  transport_.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                     CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
  TransportInfo fallback;
  fallback.sampleRate = sampleRate_;
  const TransportInfo& info = t != nullptr ? *t : fallback;
  const auto beats = [](double v) {
    return static_cast<clap_beattime>(std::llround(v * static_cast<double>(CLAP_BEATTIME_FACTOR)));
  };
  if (info.playing) {
    transport_.flags |= CLAP_TRANSPORT_IS_PLAYING;
  }
  if (info.looping) {
    transport_.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
    transport_.loop_start_beats = beats(info.loopStartPpq);
    transport_.loop_end_beats = beats(info.loopEndPpq);
    if (info.tempo > 0.0) {
      transport_.loop_start_seconds = beats(info.loopStartPpq * 60.0 / info.tempo);
      transport_.loop_end_seconds = beats(info.loopEndPpq * 60.0 / info.tempo);
    }
  }
  transport_.tempo = info.tempo;
  transport_.song_pos_beats = beats(info.ppqPosition);
  const double rate = info.sampleRate > 0.0 ? info.sampleRate : sampleRate_;
  transport_.song_pos_seconds = beats(static_cast<double>(info.samplePosition) / rate);
  transport_.bar_start = beats(info.barStartPpq);
  const double barLength =
      info.timeSigDenominator > 0 ? info.timeSigNumerator * 4.0 / info.timeSigDenominator : 4.0;
  transport_.bar_number =
      barLength > 0.0 ? static_cast<std::int32_t>(std::floor(info.barStartPpq / barLength + 0.5))
                      : 0;
  transport_.tsig_num = static_cast<std::uint16_t>(info.timeSigNumerator);
  transport_.tsig_denom = static_cast<std::uint16_t>(info.timeSigDenominator);
}

void ClapInstance::zeroOutputs(ProcessBlock& block, int frames) noexcept {
  for (int c = 0; c < block.numOutputChannels; ++c) {
    std::fill_n(block.outputs[c], frames, 0.0f);
  }
}

void ClapInstance::readOutputs(ProcessBlock* block) noexcept {
  for (std::uint32_t i = 0; i < outCount_; ++i) {
    const EventStorage& e = outItems_[i];
    if (e.header.space_id != CLAP_CORE_EVENT_SPACE_ID) {
      continue;
    }
    switch (e.header.type) {
      case CLAP_EVENT_PARAM_VALUE: {
        const double v = toNormalized(e.param.param_id, e.param.value);
        noteEdit(e.param.param_id);
        if (block != nullptr && block->outParams != nullptr) {
          block->outParams->push({e.param.param_id, static_cast<std::int32_t>(e.header.time), v});
        }
        break;
      }
      case CLAP_EVENT_NOTE_ON:
      case CLAP_EVENT_NOTE_OFF:
        if (block != nullptr && block->outEvents != nullptr) {
          PluginEvent out;
          out.type = e.header.type == CLAP_EVENT_NOTE_ON ? PluginEvent::Type::NoteOn
                                                         : PluginEvent::Type::NoteOff;
          out.sampleOffset = static_cast<std::int32_t>(e.header.time);
          out.channel = static_cast<std::uint8_t>(std::max<int>(e.note.channel, 0) & 0x0F);
          out.data1 = static_cast<std::uint8_t>(std::max<int>(e.note.key, 0) & 0x7F);
          out.value = static_cast<float>(e.note.velocity);
          out.noteId = e.note.note_id;
          block->outEvents->push(out);
        }
        break;
      case CLAP_EVENT_MIDI: {
        if (block == nullptr || block->outEvents == nullptr) {
          break;
        }
        PluginEvent out;
        out.sampleOffset = static_cast<std::int32_t>(e.header.time);
        out.channel = e.midi.data[0] & 0x0F;
        const std::uint8_t status = e.midi.data[0] & 0xF0;
        const std::uint8_t d1 = e.midi.data[1] & 0x7F;
        const std::uint8_t d2 = e.midi.data[2] & 0x7F;
        if (status == 0x90 && d2 > 0) {
          out.type = PluginEvent::Type::NoteOn;
          out.data1 = d1;
          out.value = static_cast<float>(d2) / 127.0f;
        } else if (status == 0x80 || status == 0x90) {
          out.type = PluginEvent::Type::NoteOff;
          out.data1 = d1;
          out.value = static_cast<float>(d2) / 127.0f;
        } else if (status == 0xB0) {
          out.type = PluginEvent::Type::ControlChange;
          out.data1 = d1;
          out.value = static_cast<float>(d2) / 127.0f;
        } else if (status == 0xE0) {
          out.type = PluginEvent::Type::PitchBend;
          out.value = static_cast<float>(d1 | (d2 << 7)) / 16383.0f;
        } else if (status == 0xD0) {
          out.type = PluginEvent::Type::ChannelPressure;
          out.value = static_cast<float>(d1) / 127.0f;
        } else if (status == 0xA0) {
          out.type = PluginEvent::Type::PolyPressure;
          out.data1 = d1;
          out.value = static_cast<float>(d2) / 127.0f;
        } else {
          break;
        }
        block->outEvents->push(out);
        break;
      }
      default:
        break;
    }
  }
}

void ClapInstance::process(ProcessBlock& block) noexcept {
  const int frames = std::min(block.numFrames, maxBlock_);
  if (!prepared_ || crashed() || frames <= 0) {
    zeroOutputs(block, std::max(block.numFrames, 0));
    return;
  }
  const AudioRole role;
  if (!processing_) {
    bool started = false;
    if (!call([&] { started = plugin_->start_processing(plugin_); }) || !started) {
      zeroOutputs(block, block.numFrames);
      return;
    }
    processing_ = true;
  }

  inCount_ = 0;
  outCount_ = 0;
  UiChange change;
  while (toAudio_.tryPop(change)) {
    EventStorage e{};
    e.param.header.size = sizeof(clap_event_param_value_t);
    e.param.header.time = 0;
    e.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e.param.header.type = CLAP_EVENT_PARAM_VALUE;
    e.param.param_id = change.id;
    e.param.cookie = cookie(change.id);
    e.param.note_id = -1;
    e.param.port_index = -1;
    e.param.channel = -1;
    e.param.key = -1;
    e.param.value = change.plain;
    if (!addInput(e)) {
      log::code(log::kCodeQueueFull, change.id, 0);
    }
  }
  if (block.inParams != nullptr) {
    const ParamChangeBuffer& in = *block.inParams;
    for (std::uint32_t i = 0; i < in.count; ++i) {
      const ParamChange& c = in.data[i];
      EventStorage e{};
      e.param.header.size = sizeof(clap_event_param_value_t);
      e.param.header.time =
          static_cast<std::uint32_t>(std::clamp(c.sampleOffset, 0, std::max(frames - 1, 0)));
      e.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      e.param.header.type = CLAP_EVENT_PARAM_VALUE;
      e.param.param_id = c.id;
      e.param.cookie = cookie(c.id);
      e.param.note_id = -1;
      e.param.port_index = -1;
      e.param.channel = -1;
      e.param.key = -1;
      e.param.value = toPlain(c.id, c.value);
      if (!addInput(e)) {
        log::code(log::kCodeQueueFull, c.id, 0);
      }
    }
  }
  if (block.inEvents != nullptr) {
    for (std::uint32_t i = 0; i < block.inEvents->count; ++i) {
      convertEvent(block.inEvents->data[i]);
    }
  }
  sortInputs();

  // Entrada principal; as auxiliares recebem silêncio.
  for (std::size_t p = 0; p < inBuffers_.size(); ++p) {
    clap_audio_buffer_t& buf = inBuffers_[p];
    const bool main = static_cast<int>(p) == mainIn_ && block.numInputChannels > 0;
    for (std::uint32_t c = 0; c < buf.channel_count; ++c) {
      float* dst = buf.data32[c];
      if (main) {
        const float* src =
            block.inputs[std::min<int>(static_cast<int>(c), block.numInputChannels - 1)];
        std::copy_n(src, frames, dst);
      } else {
        std::fill_n(dst, frames, 0.0f);
      }
    }
    buf.constant_mask = 0;
  }
  for (clap_audio_buffer_t& buf : outBuffers_) {
    buf.constant_mask = 0;
  }

  fillTransport(block.transport);
  process_.steady_time = steadyTime_;
  process_.frames_count = static_cast<std::uint32_t>(frames);
  clap_process_status status = CLAP_PROCESS_ERROR;
  if (!call([&] { status = plugin_->process(plugin_, &process_); })) {
    zeroOutputs(block, block.numFrames);
    return;
  }
  steadyTime_ += frames;
  if (status == CLAP_PROCESS_ERROR) {
    zeroOutputs(block, block.numFrames);
    readOutputs(&block);
    return;
  }

  // Saída principal; um plugin mono é duplicado nos dois canais.
  if (mainOut_ >= 0 && outBuffers_[static_cast<std::size_t>(mainOut_)].channel_count > 0) {
    const clap_audio_buffer_t& buf = outBuffers_[static_cast<std::size_t>(mainOut_)];
    for (int c = 0; c < block.numOutputChannels; ++c) {
      const float* src =
          buf.data32[std::min<std::uint32_t>(static_cast<std::uint32_t>(c), buf.channel_count - 1)];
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
  readOutputs(&block);
}

// --- Barramentos e parâmetros --------------------------------------------------

bool ClapInstance::setBusLayout(const BusLayout& layout) {
  // O CLAP não deixa o host escolher os canais sem configurable-audio-ports:
  // só aceita o que o plugin já tem.
  if (layout.inputs.size() != inPorts_.size() || layout.outputs.size() != outPorts_.size()) {
    return false;
  }
  for (std::size_t i = 0; i < inPorts_.size(); ++i) {
    if (layout.inputs[i].channels != static_cast<int>(inPorts_[i].channels)) {
      return false;
    }
  }
  for (std::size_t i = 0; i < outPorts_.size(); ++i) {
    if (layout.outputs[i].channels != static_cast<int>(outPorts_[i].channels)) {
      return false;
    }
  }
  return true;
}

double ClapInstance::paramValue(std::uint32_t id) const {
  double plain = 0.0;
  bool ok = false;
  if (paramsExt_ != nullptr) {
    call([&] { ok = paramsExt_->get_value(plugin_, id, &plain); });
  }
  return ok ? toNormalized(id, plain) : 0.0;
}

std::string ClapInstance::paramText(std::uint32_t id, double value) const {
  std::string out;
  if (paramsExt_ != nullptr) {
    char buffer[256] = {};
    call([&] {
      if (paramsExt_->value_to_text(plugin_, id, toPlain(id, value), buffer, sizeof(buffer))) {
        buffer[sizeof(buffer) - 1] = '\0';
        out = buffer;
      }
    });
  }
  return out;
}

void ClapInstance::flushOnMainThread() {
  // Sem ativação, flush() roda na thread da interface: aplica as mudanças da
  // fila e lê o que o plugin devolver.
  if (paramsExt_ == nullptr || prepared_) {
    return;
  }
  inCount_ = 0;
  outCount_ = 0;
  if (inItems_.empty()) {
    inItems_.assign(kUiQueueCapacity, EventStorage{});
    inKeys_.assign(kUiQueueCapacity, 0);
    outItems_.assign(kEventCapacity, EventStorage{});
  }
  UiChange change;
  while (toAudio_.tryPop(change)) {
    EventStorage e{};
    e.param.header.size = sizeof(clap_event_param_value_t);
    e.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e.param.header.type = CLAP_EVENT_PARAM_VALUE;
    e.param.param_id = change.id;
    e.param.cookie = cookie(change.id);
    e.param.note_id = -1;
    e.param.port_index = -1;
    e.param.channel = -1;
    e.param.key = -1;
    e.param.value = change.plain;
    addInput(e);
  }
  call([&] { paramsExt_->flush(plugin_, &inEvents_, &outEvents_); });
  readOutputs(nullptr);
}

void ClapInstance::setParam(std::uint32_t id, double value) {
  value = std::clamp(value, 0.0, 1.0);
  noteEdit(id);
  if (!toAudio_.tryPush({id, toPlain(id, value)})) {
    log::code(log::kCodeQueueFull, id, 2);
  }
  if (!prepared_) {
    flushOnMainThread();
  }
}

void ClapInstance::serviceCallbacks() {
  if (crashed() || plugin_ == nullptr) {
    return;
  }
  if (callbackRequested_.exchange(false)) {
    call([&] { plugin_->on_main_thread(plugin_); });
  }
  if (flushRequested_.exchange(false) && !prepared_) {
    flushOnMainThread();
  }
  const std::uint64_t resize = pendingResize_.exchange(0);
  if (resize != 0 && editorOpen_ && listener_ != nullptr) {
    inResizeRequest_ = true;
    listener_->editorResizeRequested(
        {static_cast<int>(resize >> 32), static_cast<int>(resize & 0xFFFFFFFFu)});
    inResizeRequest_ = false;
  }
}

bool ClapInstance::idle() {
  if (crashed()) {
    return false;
  }
  bool changed = false;
  serviceCallbacks();
  if (paramsRescan_.exchange(false)) {
    changed = true;
    if (!prepared_) {
      call([&] { readParams(); });
    }
    if (listener_ != nullptr) {
      listener_->parametersChanged();
    }
  }
  if (portsRescan_.exchange(false)) {
    changed = true;
    if (listener_ != nullptr) {
      listener_->busesChanged();
    }
  }
  if (restartRequested_.exchange(false)) {
    changed = true;
    // Desativar e ativar de novo: o mesmo caminho de uma mudança de latência.
    if (listener_ != nullptr) {
      listener_->latencyChanged();
    }
  }
  return changed;
}

// --- Estado --------------------------------------------------------------------

std::vector<std::uint8_t> ClapInstance::saveState() {
  std::vector<std::uint8_t> out;
  if (stateExt_ == nullptr) {
    return out;
  }
  std::vector<std::uint8_t> body;
  clap_ostream_t stream{};
  stream.ctx = &body;
  stream.write = [](const clap_ostream_t* s, const void* buffer, uint64_t size) -> int64_t {
    auto* v = static_cast<std::vector<std::uint8_t>*>(s->ctx);
    const auto* p = static_cast<const std::uint8_t*>(buffer);
    try {
      v->insert(v->end(), p, p + size);
    } catch (...) {
      return -1;
    }
    return static_cast<int64_t>(size);
  };
  bool ok = false;
  if (!call([&] { ok = stateExt_->save(plugin_, &stream); }) || !ok) {
    return out;
  }
  auto put32 = [&](std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
      out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
  };
  put32(kStateMagic);
  put32(kStateVersion);
  put32(static_cast<std::uint32_t>(body.size()));
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

bool ClapInstance::loadState(std::span<const std::uint8_t> state) {
  if (stateExt_ == nullptr || state.size() < 12) {
    return false;
  }
  auto get32 = [&](std::size_t pos) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      v |= static_cast<std::uint32_t>(state[pos + i]) << (8 * i);
    }
    return v;
  };
  const std::uint32_t size = get32(8);
  if (get32(0) != kStateMagic || get32(4) != kStateVersion ||
      12 + static_cast<std::size_t>(size) > state.size()) {
    return false;
  }
  struct Reader {
    const std::uint8_t* data;
    std::size_t size;
    std::size_t pos;
  } reader{state.data() + 12, size, 0};
  clap_istream_t stream{};
  stream.ctx = &reader;
  stream.read = [](const clap_istream_t* s, void* buffer, uint64_t size) -> int64_t {
    auto* r = static_cast<Reader*>(s->ctx);
    const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(size), r->size - r->pos);
    std::memcpy(buffer, r->data + r->pos, n);
    r->pos += n;
    return static_cast<int64_t>(n);
  };
  bool ok = false;
  return call([&] { ok = stateExt_->load(plugin_, &stream); }) && ok;
}

// --- Latência e cauda ----------------------------------------------------------

std::uint32_t ClapInstance::latencySamples() const {
  std::uint32_t v = 0;
  if (latencyExt_ != nullptr) {
    call([&] { v = latencyExt_->get(plugin_); });
  }
  return v;
}

std::uint32_t ClapInstance::tailSamples() const {
  std::uint32_t v = 0;
  if (tailExt_ != nullptr) {
    call([&] { v = tailExt_->get(plugin_); });
  }
  // INT32_MAX ou mais = cauda infinita: quem chamar trata como "nunca suspender".
  return v >= 0x7FFFFFFFu ? 0xFFFFFFFFu : v;
}

// --- Editor --------------------------------------------------------------------

bool ClapInstance::openEditor(void* parentWindow, float contentScale) {
  if (editorOpen_) {
    return true;
  }
  if (!hasEditor_ || guiExt_ == nullptr) {
    return false;
  }
  bool created = false;
  bool ok = false;
  call([&] {
    created = guiExt_->create(plugin_, CLAP_WINDOW_API_WIN32, false);
    if (!created) {
      return;
    }
    guiExt_->set_scale(plugin_, contentScale);
    clap_window_t window{};
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = parentWindow;
    ok = guiExt_->set_parent(plugin_, &window);
    if (ok) {
      editorResizable_ = guiExt_->can_resize(plugin_);
      guiExt_->show(plugin_);
    }
  });
  if (!ok) {
    if (created && !crashed()) {
      call([&] { guiExt_->destroy(plugin_); });
    }
    return false;
  }
  editorOpen_ = true;
  return true;
}

void ClapInstance::closeEditor() {
  if (!editorOpen_ || crashed()) {
    return;
  }
  editorOpen_ = false;
  call([&] {
    guiExt_->hide(plugin_);
    guiExt_->destroy(plugin_);
  });
}

EditorSize ClapInstance::editorSize() const {
  EditorSize size;
  if (editorOpen_) {
    call([&] {
      std::uint32_t w = 0;
      std::uint32_t h = 0;
      if (guiExt_->get_size(plugin_, &w, &h)) {
        size = {static_cast<int>(w), static_cast<int>(h)};
      }
    });
  }
  return size;
}

bool ClapInstance::editorResizable() const {
  return editorOpen_ && editorResizable_;
}

EditorSize ClapInstance::constrainEditorSize(EditorSize proposed) {
  if (!editorOpen_) {
    return proposed;
  }
  if (!editorResizable_) {
    return editorSize();  // set_size e adjust_size só valem em editor redimensionável
  }
  call([&] {
    auto w = static_cast<std::uint32_t>(std::max(proposed.width, 1));
    auto h = static_cast<std::uint32_t>(std::max(proposed.height, 1));
    if (guiExt_->adjust_size(plugin_, &w, &h)) {
      proposed = {static_cast<int>(w), static_cast<int>(h)};
    }
  });
  return proposed;
}

void ClapInstance::setEditorSize(EditorSize size) {
  if (!editorOpen_ || !editorResizable_ || inResizeRequest_ || size.width <= 0 ||
      size.height <= 0) {
    return;
  }
  call([&] {
    guiExt_->set_size(plugin_, static_cast<std::uint32_t>(size.width),
                      static_cast<std::uint32_t>(size.height));
  });
}

void ClapInstance::setEditorScale(float contentScale) {
  if (!editorOpen_) {
    return;
  }
  call([&] { guiExt_->set_scale(plugin_, contentScale); });
}

// --- Fábrica ---------------------------------------------------------------------

PluginDescription describe(const clap_plugin_descriptor_t* d, const std::string& path) {
  PluginDescription out;
  out.format = PluginFormat::Clap;
  out.id = text(d->id);
  out.name = text(d->name);
  out.vendor = text(d->vendor);
  out.version = text(d->version);
  out.path = path;
  if (d->features != nullptr) {
    for (const char* const* f = d->features; *f != nullptr; ++f) {
      if (!out.category.empty()) {
        out.category += '|';
      }
      out.category += *f;
      if (std::strcmp(*f, CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) {
        out.isInstrument = true;
      }
    }
  }
  return out;
}

}  // namespace

std::unique_ptr<IPluginInstance> createInstance(const PluginDescription& description,
                                                std::string* error) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  std::shared_ptr<Module> module = loadModule(description.path, error);
  if (!module) {
    return nullptr;
  }
  auto instance = std::make_unique<ClapInstance>(description, module);
  if (!instance->init(error)) {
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
  std::shared_ptr<Module> module = loadModule(path, error, &code);
  if (!module) {
    return code != 0 ? crashed("Ao carregar o módulo") : false;
  }
  std::vector<PluginDescription> list;
  if (!guarded(
          [&] {
            const std::uint32_t count = module->factory->get_plugin_count(module->factory);
            for (std::uint32_t i = 0; i < count; ++i) {
              const clap_plugin_descriptor_t* d =
                  module->factory->get_plugin_descriptor(module->factory, i);
              if (d != nullptr && d->id != nullptr) {
                list.push_back(describe(d, path));
              }
            }
          },
          &code)) {
    module->keepLoaded = true;
    return crashed("Ao ler a fábrica");
  }
  for (PluginDescription& d : list) {
    if (instantiate) {
      std::string err;
      ClapInstance inst(d, module);
      const bool ok = inst.init(&err);
      if (inst.crashed()) {
        code = inst.crashCode();
        return crashed(d.name + ": ao criar o plugin");
      }
      if (!ok) {
        *error = d.name + ": " + err;
        return false;
      }
      d = inst.description();
    }
    out.push_back(std::move(d));
  }
  if (out.empty()) {
    *error = "Nenhum plugin CLAP no módulo";
    return false;
  }
  return true;
}

}  // namespace naar::plugins::clap
