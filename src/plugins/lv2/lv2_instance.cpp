// Host LV2 (etapa 9, seção 6), via lilv.
//
// - Mundo: um LilvWorld por processo, que carrega só os pacotes pedidos
//   (lilv_world_load_bundle), nunca o LV2_PATH inteiro. lilv não é seguro
//   entre threads: toda chamada passa pela mesma trava, fora da thread de
//   áudio. O mapa de URIDs é do processo inteiro e tem trava própria.
// - Portas: áudio e CV viram buffers do host; controle de entrada vira
//   parâmetro (id = índice da porta), controle de saída vira parâmetro só de
//   leitura; a primeira porta de átomos de entrada recebe o MIDI e a posição
//   (time:Position) numa sequência montada com o forge do LV2.
// - Precisão de amostra: o LV2 lê o controle uma vez por run(). Uma mudança
//   de parâmetro no meio do bloco corta o bloco ali (boundedBlockLength).
// - Taxa e bloco máximo ficam presos no instantiate(): mudar a taxa (ou passar
//   do bloco máximo) recria a instância, levando o estado junto.
// - Estado: lilv_state (valores das portas e state:interface) em Turtle, com
//   um cabeçalho do NAAR. restore() não roda junto com run(): o áudio pula o
//   bloco enquanto o estado entra.
// - Interface: só a do tipo ui:WindowsUI, filha da janela do NAAR (ui:parent).
//   Sem ela, o NAAR mostra o editor genérico de parâmetros.
// - Toda chamada para dentro do plugin passa por callGuarded(): uma falha
//   marca a instância e ela deixa de ser chamada (e não é mais liberada).

#include "plugins/lv2/lv2_instance.h"

#include <windows.h>
#include <delayimp.h>

#include <lilv/lilv.h>
#include <lv2/atom/atom.h>
#include <lv2/atom/forge.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/data-access/data-access.h>
#include <lv2/instance-access/instance-access.h>
#include <lv2/log/log.h>
#include <lv2/midi/midi.h>
#include <lv2/options/options.h>
#include <lv2/parameters/parameters.h>
#include <lv2/port-props/port-props.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/ui/ui.h>
#include <lv2/urid/urid.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <set>
#include <unordered_map>

#include "core/log.h"
#include "core/log_codes.h"
#include "core/spsc_queue.h"
#include "plugins/guarded_call.h"

namespace naar::plugins::lv2 {

namespace {

constexpr int kUiQueueCapacity = 4096;
constexpr std::uint32_t kAtomCapacity = 64 * 1024;  // bytes por porta de átomos
constexpr int kDefaultMaxBlock = 4096;
constexpr int kMaxCuts = 64;                       // cortes de bloco por mudança de parâmetro
constexpr int kMaxEvents = 2048;                   // eventos de entrada ordenados por bloco
constexpr std::uint32_t kStateMagic = 0x32564C4E;  // "NLV2"
constexpr std::uint32_t kStateVersion = 1;
constexpr const char* kStateUri = "urn:naar:lv2-state";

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

std::string text(const LilvNode* n) {
  const char* s = n != nullptr ? lilv_node_as_string(n) : nullptr;
  return s != nullptr ? std::string(s) : std::string();
}

struct NodeFree {
  void operator()(LilvNode* n) const noexcept { lilv_node_free(n); }
};
using Node = std::unique_ptr<LilvNode, NodeFree>;

struct NodesFree {
  void operator()(LilvNodes* n) const noexcept { lilv_nodes_free(n); }
};
using Nodes = std::unique_ptr<LilvNodes, NodesFree>;

struct StateFree {
  void operator()(LilvState* s) const noexcept { lilv_state_free(s); }
};
using State = std::unique_ptr<LilvState, StateFree>;

// Caminho de um URI file:// (lilv devolve UTF-8; alocado por lilv).
std::string uriPath(const char* uri) {
  if (uri == nullptr) {
    return {};
  }
  char* path = lilv_file_uri_parse(uri, nullptr);
  std::string out = path != nullptr ? std::string(path) : std::string();
  lilv_free(path);
  return out;
}

// --- URIDs: um mapa por processo ---------------------------------------------

class UridMap {
 public:
  UridMap() {
    map_.handle = this;
    map_.map = [](LV2_URID_Map_Handle h, const char* uri) {
      return static_cast<UridMap*>(h)->map(uri);
    };
    unmap_.handle = this;
    unmap_.unmap = [](LV2_URID_Unmap_Handle h, LV2_URID id) {
      return static_cast<UridMap*>(h)->unmap(id);
    };
  }

  LV2_URID map(const char* uri) {
    if (uri == nullptr) {
      return 0;
    }
    std::lock_guard lock(mutex_);
    const auto it = ids_.find(uri);
    if (it != ids_.end()) {
      return it->second;
    }
    names_.emplace_back(uri);
    const auto id = static_cast<LV2_URID>(names_.size());
    ids_.emplace(names_.back(), id);
    return id;
  }
  const char* unmap(LV2_URID id) {
    std::lock_guard lock(mutex_);
    return id >= 1 && id <= names_.size() ? names_[id - 1].c_str() : nullptr;
  }

  LV2_URID_Map* mapFeature() { return &map_; }
  LV2_URID_Unmap* unmapFeature() { return &unmap_; }

 private:
  std::mutex mutex_;
  std::unordered_map<std::string, LV2_URID> ids_;
  std::deque<std::string> names_;  // ponteiros estáveis para unmap()
  LV2_URID_Map map_{};
  LV2_URID_Unmap unmap_{};
};

struct Urids {
  LV2_URID atomSequence = 0;
  LV2_URID atomChunk = 0;
  LV2_URID atomFloat = 0;
  LV2_URID atomInt = 0;
  LV2_URID midiEvent = 0;
  LV2_URID timePosition = 0;
  LV2_URID timeFrame = 0;
  LV2_URID timeSpeed = 0;
  LV2_URID timeBar = 0;
  LV2_URID timeBarBeat = 0;
  LV2_URID timeBeat = 0;
  LV2_URID timeBeatUnit = 0;
  LV2_URID timeBeatsPerBar = 0;
  LV2_URID timeBeatsPerMinute = 0;
  LV2_URID sampleRate = 0;
  LV2_URID maxBlock = 0;
  LV2_URID nominalBlock = 0;
  LV2_URID sequenceSize = 0;
  LV2_URID scaleFactor = 0;
};

// --- Mundo lilv ----------------------------------------------------------------

struct World {
  World() {
    world = lilv_world_new();
    const auto uri = [&](const char* u) { return lilv_new_uri(world, u); };
    audioPort = uri(LV2_CORE__AudioPort);
    controlPort = uri(LV2_CORE__ControlPort);
    cvPort = uri(LV2_CORE__CVPort);
    atomPort = uri(LV2_ATOM__AtomPort);
    inputPort = uri(LV2_CORE__InputPort);
    outputPort = uri(LV2_CORE__OutputPort);
    midiEvent = uri(LV2_MIDI__MidiEvent);
    timePosition = uri(LV2_TIME__Position);
    connectionOptional = uri(LV2_CORE__connectionOptional);
    toggled = uri(LV2_CORE__toggled);
    integer = uri(LV2_CORE__integer);
    enumeration = uri(LV2_CORE__enumeration);
    logarithmic = uri(LV2_PORT_PROPS__logarithmic);
    sampleRate = uri(LV2_CORE__sampleRate);
    freeWheeling = uri(LV2_CORE__freeWheeling);
    instrumentPlugin = uri(LV2_CORE__InstrumentPlugin);
    windowsUi = uri(LV2_UI__WindowsUI);
    rdfType = uri("http://www.w3.org/1999/02/22-rdf-syntax-ns#type");
    minorVersion = uri(LV2_CORE__minorVersion);
    microVersion = uri(LV2_CORE__microVersion);
    loadDefaultState = uri(LV2_STATE__loadDefaultState);

    LV2_URID_Map* m = urids.mapFeature();
    const auto id = [&](const char* u) { return m->map(m->handle, u); };
    u.atomSequence = id(LV2_ATOM__Sequence);
    u.atomChunk = id(LV2_ATOM__Chunk);
    u.atomFloat = id(LV2_ATOM__Float);
    u.atomInt = id(LV2_ATOM__Int);
    u.midiEvent = id(LV2_MIDI__MidiEvent);
    u.timePosition = id(LV2_TIME__Position);
    u.timeFrame = id(LV2_TIME__frame);
    u.timeSpeed = id(LV2_TIME__speed);
    u.timeBar = id(LV2_TIME__bar);
    u.timeBarBeat = id(LV2_TIME__barBeat);
    u.timeBeat = id(LV2_TIME__beat);
    u.timeBeatUnit = id(LV2_TIME__beatUnit);
    u.timeBeatsPerBar = id(LV2_TIME__beatsPerBar);
    u.timeBeatsPerMinute = id(LV2_TIME__beatsPerMinute);
    u.sampleRate = id(LV2_PARAMETERS__sampleRate);
    u.maxBlock = id(LV2_BUF_SIZE__maxBlockLength);
    u.nominalBlock = id(LV2_BUF_SIZE__nominalBlockLength);
    u.sequenceSize = id(LV2_BUF_SIZE__sequenceSize);
    u.scaleFactor = id(LV2_UI__scaleFactor);
  }

  // Carrega o pacote (uma vez) e devolve o URI dele, ou vazio com *error.
  std::string loadBundle(const std::string& path, std::string* error) {
    std::string dir = path;
    std::replace(dir.begin(), dir.end(), '\\', '/');
    if (dir.empty() || dir.back() != '/') {
      dir += '/';
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(widen(dir + "manifest.ttl"), ec)) {
      *error = "Pacote LV2 sem manifest.ttl";
      return {};
    }
    Node node(lilv_new_file_uri(world, nullptr, dir.c_str()));
    if (!node) {
      *error = "Caminho do pacote LV2 inválido";
      return {};
    }
    std::string uri = text(node.get());
    if (bundles.insert(uri).second) {
      lilv_world_load_bundle(world, node.get());
    }
    return uri;
  }

  LilvWorld* world = nullptr;
  std::recursive_mutex mutex;
  std::set<std::string> bundles;
  UridMap urids;
  Urids u;
  LilvNode* audioPort = nullptr;
  LilvNode* controlPort = nullptr;
  LilvNode* cvPort = nullptr;
  LilvNode* atomPort = nullptr;
  LilvNode* inputPort = nullptr;
  LilvNode* outputPort = nullptr;
  LilvNode* midiEvent = nullptr;
  LilvNode* timePosition = nullptr;
  LilvNode* connectionOptional = nullptr;
  LilvNode* toggled = nullptr;
  LilvNode* integer = nullptr;
  LilvNode* enumeration = nullptr;
  LilvNode* logarithmic = nullptr;
  LilvNode* sampleRate = nullptr;
  LilvNode* freeWheeling = nullptr;
  LilvNode* instrumentPlugin = nullptr;
  LilvNode* windowsUi = nullptr;
  LilvNode* rdfType = nullptr;
  LilvNode* minorVersion = nullptr;
  LilvNode* microVersion = nullptr;
  LilvNode* loadDefaultState = nullptr;
};

// O lilv está na naar-lilv.dll, com carga adiada: ela tem de existir antes da
// primeira chamada, senão a carga adiada derruba o processo.
bool lilvLoaded(std::string* error) {
  static const bool loaded = SUCCEEDED(__HrLoadAllImportsForDll("naar-lilv.dll"));
  if (!loaded) {
    *error = "naar-lilv.dll não foi encontrada ao lado do programa: o LV2 não abre";
  }
  return loaded;
}

// Nunca liberado: instâncias e módulos podem viver até o fim do processo.
World& world() {
  static auto* w = new World();
  return *w;
}

// Recursos do host que um plugin pode exigir (lv2:requiredFeature).
bool supportedFeature(const std::string& uri) {
  static const std::set<std::string> kSupported = {LV2_URID__map,
                                                   LV2_URID__unmap,
                                                   LV2_OPTIONS__options,
                                                   LV2_BUF_SIZE__boundedBlockLength,
                                                   LV2_LOG__log,
                                                   LV2_CORE__hardRTCapable,
                                                   LV2_CORE__inPlaceBroken,
                                                   LV2_CORE__isLive,
                                                   LV2_STATE__loadDefaultState,
                                                   LV2_STATE__threadSafeRestore};
  return kSupported.count(uri) != 0;
}

std::vector<std::string> missingFeatures(const LilvPlugin* p) {
  std::vector<std::string> out;
  const Nodes required(lilv_plugin_get_required_features(p));
  LILV_FOREACH(nodes, i, required.get()) {
    const std::string uri = text(lilv_nodes_get(required.get(), i));
    if (!supportedFeature(uri)) {
      out.push_back(uri);
    }
  }
  return out;
}

// Registro do plugin (o host não guarda o que o plugin escreve).
// NOLINTNEXTLINE(cert-dcl50-cpp): assinatura C variádica do LV2_Log_Log
int logPrintf(LV2_Log_Handle /*handle*/, LV2_URID /*type*/, const char* /*fmt*/, ...) {
  return 0;
}
int logVprintf(LV2_Log_Handle /*handle*/, LV2_URID /*type*/, const char* /*fmt*/, va_list /*ap*/) {
  return 0;
}

std::uint8_t to7(float v) {
  return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 127.0f));
}

// MIDI de um evento do NAAR; 0 = sem equivalente (expressão por nota, modulação).
int midiBytes(const PluginEvent& ev, std::uint8_t* out) {
  std::uint8_t status = 0;
  std::uint8_t d1 = static_cast<std::uint8_t>(ev.data1 & 0x7F);
  std::uint8_t d2 = 0;
  int size = 3;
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
      const auto bend = static_cast<int>(std::lround(std::clamp(ev.value, 0.0f, 1.0f) * 16383.0f));
      d1 = static_cast<std::uint8_t>(bend & 0x7F);
      d2 = static_cast<std::uint8_t>((bend >> 7) & 0x7F);
      break;
    }
    case PluginEvent::Type::ChannelPressure:
      status = 0xD0;
      d1 = to7(ev.value);
      size = 2;
      break;
    case PluginEvent::Type::PolyPressure:
      status = 0xA0;
      d2 = to7(ev.value);
      break;
    case PluginEvent::Type::NoteExpression:
    case PluginEvent::Type::ParamMod:
      return 0;
  }
  out[0] = static_cast<std::uint8_t>(status | (ev.channel & 0x0F));
  out[1] = d1;
  out[2] = d2;
  return size;
}

// --- Instância -----------------------------------------------------------------

enum class PortKind : std::uint8_t {
  AudioIn,
  AudioOut,
  ControlIn,
  ControlOut,
  AtomIn,
  AtomOut,
  CvIn,
  CvOut,
  Unused,  // opcional e de tipo desconhecido: fica desconectada
};

struct Port {
  PortKind kind = PortKind::Unused;
  std::string symbol;
  std::string name;
  float min = 0.0f;
  float max = 1.0f;
  float def = 0.0f;
  bool toggled = false;
  bool integer = false;
  bool logarithmic = false;
  bool hidden = false;        // latência e roda livre: o host cuida
  bool rateRelative = false;  // lv2:sampleRate: faixa em frações da taxa
  std::vector<std::pair<float, std::string>> scale;
  int buffer = -1;  // índice no vetor de buffers do tipo
};

struct UiChange {
  std::uint32_t port = 0;
  float plain = 0.0f;
};

class Lv2Instance final : public IPluginInstance {
 public:
  Lv2Instance(PluginDescription description, const LilvPlugin* plugin)
      : desc_(std::move(description)), plugin_(plugin) {
    log_.handle = this;
    log_.printf = &logPrintf;
    log_.vprintf = &logVprintf;
  }
  ~Lv2Instance() override;
  Lv2Instance(const Lv2Instance&) = delete;
  Lv2Instance& operator=(const Lv2Instance&) = delete;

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
  bool idle() override;

  std::vector<std::uint8_t> saveState() override;
  bool loadState(std::span<const std::uint8_t> state) override;

  std::uint32_t latencySamples() const override { return latency_.load(std::memory_order_relaxed); }
  std::uint32_t tailSamples() const override { return 0; }

  bool hasEditor() const override { return !uiUri_.empty(); }
  bool openEditor(void* parentWindow, float contentScale) override;
  void closeEditor() override;
  bool editorOpen() const override { return ui_.handle != nullptr; }
  EditorSize editorSize() const override;
  bool editorResizable() const override { return editorOpen() && ui_.resize != nullptr; }
  EditorSize constrainEditorSize(EditorSize proposed) override {
    return editorResizable() ? proposed : editorSize();
  }
  void setEditorSize(EditorSize size) override;
  void setEditorScale(float /*contentScale*/) override {}

  bool crashed() const override { return crashed_.load(std::memory_order_relaxed); }
  std::uint32_t crashCode() const override { return crashCode_.load(std::memory_order_relaxed); }

 private:
  struct Ui {
    HMODULE library = nullptr;
    const LV2UI_Descriptor* descriptor = nullptr;
    LV2UI_Handle handle = nullptr;
    HWND widget = nullptr;
    const LV2UI_Idle_Interface* idle = nullptr;
    const LV2UI_Resize* resize = nullptr;
    std::vector<float> sent;  // último valor mandado a cada porta de controle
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
    crashCode_.store(code, std::memory_order_relaxed);
    crashed_.store(true, std::memory_order_relaxed);
    log::code(log::kCodePluginCrashed, code, 0);
    return false;
  }

  bool readPorts(std::string* error);
  bool instantiate(double sampleRate, int maxBlock);
  void connectFixedPorts();
  void allocateBuffers();
  bool activate();
  void probeLatency();
  void resetAtoms(bool emptyInputs) noexcept;
  void writeEvents(const ProcessBlock& block, int start, int end, bool sendTime) noexcept;
  void zeroOutputs(ProcessBlock& block, int frames) noexcept;
  bool isControlIn(std::uint32_t port) const {
    return port < ports_.size() && ports_[port].kind == PortKind::ControlIn;
  }
  bool isControl(std::uint32_t port) const {
    return port < ports_.size() &&
           (ports_[port].kind == PortKind::ControlIn || ports_[port].kind == PortKind::ControlOut);
  }
  double toNormalized(std::uint32_t port, float plain) const noexcept;
  float toPlain(std::uint32_t port, double normalized) const noexcept;
  void setPlain(std::uint32_t port, float plain);
  void noteEdit(std::uint32_t id) noexcept {
    const std::uint64_t serial = (lastEdit_.load(std::memory_order_relaxed) >> 32) + 1;
    lastEdit_.store(serial << 32 | id, std::memory_order_relaxed);
  }
  void enterRestore() noexcept;
  void leaveRestore() noexcept { restoring_.store(false, std::memory_order_seq_cst); }

  static void uiWrite(LV2UI_Controller controller, std::uint32_t port, std::uint32_t size,
                      std::uint32_t format, const void* buffer);
  static int uiResize(LV2UI_Feature_Handle handle, int width, int height);
  static const void* getPortValue(const char* symbol, void* user, std::uint32_t* size,
                                  std::uint32_t* type);
  static void setPortValue(const char* symbol, void* user, const void* value, std::uint32_t size,
                           std::uint32_t type);

  PluginDescription desc_;
  const LilvPlugin* plugin_ = nullptr;
  World* world_ = &world();  // pronto antes da thread de áudio
  LilvInstance* instance_ = nullptr;
  IPluginListener* listener_ = nullptr;

  // Recursos passados ao plugin; os valores das opções vivem aqui.
  LV2_Log_Log log_{};
  float optSampleRate_ = 48000.0f;
  std::int32_t optMaxBlock_ = kDefaultMaxBlock;
  std::int32_t optSequenceSize_ = static_cast<std::int32_t>(kAtomCapacity);
  std::array<LV2_Options_Option, 5> options_{};
  LV2_Feature mapFeature_{};
  LV2_Feature unmapFeature_{};
  LV2_Feature optionsFeature_{};
  LV2_Feature boundedFeature_{};
  LV2_Feature logFeature_{};
  std::array<const LV2_Feature*, 6> features_{};

  std::vector<Port> ports_;
  std::vector<ParamInfo> params_;
  std::unordered_map<std::string, std::uint32_t> bySymbol_;
  BusLayout layout_;
  std::vector<std::uint32_t> audioIn_;  // portas, na ordem
  std::vector<std::uint32_t> audioOut_;
  std::vector<std::uint32_t> atomIn_;
  std::vector<std::uint32_t> atomOut_;
  std::vector<std::uint32_t> cvIn_;
  std::vector<std::uint32_t> cvOut_;
  int eventPort_ = -1;           // porta de átomos que recebe MIDI e posição
  std::size_t eventBuffer_ = 0;  // o buffer dela em atomBuffers_
  bool eventMidi_ = false;
  bool eventTime_ = false;
  int latencyPort_ = -1;
  int freeWheelPort_ = -1;

  // Valores das portas de controle (ligados às portas; da thread de áudio
  // depois do prepare) e o espelho para a interface.
  std::vector<float> controls_;
  std::unique_ptr<std::atomic<float>[]> shown_;
  float stateScratch_ = 0.0f;

  double instanceRate_ = 0.0;
  int instanceMaxBlock_ = 0;
  bool prepared_ = false;
  int maxBlock_ = 0;
  std::vector<std::vector<float>> audioBuffers_;         // entradas, saídas e CV, por porta
  std::vector<std::vector<std::uint64_t>> atomBuffers_;  // alinhados a 8 bytes
  LV2_Atom_Forge forge_{};

  std::array<int, kMaxCuts + 2> cuts_{};
  std::vector<std::uint32_t> eventOrder_;
  bool transportKnown_ = false;
  bool lastPlaying_ = false;
  double lastTempo_ = 0.0;
  int lastNum_ = 0;
  int lastDen_ = 0;
  std::int64_t expectedSample_ = 0;

  SpscQueue<UiChange, kUiQueueCapacity> toAudio_;
  std::atomic<std::uint64_t> lastEdit_{0};
  std::atomic<std::uint32_t> latency_{0};
  std::atomic<bool> latencyChanged_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> restoring_{false};

  std::string uiUri_;
  std::string uiBinary_;
  std::string uiBundle_;
  Ui ui_;
  LV2UI_Resize hostResize_{};
  LV2_Extension_Data_Feature dataAccess_{};
  EditorSize requestedSize_;
  bool inResizeRequest_ = false;

  mutable std::atomic<bool> crashed_{false};
  mutable std::atomic<std::uint32_t> crashCode_{0};
};

Lv2Instance::~Lv2Instance() {
  try {
    closeEditor();
    release();
    if (instance_ == nullptr) {
      return;
    }
    if (crashed()) {
      // Nada do plugin é chamado nem liberado depois de uma falha: a DLL fica.
      log::warn("Plugin LV2 \"{}\" ficou em quarentena após falha (0x{:08X})", desc_.name,
                crashCode());
      return;
    }
    call([&] { lilv_instance_free(instance_); });
  } catch (...) {
    // Sem memória para o registro: a instância fica carregada de propósito.
    crashed_.store(true, std::memory_order_relaxed);
  }
}

bool Lv2Instance::readPorts(std::string* error) {
  World& w = world();
  const std::uint32_t count = lilv_plugin_get_num_ports(plugin_);
  ports_.assign(count, Port{});
  std::vector<float> mins(count);
  std::vector<float> maxs(count);
  std::vector<float> defs(count);
  lilv_plugin_get_port_ranges_float(plugin_, mins.data(), maxs.data(), defs.data());
  const LilvPort* latency =
      lilv_plugin_has_latency(plugin_)
          ? lilv_plugin_get_port_by_index(plugin_, lilv_plugin_get_latency_port_index(plugin_))
          : nullptr;
  const LilvPort* freeWheel =
      lilv_plugin_get_port_by_designation(plugin_, w.inputPort, w.freeWheeling);
  for (std::uint32_t i = 0; i < count; ++i) {
    const LilvPort* lp = lilv_plugin_get_port_by_index(plugin_, i);
    Port& p = ports_[i];
    p.symbol = text(lilv_port_get_symbol(plugin_, lp));
    const Node name(lilv_port_get_name(plugin_, lp));
    p.name = name ? text(name.get()) : p.symbol;
    const bool input = lilv_port_is_a(plugin_, lp, w.inputPort);
    const bool output = lilv_port_is_a(plugin_, lp, w.outputPort);
    if (lilv_port_is_a(plugin_, lp, w.audioPort)) {
      p.kind = input ? PortKind::AudioIn : PortKind::AudioOut;
    } else if (lilv_port_is_a(plugin_, lp, w.controlPort)) {
      p.kind = input ? PortKind::ControlIn : PortKind::ControlOut;
    } else if (lilv_port_is_a(plugin_, lp, w.atomPort)) {
      p.kind = input ? PortKind::AtomIn : PortKind::AtomOut;
    } else if (lilv_port_is_a(plugin_, lp, w.cvPort)) {
      p.kind = input ? PortKind::CvIn : PortKind::CvOut;
    } else if (lilv_port_has_property(plugin_, lp, w.connectionOptional)) {
      p.kind = PortKind::Unused;
    } else {
      *error =
          std::format("A porta \"{}\" do plugin LV2 é de um tipo que o NAAR não conhece", p.symbol);
      return false;
    }
    if (!input && !output && p.kind != PortKind::Unused) {
      *error = std::format("A porta \"{}\" do plugin LV2 não é de entrada nem de saída", p.symbol);
      return false;
    }
    bySymbol_[p.symbol] = i;
    if (p.kind != PortKind::ControlIn && p.kind != PortKind::ControlOut) {
      continue;
    }
    p.toggled = lilv_port_has_property(plugin_, lp, w.toggled);
    p.integer = lilv_port_has_property(plugin_, lp, w.integer) ||
                lilv_port_has_property(plugin_, lp, w.enumeration);
    p.logarithmic = lilv_port_has_property(plugin_, lp, w.logarithmic);
    p.rateRelative = lilv_port_has_property(plugin_, lp, w.sampleRate);
    const float scale = p.rateRelative ? optSampleRate_ : 1.0f;
    p.min = std::isnan(mins[i]) ? 0.0f : mins[i] * scale;
    p.max = std::isnan(maxs[i]) ? (p.toggled ? 1.0f : p.min + 1.0f) : maxs[i] * scale;
    if (!(p.max > p.min)) {
      p.max = p.min + 1.0f;
    }
    p.def = std::isnan(defs[i]) ? p.min : std::clamp(defs[i] * scale, p.min, p.max);
    if (LilvScalePoints* points = lilv_port_get_scale_points(plugin_, lp)) {
      LILV_FOREACH(scale_points, s, points) {
        const LilvScalePoint* sp = lilv_scale_points_get(points, s);
        p.scale.emplace_back(lilv_node_as_float(lilv_scale_point_get_value(sp)),
                             text(lilv_scale_point_get_label(sp)));
      }
      lilv_scale_points_free(points);
    }
    p.hidden = lp == latency || lp == freeWheel;
    if (lp == latency) {
      latencyPort_ = static_cast<int>(i);
    }
    if (lp == freeWheel) {
      freeWheelPort_ = static_cast<int>(i);
    }
  }

  controls_.assign(count, 0.0f);
  shown_ = std::make_unique<std::atomic<float>[]>(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    Port& p = ports_[i];
    switch (p.kind) {
      case PortKind::AudioIn:
        audioIn_.push_back(i);
        break;
      case PortKind::AudioOut:
        audioOut_.push_back(i);
        break;
      case PortKind::AtomIn: {
        const LilvPort* lp = lilv_plugin_get_port_by_index(plugin_, i);
        const bool midi = lilv_port_supports_event(plugin_, lp, w.midiEvent);
        const bool time = lilv_port_supports_event(plugin_, lp, w.timePosition);
        if (eventPort_ < 0 && (midi || time)) {
          eventPort_ = static_cast<int>(i);
          eventBuffer_ = atomIn_.size();
          eventMidi_ = midi;
          eventTime_ = time;
        }
        atomIn_.push_back(i);
        break;
      }
      case PortKind::AtomOut:
        atomOut_.push_back(i);
        break;
      case PortKind::CvIn:
        cvIn_.push_back(i);
        break;
      case PortKind::CvOut:
        cvOut_.push_back(i);
        break;
      case PortKind::ControlIn:
      case PortKind::ControlOut: {
        controls_[i] = p.def;
        shown_[i].store(p.def, std::memory_order_relaxed);
        if (p.hidden) {
          break;
        }
        ParamInfo info;
        info.id = i;
        info.name = p.name;
        info.readOnly = p.kind == PortKind::ControlOut;
        info.automatable = !info.readOnly;
        info.defaultValue = toNormalized(i, p.def);
        if (p.toggled) {
          info.stepCount = 1;
        } else if (p.integer) {
          info.stepCount = std::max(0, static_cast<int>(std::lround(p.max - p.min)));
        }
        params_.push_back(std::move(info));
        break;
      }
      case PortKind::Unused:
        break;
    }
  }
  if (!audioIn_.empty()) {
    layout_.inputs.push_back({"Entrada", static_cast<int>(audioIn_.size()), true, true});
  }
  if (!audioOut_.empty()) {
    layout_.outputs.push_back({"Saída", static_cast<int>(audioOut_.size()), true, true});
  }
  return true;
}

bool Lv2Instance::instantiate(double sampleRate, int maxBlock) {
  World& w = world();
  if (instanceRate_ > 0.0 && sampleRate != instanceRate_) {
    // Faixas em frações da taxa acompanham a taxa nova.
    const auto factor = static_cast<float>(sampleRate / instanceRate_);
    for (Port& p : ports_) {
      if (p.rateRelative) {
        p.min *= factor;
        p.max *= factor;
        p.def *= factor;
      }
    }
  }
  optSampleRate_ = static_cast<float>(sampleRate);
  optMaxBlock_ = maxBlock;
  const auto option = [](LV2_URID key, LV2_URID type, std::uint32_t size, const void* value) {
    LV2_Options_Option o{};
    o.context = LV2_OPTIONS_INSTANCE;
    o.key = key;
    o.size = size;
    o.type = type;
    o.value = value;
    return o;
  };
  options_[0] = option(w.u.sampleRate, w.u.atomFloat, sizeof(float), &optSampleRate_);
  options_[1] = option(w.u.maxBlock, w.u.atomInt, sizeof(std::int32_t), &optMaxBlock_);
  options_[2] = option(w.u.nominalBlock, w.u.atomInt, sizeof(std::int32_t), &optMaxBlock_);
  options_[3] = option(w.u.sequenceSize, w.u.atomInt, sizeof(std::int32_t), &optSequenceSize_);
  options_[4] = LV2_Options_Option{};
  mapFeature_ = {LV2_URID__map, w.urids.mapFeature()};
  unmapFeature_ = {LV2_URID__unmap, w.urids.unmapFeature()};
  optionsFeature_ = {LV2_OPTIONS__options, options_.data()};
  boundedFeature_ = {LV2_BUF_SIZE__boundedBlockLength, nullptr};
  logFeature_ = {LV2_LOG__log, &log_};
  features_ = {&mapFeature_,     &unmapFeature_, &optionsFeature_,
               &boundedFeature_, &logFeature_,   nullptr};
  LilvInstance* created = nullptr;
  if (!call([&] { created = lilv_plugin_instantiate(plugin_, sampleRate, features_.data()); }) ||
      created == nullptr) {
    return false;
  }
  instance_ = created;
  instanceRate_ = sampleRate;
  instanceMaxBlock_ = maxBlock;
  connectFixedPorts();
  return !crashed();
}

void Lv2Instance::connectFixedPorts() {
  // Controle e átomos: buffers que não mudam de lugar.
  if (atomBuffers_.size() != atomIn_.size() + atomOut_.size()) {
    atomBuffers_.assign(atomIn_.size() + atomOut_.size(),
                        std::vector<std::uint64_t>(kAtomCapacity / sizeof(std::uint64_t), 0));
  }
  call([&] {
    for (std::uint32_t i = 0; i < ports_.size(); ++i) {
      const Port& p = ports_[i];
      if (p.kind == PortKind::ControlIn || p.kind == PortKind::ControlOut) {
        lilv_instance_connect_port(instance_, i, &controls_[i]);
      } else if (p.kind == PortKind::Unused) {
        lilv_instance_connect_port(instance_, i, nullptr);
      }
    }
    for (std::size_t k = 0; k < atomIn_.size(); ++k) {
      lilv_instance_connect_port(instance_, atomIn_[k], atomBuffers_[k].data());
    }
    for (std::size_t k = 0; k < atomOut_.size(); ++k) {
      lilv_instance_connect_port(instance_, atomOut_[k], atomBuffers_[atomIn_.size() + k].data());
    }
  });
}

bool Lv2Instance::init(std::string* error) {
  World& w = world();
  const std::vector<std::string> missing = missingFeatures(plugin_);
  if (!missing.empty()) {
    std::string list;
    for (const std::string& m : missing) {
      list += (list.empty() ? "" : ", ") + m;
    }
    *error = "O plugin exige recursos que o NAAR não oferece: " + list;
    return false;
  }
  if (!readPorts(error)) {
    return false;
  }
  lv2_atom_forge_init(&forge_, w.urids.mapFeature());
  eventOrder_.assign(kMaxEvents, 0);
  if (!instantiate(48000.0, kDefaultMaxBlock)) {
    *error = crashed() ? "Ao criar o plugin, " + crashText(crashCode())
                       : "O plugin LV2 não pôde ser criado (instantiate falhou)";
    return false;
  }
  // Estado padrão do plugin (state:loadDefaultState), se ele pedir.
  if (lilv_plugin_has_feature(plugin_, w.loadDefaultState)) {
    const Node uri(lilv_new_uri(w.world, lilv_node_as_uri(lilv_plugin_get_uri(plugin_))));
    if (State st{lilv_state_new_from_world(w.world, w.urids.mapFeature(), uri.get())}) {
      call([&] {
        lilv_state_restore(st.get(), instance_, &Lv2Instance::setPortValue, this, 0,
                           features_.data());
      });
    }
  }

  // Interface do tipo Windows.
  if (LilvUIs* uis = lilv_plugin_get_uis(plugin_)) {
    LILV_FOREACH(uis, i, uis) {
      const LilvUI* ui = lilv_uis_get(uis, i);
      if (lilv_ui_is_a(ui, w.windowsUi)) {
        uiUri_ = text(lilv_ui_get_uri(ui));
        uiBinary_ = uriPath(lilv_node_as_uri(lilv_ui_get_binary_uri(ui)));
        uiBundle_ = uriPath(lilv_node_as_uri(lilv_ui_get_bundle_uri(ui)));
        break;
      }
    }
    lilv_uis_free(uis);
  }
  desc_.hasEditor = uiUri_.empty() ? 0 : 1;
  desc_.mainInputChannels = static_cast<int>(audioIn_.size());
  desc_.mainOutputChannels = static_cast<int>(audioOut_.size());
  return !crashed();
}

// --- Processamento -------------------------------------------------------------

void Lv2Instance::allocateBuffers() {
  audioBuffers_.assign(ports_.size(), {});
  for (std::uint32_t i = 0; i < ports_.size(); ++i) {
    const PortKind k = ports_[i].kind;
    if (k == PortKind::AudioIn || k == PortKind::AudioOut || k == PortKind::CvIn ||
        k == PortKind::CvOut) {
      audioBuffers_[i].assign(static_cast<std::size_t>(maxBlock_), 0.0f);
    }
  }
}

bool Lv2Instance::activate() {
  return call([&] { lilv_instance_activate(instance_); });
}

void Lv2Instance::resetAtoms(bool emptyInputs) noexcept {
  const World& w = *world_;
  for (std::size_t k = 0; k < atomBuffers_.size(); ++k) {
    auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(atomBuffers_[k].data());
    if (k < atomIn_.size()) {
      if (emptyInputs) {
        seq->atom.type = w.u.atomSequence;
        seq->atom.size = sizeof(LV2_Atom_Sequence_Body);
        seq->body.unit = 0;
        seq->body.pad = 0;
      }
    } else {
      // Saída: o plugin escreve até a capacidade (atom:Chunk).
      seq->atom.type = w.u.atomChunk;
      seq->atom.size = kAtomCapacity - sizeof(LV2_Atom);
    }
  }
}

void Lv2Instance::probeLatency() {
  // A latência sai num run(): um bloco de silêncio logo depois de ativar,
  // e o plugin é reativado para começar do zero.
  if (latencyPort_ < 0) {
    latency_.store(0, std::memory_order_relaxed);
    return;
  }
  for (std::vector<float>& b : audioBuffers_) {
    std::fill(b.begin(), b.end(), 0.0f);
  }
  resetAtoms(true);
  call([&] {
    for (std::uint32_t i = 0; i < ports_.size(); ++i) {
      if (!audioBuffers_[i].empty()) {
        lilv_instance_connect_port(instance_, i, audioBuffers_[i].data());
      }
    }
    lilv_instance_run(instance_, static_cast<std::uint32_t>(maxBlock_));
    lilv_instance_deactivate(instance_);
    lilv_instance_activate(instance_);
  });
  const float value = controls_[static_cast<std::size_t>(latencyPort_)];
  latency_.store(static_cast<std::uint32_t>(std::max(0L, std::lround(value))),
                 std::memory_order_relaxed);
  latencyChanged_.store(false, std::memory_order_relaxed);
}

bool Lv2Instance::prepare(double sampleRate, int maxBlock, ProcessMode mode) {
  if (crashed() || instance_ == nullptr || maxBlock <= 0) {
    return false;
  }
  release();
  if (std::abs(sampleRate - instanceRate_) > 0.5 || maxBlock > instanceMaxBlock_) {
    // A taxa e o bloco máximo vão no instantiate(): instância nova, mesmo estado.
    const std::vector<std::uint8_t> state = saveState();
    std::lock_guard lock(world().mutex);
    call([&] { lilv_instance_free(instance_); });
    instance_ = nullptr;
    if (crashed() || !instantiate(sampleRate, std::max(maxBlock, kDefaultMaxBlock))) {
      return false;
    }
    loadState(state);
  }
  maxBlock_ = maxBlock;
  allocateBuffers();
  if (freeWheelPort_ >= 0) {
    controls_[static_cast<std::size_t>(freeWheelPort_)] =
        mode == ProcessMode::Offline ? 1.0f : 0.0f;
  }
  if (!activate()) {
    return false;
  }
  probeLatency();
  if (crashed()) {
    return false;
  }
  transportKnown_ = false;
  prepared_ = true;
  return true;
}

void Lv2Instance::release() {
  if (!prepared_) {
    return;
  }
  prepared_ = false;
  call([&] { lilv_instance_deactivate(instance_); });
}

void Lv2Instance::reset() {
  if (!prepared_) {
    return;
  }
  // O LV2 não tem reset: desativar e ativar zera o estado de áudio.
  call([&] {
    lilv_instance_deactivate(instance_);
    lilv_instance_activate(instance_);
  });
  transportKnown_ = false;
}

void Lv2Instance::zeroOutputs(ProcessBlock& block, int frames) noexcept {
  for (int c = 0; c < block.numOutputChannels; ++c) {
    std::fill_n(block.outputs[c], frames, 0.0f);
  }
}

void Lv2Instance::writeEvents(const ProcessBlock& block, int start, int end,
                              bool sendTime) noexcept {
  if (eventPort_ < 0) {
    return;
  }
  const World& w = *world_;
  lv2_atom_forge_set_buffer(
      &forge_, reinterpret_cast<std::uint8_t*>(atomBuffers_[eventBuffer_].data()), kAtomCapacity);
  LV2_Atom_Forge_Frame seq{};
  lv2_atom_forge_sequence_head(&forge_, &seq, 0);
  if (sendTime && eventTime_ && block.transport != nullptr) {
    const TransportInfo& t = *block.transport;
    const double barLength =
        t.timeSigDenominator > 0 ? t.timeSigNumerator * 4.0 / t.timeSigDenominator : 4.0;
    const double beatScale = t.timeSigDenominator / 4.0;
    LV2_Atom_Forge_Frame obj{};
    lv2_atom_forge_frame_time(&forge_, 0);
    lv2_atom_forge_object(&forge_, &obj, 0, w.u.timePosition);
    lv2_atom_forge_key(&forge_, w.u.timeFrame);
    lv2_atom_forge_long(&forge_, t.samplePosition + start);
    lv2_atom_forge_key(&forge_, w.u.timeSpeed);
    lv2_atom_forge_float(&forge_, t.playing ? 1.0f : 0.0f);
    lv2_atom_forge_key(&forge_, w.u.timeBar);
    lv2_atom_forge_long(&forge_, barLength > 0.0 ? std::llround(t.barStartPpq / barLength) : 0);
    lv2_atom_forge_key(&forge_, w.u.timeBarBeat);
    lv2_atom_forge_float(&forge_, static_cast<float>((t.ppqPosition - t.barStartPpq) * beatScale));
    lv2_atom_forge_key(&forge_, w.u.timeBeat);
    lv2_atom_forge_double(&forge_, t.ppqPosition * beatScale);
    lv2_atom_forge_key(&forge_, w.u.timeBeatUnit);
    lv2_atom_forge_int(&forge_, t.timeSigDenominator);
    lv2_atom_forge_key(&forge_, w.u.timeBeatsPerBar);
    lv2_atom_forge_float(&forge_, static_cast<float>(t.timeSigNumerator));
    lv2_atom_forge_key(&forge_, w.u.timeBeatsPerMinute);
    lv2_atom_forge_float(&forge_, static_cast<float>(t.tempo));
    lv2_atom_forge_pop(&forge_, &obj);
  }
  if (eventMidi_ && block.inEvents != nullptr) {
    const std::uint32_t count =
        std::min<std::uint32_t>(block.inEvents->count, static_cast<std::uint32_t>(kMaxEvents));
    for (std::uint32_t n = 0; n < count; ++n) {
      const PluginEvent& ev = block.inEvents->data[eventOrder_[n]];
      const int at = std::clamp(ev.sampleOffset, 0, std::max(block.numFrames - 1, 0));
      if (at < start || at >= end) {
        continue;
      }
      std::uint8_t bytes[3] = {};
      const int size = midiBytes(ev, bytes);
      if (size == 0) {
        continue;
      }
      if (lv2_atom_forge_frame_time(&forge_, at - start) == 0 ||
          lv2_atom_forge_atom(&forge_, static_cast<std::uint32_t>(size), w.u.midiEvent) == 0 ||
          lv2_atom_forge_write(&forge_, bytes, static_cast<std::uint32_t>(size)) == 0) {
        log::code(log::kCodeQueueFull, ev.data1, 1);
        break;
      }
    }
  }
  lv2_atom_forge_pop(&forge_, &seq);
}

void Lv2Instance::process(ProcessBlock& block) noexcept {
  const int frames = std::min(block.numFrames, maxBlock_);
  if (!prepared_ || crashed() || frames <= 0) {
    zeroOutputs(block, std::max(block.numFrames, 0));
    return;
  }
  // Um estado entrando (restore) não roda junto com run(): o bloco sai mudo.
  running_.store(true, std::memory_order_seq_cst);
  if (restoring_.load(std::memory_order_seq_cst)) {
    running_.store(false, std::memory_order_seq_cst);
    zeroOutputs(block, block.numFrames);
    return;
  }

  UiChange change;
  while (toAudio_.tryPop(change)) {
    controls_[change.port] = change.plain;
  }

  // Cortes do bloco: onde um parâmetro muda.
  int cutCount = 0;
  cuts_[static_cast<std::size_t>(cutCount++)] = 0;
  const ParamChangeBuffer* params = block.inParams;
  if (params != nullptr) {
    for (std::uint32_t i = 0; i < params->count && cutCount < kMaxCuts + 1; ++i) {
      const int at = std::clamp(params->data[i].sampleOffset, 0, frames - 1);
      if (at == 0 ||
          std::find(cuts_.begin(), cuts_.begin() + cutCount, at) != cuts_.begin() + cutCount) {
        continue;
      }
      cuts_[static_cast<std::size_t>(cutCount++)] = at;
    }
  }
  std::sort(cuts_.begin(), cuts_.begin() + cutCount);
  cuts_[static_cast<std::size_t>(cutCount)] = frames;

  // Eventos em ordem de tempo (ordenação estável por inserção, sem alocar).
  if (block.inEvents != nullptr) {
    const std::uint32_t count =
        std::min<std::uint32_t>(block.inEvents->count, static_cast<std::uint32_t>(kMaxEvents));
    for (std::uint32_t n = 0; n < count; ++n) {
      std::uint32_t j = n;
      const std::int32_t at = block.inEvents->data[n].sampleOffset;
      while (j > 0 && block.inEvents->data[eventOrder_[j - 1]].sampleOffset > at) {
        eventOrder_[j] = eventOrder_[j - 1];
        --j;
      }
      eventOrder_[j] = n;
    }
  }

  // Posição: manda quando o transporte muda ou pula.
  bool sendTime = false;
  if (const TransportInfo* t = block.transport) {
    sendTime = !transportKnown_ || t->playing != lastPlaying_ || t->tempo != lastTempo_ ||
               t->timeSigNumerator != lastNum_ || t->timeSigDenominator != lastDen_ ||
               (t->playing && t->samplePosition != expectedSample_);
    transportKnown_ = true;
    lastPlaying_ = t->playing;
    lastTempo_ = t->tempo;
    lastNum_ = t->timeSigNumerator;
    lastDen_ = t->timeSigDenominator;
    expectedSample_ = t->samplePosition + (t->playing ? frames : 0);
  }

  // Entrada principal nas portas de áudio, na ordem; sem entrada, silêncio.
  for (std::size_t k = 0; k < audioIn_.size(); ++k) {
    float* dst = audioBuffers_[audioIn_[k]].data();
    if (block.numInputChannels > 0 && block.inputs != nullptr) {
      const float* src =
          block.inputs[std::min<int>(static_cast<int>(k), block.numInputChannels - 1)];
      std::copy_n(src, frames, dst);
    } else {
      std::fill_n(dst, frames, 0.0f);
    }
  }
  for (const std::uint32_t p : cvIn_) {
    std::fill_n(audioBuffers_[p].data(), frames, 0.0f);
  }

  for (int c = 0; c < cutCount; ++c) {
    const int start = cuts_[static_cast<std::size_t>(c)];
    const int end = cuts_[static_cast<std::size_t>(c) + 1];
    if (params != nullptr) {
      for (std::uint32_t i = 0; i < params->count; ++i) {
        const ParamChange& pc = params->data[i];
        const int at = std::clamp(pc.sampleOffset, 0, frames - 1);
        if (at >= start && at < end && isControlIn(pc.id)) {
          const float plain = toPlain(pc.id, pc.value);
          controls_[pc.id] = plain;
          shown_[pc.id].store(plain, std::memory_order_relaxed);
        }
      }
    }
    resetAtoms(true);
    writeEvents(block, start, end, sendTime && c == 0);
    const bool ok = call([&] {
      for (std::uint32_t i = 0; i < ports_.size(); ++i) {
        if (!audioBuffers_[i].empty()) {
          lilv_instance_connect_port(instance_, i, audioBuffers_[i].data() + start);
        }
      }
      lilv_instance_run(instance_, static_cast<std::uint32_t>(end - start));
    });
    if (!ok) {
      running_.store(false, std::memory_order_seq_cst);
      zeroOutputs(block, block.numFrames);
      return;
    }
  }

  // Saída principal; um plugin mono é duplicado nos dois canais.
  if (!audioOut_.empty()) {
    for (int c = 0; c < block.numOutputChannels; ++c) {
      const std::uint32_t port = audioOut_[static_cast<std::size_t>(
          std::min<int>(c, static_cast<int>(audioOut_.size()) - 1))];
      std::copy_n(audioBuffers_[port].data(), frames, block.outputs[c]);
    }
  } else {
    zeroOutputs(block, frames);
  }
  if (frames < block.numFrames) {
    for (int c = 0; c < block.numOutputChannels; ++c) {
      std::fill(block.outputs[c] + frames, block.outputs[c] + block.numFrames, 0.0f);
    }
  }

  for (std::uint32_t i = 0; i < ports_.size(); ++i) {
    if (ports_[i].kind == PortKind::ControlOut) {
      shown_[i].store(controls_[i], std::memory_order_relaxed);
    }
  }
  if (latencyPort_ >= 0) {
    const float value = controls_[static_cast<std::size_t>(latencyPort_)];
    const auto samples = static_cast<std::uint32_t>(std::max(0L, std::lround(value)));
    if (samples != latency_.load(std::memory_order_relaxed)) {
      latency_.store(samples, std::memory_order_relaxed);
      latencyChanged_.store(true, std::memory_order_relaxed);
    }
  }
  running_.store(false, std::memory_order_seq_cst);
}

bool Lv2Instance::setBusLayout(const BusLayout& layout) {
  // As portas de áudio do LV2 são fixas.
  const auto same = [](const std::vector<BusInfo>& a, const std::vector<BusInfo>& b) {
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (a[i].channels != b[i].channels) {
        return false;
      }
    }
    return true;
  };
  return same(layout.inputs, layout_.inputs) && same(layout.outputs, layout_.outputs);
}

// --- Parâmetros ------------------------------------------------------------------

double Lv2Instance::toNormalized(std::uint32_t port, float plain) const noexcept {
  const Port& p = ports_[port];
  if (p.logarithmic && p.min > 0.0f) {
    return std::clamp(
        std::log(static_cast<double>(plain) / p.min) / std::log(static_cast<double>(p.max) / p.min),
        0.0, 1.0);
  }
  return std::clamp((static_cast<double>(plain) - p.min) / (p.max - p.min), 0.0, 1.0);
}

float Lv2Instance::toPlain(std::uint32_t port, double normalized) const noexcept {
  const Port& p = ports_[port];
  normalized = std::clamp(normalized, 0.0, 1.0);
  if (p.toggled) {
    return normalized >= 0.5 ? p.max : p.min;
  }
  double v = p.logarithmic && p.min > 0.0f
                 ? p.min * std::pow(static_cast<double>(p.max) / p.min, normalized)
                 : p.min + normalized * (p.max - p.min);
  if (p.integer) {
    v = std::round(v);
  }
  return static_cast<float>(std::clamp(v, static_cast<double>(p.min), static_cast<double>(p.max)));
}

double Lv2Instance::paramValue(std::uint32_t id) const {
  if (!isControl(id)) {
    return 0.0;
  }
  return toNormalized(id, shown_[id].load(std::memory_order_relaxed));
}

std::string Lv2Instance::paramText(std::uint32_t id, double value) const {
  if (!isControl(id)) {
    return {};
  }
  const Port& p = ports_[id];
  const float plain = toPlain(id, value);
  for (const auto& [point, label] : p.scale) {
    if (std::fabs(point - plain) < 1e-4f) {
      return label;
    }
  }
  if (p.toggled) {
    return plain > p.min ? "Ligado" : "Desligado";
  }
  if (p.integer) {
    return std::format("{}", std::lround(plain));
  }
  return std::format("{:.4g}", plain);
}

void Lv2Instance::setPlain(std::uint32_t port, float plain) {
  if (!isControlIn(port)) {
    return;
  }
  plain = std::clamp(plain, ports_[port].min, ports_[port].max);
  shown_[port].store(plain, std::memory_order_relaxed);
  noteEdit(port);
  if (!prepared_) {
    controls_[port] = plain;  // sem áudio: direto na porta
  } else if (!toAudio_.tryPush({port, plain})) {
    log::code(log::kCodeQueueFull, port, 2);
  }
}

void Lv2Instance::setParam(std::uint32_t id, double value) {
  if (isControlIn(id)) {
    setPlain(id, toPlain(id, value));
  }
}

bool Lv2Instance::idle() {
  if (crashed()) {
    return false;
  }
  bool changed = false;
  if (latencyChanged_.exchange(false) && listener_ != nullptr) {
    changed = true;
    listener_->latencyChanged();
  }
  if (ui_.handle != nullptr) {
    // Valores novos (automação, o próprio plugin) para a interface.
    for (std::uint32_t i = 0; i < ports_.size(); ++i) {
      if (!isControl(i)) {
        continue;
      }
      const float v = shown_[i].load(std::memory_order_relaxed);
      if (v != ui_.sent[i]) {
        ui_.sent[i] = v;
        call([&] { ui_.descriptor->port_event(ui_.handle, i, sizeof(float), 0, &v); });
      }
    }
    if (ui_.idle != nullptr) {
      call([&] { ui_.idle->idle(ui_.handle); });
    }
  }
  return changed;
}

// --- Estado ----------------------------------------------------------------------

const void* Lv2Instance::getPortValue(const char* symbol, void* user, std::uint32_t* size,
                                      std::uint32_t* type) {
  auto* self = static_cast<Lv2Instance*>(user);
  const auto it = self->bySymbol_.find(symbol);
  if (it == self->bySymbol_.end() || !self->isControlIn(it->second) ||
      self->ports_[it->second].hidden) {
    *size = 0;
    *type = 0;
    return nullptr;
  }
  self->stateScratch_ = self->shown_[it->second].load(std::memory_order_relaxed);
  *size = sizeof(float);
  *type = world().u.atomFloat;
  return &self->stateScratch_;
}

void Lv2Instance::setPortValue(const char* symbol, void* user, const void* value,
                               std::uint32_t size, std::uint32_t type) {
  auto* self = static_cast<Lv2Instance*>(user);
  const auto it = self->bySymbol_.find(symbol);
  if (it == self->bySymbol_.end() || !self->isControlIn(it->second) || size != sizeof(float) ||
      type != world().u.atomFloat) {
    return;
  }
  float v = 0.0f;
  std::memcpy(&v, value, sizeof(float));
  const Port& p = self->ports_[it->second];
  v = std::clamp(v, p.min, p.max);
  // O áudio está fora da instância (restoring_) ou nem começou.
  self->controls_[it->second] = v;
  self->shown_[it->second].store(v, std::memory_order_relaxed);
}

void Lv2Instance::enterRestore() noexcept {
  restoring_.store(true, std::memory_order_seq_cst);
  while (running_.load(std::memory_order_seq_cst)) {
    SwitchToThread();
  }
}

std::vector<std::uint8_t> Lv2Instance::saveState() {
  std::vector<std::uint8_t> out;
  if (instance_ == nullptr || crashed()) {
    return out;
  }
  World& w = world();
  std::lock_guard lock(w.mutex);
  LilvState* raw = nullptr;
  // state:interface.save pode rodar junto com run() (espec do LV2).
  if (!call([&] {
        raw = lilv_state_new_from_instance(
            plugin_, instance_, w.urids.mapFeature(), nullptr, nullptr, nullptr, nullptr,
            &Lv2Instance::getPortValue, this,
            static_cast<std::uint32_t>(LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE), features_.data());
      })) {
    return out;
  }
  const State st(raw);
  if (!st) {
    return out;
  }
  char* ttl = lilv_state_to_string(w.world, w.urids.mapFeature(), w.urids.unmapFeature(), st.get(),
                                   kStateUri, nullptr);
  if (ttl == nullptr) {
    return out;
  }
  const std::size_t len = std::strlen(ttl);
  out.resize(8 + len);
  std::memcpy(out.data(), &kStateMagic, 4);
  std::memcpy(out.data() + 4, &kStateVersion, 4);
  std::memcpy(out.data() + 8, ttl, len);
  lilv_free(ttl);
  return out;
}

bool Lv2Instance::loadState(std::span<const std::uint8_t> state) {
  if (instance_ == nullptr || crashed() || state.size() < 8) {
    return false;
  }
  std::uint32_t magic = 0;
  std::uint32_t version = 0;
  std::memcpy(&magic, state.data(), 4);
  std::memcpy(&version, state.data() + 4, 4);
  if (magic != kStateMagic || version != kStateVersion) {
    return false;
  }
  const std::string ttl(reinterpret_cast<const char*>(state.data() + 8), state.size() - 8);
  World& w = world();
  std::lock_guard lock(w.mutex);
  const State st(lilv_state_new_from_string(w.world, w.urids.mapFeature(), ttl.c_str()));
  if (!st) {
    return false;
  }
  if (prepared_) {
    enterRestore();
  }
  const bool ok = call([&] {
    lilv_state_restore(st.get(), instance_, &Lv2Instance::setPortValue, this, 0, features_.data());
  });
  if (prepared_) {
    leaveRestore();
  }
  return ok;
}

// --- Interface (ui:WindowsUI) ----------------------------------------------------

void Lv2Instance::uiWrite(LV2UI_Controller controller, std::uint32_t port, std::uint32_t size,
                          std::uint32_t format, const void* buffer) {
  auto* self = static_cast<Lv2Instance*>(controller);
  if (format != 0 || size != sizeof(float) || buffer == nullptr || !self->isControlIn(port)) {
    return;  // só valores de controle; átomos da interface não vão ao plugin
  }
  float v = 0.0f;
  std::memcpy(&v, buffer, sizeof(float));
  self->setPlain(port, v);
  if (port < self->ui_.sent.size()) {
    self->ui_.sent[port] = self->shown_[port].load(std::memory_order_relaxed);
  }
}

int Lv2Instance::uiResize(LV2UI_Feature_Handle handle, int width, int height) {
  auto* self = static_cast<Lv2Instance*>(handle);
  if (width <= 0 || height <= 0) {
    return 1;
  }
  self->requestedSize_ = {width, height};
  if (self->ui_.handle != nullptr && self->listener_ != nullptr && !self->inResizeRequest_) {
    self->inResizeRequest_ = true;
    self->listener_->editorResizeRequested({width, height});
    self->inResizeRequest_ = false;
  }
  return 0;
}

bool Lv2Instance::openEditor(void* parentWindow, float contentScale) {
  if (editorOpen()) {
    return true;
  }
  if (uiUri_.empty() || crashed() || parentWindow == nullptr) {
    return false;
  }
  HMODULE library = LoadLibraryW(widen(uiBinary_).c_str());
  if (library == nullptr) {
    log::warn("Interface LV2: não abriu {} ({})", uiBinary_, GetLastError());
    return false;
  }
  // FARPROC é um ponteiro de função genérico; o tipo verdadeiro é o da espec.
  using DescriptorFn = const LV2UI_Descriptor* (*)(std::uint32_t);
  const FARPROC proc = GetProcAddress(library, "lv2ui_descriptor");
  DescriptorFn fn = nullptr;
  static_assert(sizeof(fn) == sizeof(proc));
  std::memcpy(static_cast<void*>(&fn), static_cast<const void*>(&proc), sizeof(fn));
  const LV2UI_Descriptor* descriptor = nullptr;
  if (fn != nullptr) {
    call([&] {
      for (std::uint32_t i = 0;; ++i) {
        const LV2UI_Descriptor* d = fn(i);
        if (d == nullptr || (d->URI != nullptr && uiUri_ == d->URI)) {
          descriptor = d;
          break;
        }
      }
    });
  }
  if (descriptor == nullptr) {
    if (!crashed()) {
      FreeLibrary(library);
    }
    return false;
  }

  World& w = world();
  hostResize_.handle = this;
  hostResize_.ui_resize = &Lv2Instance::uiResize;
  dataAccess_.data_access = lilv_instance_get_descriptor(instance_)->extension_data;
  float scale = contentScale > 0.0f ? contentScale : 1.0f;
  LV2_Options_Option uiOptions[] = {
      {LV2_OPTIONS_INSTANCE, 0, w.u.sampleRate, sizeof(float), w.u.atomFloat, &optSampleRate_},
      {LV2_OPTIONS_INSTANCE, 0, w.u.scaleFactor, sizeof(float), w.u.atomFloat, &scale},
      {LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr}};
  const LV2_Feature parent{LV2_UI__parent, parentWindow};
  const LV2_Feature resize{LV2_UI__resize, &hostResize_};
  const LV2_Feature idleFeature{LV2_UI__idleInterface, nullptr};
  const LV2_Feature instanceAccess{LV2_INSTANCE_ACCESS_URI, lilv_instance_get_handle(instance_)};
  const LV2_Feature dataAccess{LV2_DATA_ACCESS_URI, &dataAccess_};
  const LV2_Feature options{LV2_OPTIONS__options, uiOptions};
  const LV2_Feature* features[] = {&mapFeature_, &unmapFeature_,  &parent,     &resize,
                                   &idleFeature, &instanceAccess, &dataAccess, &options,
                                   &logFeature_, nullptr};
  std::string bundle = uiBundle_;
  std::replace(bundle.begin(), bundle.end(), '\\', '/');
  if (bundle.empty() || bundle.back() != '/') {
    bundle += '/';
  }
  const std::string pluginUri = desc_.id;
  LV2UI_Widget widget = nullptr;
  LV2UI_Handle handle = nullptr;
  requestedSize_ = {};
  call([&] {
    handle = descriptor->instantiate(descriptor, pluginUri.c_str(), bundle.c_str(),
                                     &Lv2Instance::uiWrite, this, &widget, features);
  });
  if (handle == nullptr || widget == nullptr) {
    if (handle != nullptr && !crashed()) {
      call([&] { descriptor->cleanup(handle); });
    }
    if (!crashed()) {
      FreeLibrary(library);
    }
    return false;
  }
  ui_.library = library;
  ui_.descriptor = descriptor;
  ui_.handle = handle;
  ui_.widget = static_cast<HWND>(widget);
  ui_.sent.assign(ports_.size(), 0.0f);
  if (descriptor->extension_data != nullptr) {
    call([&] {
      ui_.idle = static_cast<const LV2UI_Idle_Interface*>(
          descriptor->extension_data(LV2_UI__idleInterface));
      ui_.resize = static_cast<const LV2UI_Resize*>(descriptor->extension_data(LV2_UI__resize));
    });
  }
  // Valores atuais de todas as portas de controle.
  for (std::uint32_t i = 0; i < ports_.size(); ++i) {
    if (isControl(i)) {
      const float v = shown_[i].load(std::memory_order_relaxed);
      ui_.sent[i] = v;
      call([&] { descriptor->port_event(handle, i, sizeof(float), 0, &v); });
    }
  }
  return !crashed();
}

void Lv2Instance::closeEditor() {
  if (ui_.handle == nullptr) {
    return;
  }
  const Ui ui = ui_;
  ui_ = Ui{};
  if (crashed()) {
    return;  // nada mais é chamado; a janela some com a dona
  }
  call([&] { ui.descriptor->cleanup(ui.handle); });
  if (IsWindow(ui.widget) != FALSE) {
    DestroyWindow(ui.widget);
  }
  if (!crashed()) {
    FreeLibrary(ui.library);
  }
}

EditorSize Lv2Instance::editorSize() const {
  if (ui_.widget == nullptr) {
    return {};
  }
  RECT r{};
  if (GetWindowRect(ui_.widget, &r) != FALSE && r.right > r.left && r.bottom > r.top) {
    return {r.right - r.left, r.bottom - r.top};
  }
  return requestedSize_;
}

void Lv2Instance::setEditorSize(EditorSize size) {
  if (!editorResizable() || inResizeRequest_ || size.width <= 0 || size.height <= 0) {
    return;
  }
  // ui:resize da interface: chamado com o handle da própria interface.
  call([&] { ui_.resize->ui_resize(ui_.handle, size.width, size.height); });
  SetWindowPos(ui_.widget, nullptr, 0, 0, size.width, size.height,
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// --- Descrição ---------------------------------------------------------------------

PluginDescription describe(const LilvPlugin* p, const std::string& path) {
  World& w = world();
  PluginDescription d;
  d.format = PluginFormat::Lv2;
  d.id = text(lilv_plugin_get_uri(p));
  d.path = path;
  if (const Node name{lilv_plugin_get_name(p)}) {
    d.name = text(name.get());
  }
  if (d.name.empty()) {
    d.name = d.id;
  }
  if (const Node author{lilv_plugin_get_author_name(p)}) {
    d.vendor = text(author.get());
  }
  const Nodes minor(lilv_plugin_get_value(p, w.minorVersion));
  const Nodes micro(lilv_plugin_get_value(p, w.microVersion));
  if (minor && lilv_nodes_size(minor.get()) > 0) {
    d.version = std::format("{}.{}", lilv_node_as_int(lilv_nodes_get_first(minor.get())),
                            micro && lilv_nodes_size(micro.get()) > 0
                                ? lilv_node_as_int(lilv_nodes_get_first(micro.get()))
                                : 0);
  }
  // Categoria: as classes do lv2core (ex. lv2:AmplifierPlugin vira "Amplifier").
  const Nodes types(lilv_plugin_get_value(p, w.rdfType));
  const std::string core = "http://lv2plug.in/ns/lv2core#";
  LILV_FOREACH(nodes, i, types.get()) {
    const LilvNode* t = lilv_nodes_get(types.get(), i);
    std::string uri = text(t);
    if (lilv_node_equals(t, w.instrumentPlugin)) {
      d.isInstrument = true;
    }
    if (!uri.starts_with(core)) {
      continue;
    }
    std::string name = uri.substr(core.size());
    if (name.ends_with("Plugin") && name.size() > 6) {
      name.resize(name.size() - 6);
    } else if (name == "Plugin") {
      continue;
    }
    d.category += (d.category.empty() ? "" : "|") + name;
  }
  // Sem a classe: um plugin com MIDI e sem entrada de áudio é instrumento.
  if (!d.isInstrument) {
    const std::uint32_t audioIn =
        lilv_plugin_get_num_ports_of_class(p, w.audioPort, w.inputPort, nullptr);
    bool midi = false;
    for (std::uint32_t i = 0; i < lilv_plugin_get_num_ports(p); ++i) {
      const LilvPort* port = lilv_plugin_get_port_by_index(p, i);
      if (lilv_port_is_a(p, port, w.inputPort) && lilv_port_supports_event(p, port, w.midiEvent)) {
        midi = true;
      }
    }
    d.isInstrument = midi && audioIn == 0;
  }
  return d;
}

}  // namespace

std::unique_ptr<IPluginInstance> createInstance(const PluginDescription& description,
                                                std::string* error) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  if (!lilvLoaded(error)) {
    return nullptr;
  }
  World& w = world();
  std::lock_guard lock(w.mutex);
  if (w.loadBundle(description.path, error).empty()) {
    return nullptr;
  }
  const Node uri(lilv_new_uri(w.world, description.id.c_str()));
  const LilvPlugin* plugin =
      lilv_plugins_get_by_uri(lilv_world_get_all_plugins(w.world), uri.get());
  if (plugin == nullptr) {
    *error = "O pacote LV2 não tem o plugin " + description.id;
    return nullptr;
  }
  auto instance = std::make_unique<Lv2Instance>(description, plugin);
  if (!instance->init(error)) {
    if (instance->crashed()) {
      (void)instance.release();  // NOLINT: em quarentena, nunca liberado
    }
    return nullptr;
  }
  return instance;
}

bool describeBundle(const std::string& path, bool instantiate, std::vector<PluginDescription>& out,
                    std::string* error, std::uint32_t* crashCode) {
  std::string scratch;
  if (error == nullptr) {
    error = &scratch;
  }
  if (!lilvLoaded(error)) {
    return false;
  }
  World& w = world();
  std::lock_guard lock(w.mutex);
  const std::string bundle = w.loadBundle(path, error);
  if (bundle.empty()) {
    return false;
  }
  std::vector<std::pair<PluginDescription, const LilvPlugin*>> list;
  const LilvPlugins* all = lilv_world_get_all_plugins(w.world);
  LILV_FOREACH(plugins, i, all) {
    const LilvPlugin* p = lilv_plugins_get(all, i);
    if (text(lilv_plugin_get_bundle_uri(p)) == bundle) {
      list.emplace_back(describe(p, path), p);
    }
  }
  if (list.empty()) {
    *error = "Nenhum plugin LV2 no pacote";
    return false;
  }
  std::string lastError;
  for (auto& [d, p] : list) {
    if (instantiate) {
      std::string err;
      auto inst = std::make_unique<Lv2Instance>(d, p);
      const bool ok = inst->init(&err);
      if (inst->crashed()) {
        const std::uint32_t code = inst->crashCode();
        (void)inst.release();  // NOLINT: em quarentena, nunca liberado
        *error = d.name + ": ao criar o plugin, " + crashText(code);
        if (crashCode != nullptr) {
          *crashCode = code;
        }
        return false;
      }
      if (!ok) {
        // Um plugin que não abre fica de fora; os outros do pacote seguem.
        log::warn("LV2 {}: {}", d.id, err);
        lastError = d.name + ": " + err;
        continue;
      }
      d = inst->description();
    }
    out.push_back(std::move(d));
  }
  if (out.empty()) {
    *error = lastError;
    return false;
  }
  return true;
}

}  // namespace naar::plugins::lv2
