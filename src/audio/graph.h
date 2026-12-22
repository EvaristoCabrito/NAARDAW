#pragma once

// Grafo de áudio compilado (seção 5). A interface monta um grafo a partir do
// modelo, com buffers alocados e plugins preparados, e o entrega ao motor por
// uma fila SPSC. O motor só lê a estrutura; o que muda a cada bloco (ganhos
// suavizados, linhas de atraso, medidores) fica nos nós e só a thread de
// áudio (ou o worker que processa o nó) escreve.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "audio/clip_stream.h"
#include "model/project.h"
#include "plugins/plugin_instance.h"
#include "plugins/plugin_types.h"

namespace naar::audio {

enum class NodeKind : std::uint8_t { Track, Bus, Master };

struct ClipSource {
  std::uint64_t clipId = 0;
  std::int64_t start = 0;  // timeline, amostras
  std::int64_t end = 0;
  float gain = 1.0f;
  std::int64_t fadeIn = 0;
  std::int64_t fadeOut = 0;
  model::CurveShape fadeInCurve = model::CurveShape::Linear;
  model::CurveShape fadeOutCurve = model::CurveShape::Linear;
  ClipStream* stream = nullptr;
};

// Linha de atraso estéreo de tamanho fixo (compensação de latência).
struct DelayLine {
  std::vector<float> left;
  std::vector<float> right;
  std::int64_t delay = 0;
  std::size_t pos = 0;

  void init(std::int64_t frames) {
    delay = frames;
    left.assign(static_cast<std::size_t>(frames), 0.0f);
    right.assign(static_cast<std::size_t>(frames), 0.0f);
    pos = 0;
  }
  // Atrasa in (n quadros) e soma em out com ganho em rampa g0 -> g1.
  void process(const float* inL, const float* inR, float* outL, float* outR, int n, float g0,
               float g1) noexcept;
};

struct Connection {
  int source = -1;  // índice do nó de origem
  bool preFader = false;
  bool isSend = false;
  std::uint64_t sendId = 0;
  float level = 1.0f;    // alvo (linear); mudado por comando
  float current = 1.0f;  // suavizado
  DelayLine delay;
};

// Modulação polifônica de um insert (etapa 9): cada expressão de nota vira
// também um ParamMod do parâmetro.
struct CompiledPolyMod {
  NoteExpression source = NoteExpression::Pressure;
  std::uint32_t param = 0;
  double depth = 0.0;
};

struct InsertSlot {
  plugins::IPluginInstance* plugin = nullptr;
  std::uint64_t slotId = 0;
  std::uint32_t tail = 0;
  bool instrument = false;
  plugins::ParamChangeBuffer params;  // automação deste bloco
  std::vector<CompiledPolyMod> polyMods;
};

// Controlador MIDI externo -> parâmetro de um insert (etapa 3).
struct CompiledMidiControl {
  int channel = -1;  // -1 = qualquer canal
  int controller = 0;
  int node = -1;    // índice em CompiledGraph::nodes
  int insert = -1;  // índice em Node::inserts
  std::uint32_t param = 0;
};

// Mudança de parâmetro vinda de um controlador no callback em curso.
struct LiveParam {
  int node = -1;
  int insert = -1;
  std::uint32_t param = 0;
  std::int32_t offset = 0;  // desde o início do callback
  double value = 0.0;
};

struct CompiledLane {
  model::AutomationTargetKind kind = model::AutomationTargetKind::Volume;
  int insert = -1;         // PluginParam: índice em inserts
  std::uint64_t slot = 0;  // PluginParam: o slot (model::Id)
  std::uint32_t param = 0;
  // Sendo gravada (etapa 5): não toca; o valor ao vivo do controle vale.
  bool held = false;
  struct Point {
    std::int64_t t = 0;  // amostras
    double value = 0.0;
    model::CurveShape curve = model::CurveShape::Linear;
  };
  std::vector<Point> points;
  double lastSent = -1.0;  // estado da thread de áudio

  double valueAt(std::int64_t t) const noexcept;
};

// Nota de um clip MIDI já no tempo da timeline (etapa 5), e a expressão dela
// (etapa 9). No mesmo instante: soltar, tocar, expressão (a mesma tecla
// repetida toca de novo; a expressão do início vem depois do tocar).
struct ClipNoteEvent {
  enum class Kind : std::uint8_t { Off, On, Expression };
  std::int64_t t = 0;  // amostras
  Kind kind = Kind::Off;
  std::uint8_t channel = 0;
  std::uint8_t key = 0;
  NoteExpression expression = NoteExpression::Tuning;
  float value = 0.0f;  // On: velocidade; Expression: o valor
  std::int32_t noteId = -1;
};

// Teclas soando num instrumento por causa dos clips: 16 canais x 128.
struct SoundingNotes {
  std::array<std::uint64_t, 32> bits{};

  static std::size_t word(int channel, int key) noexcept {
    return static_cast<std::size_t>(channel * 2 + key / 64);
  }
  static std::uint64_t bit(int key) noexcept { return std::uint64_t{1} << (key % 64); }
  bool test(int channel, int key) const noexcept {
    return (bits[word(channel, key)] & bit(key)) != 0;
  }
  void set(int channel, int key, bool on) noexcept {
    if (on) {
      bits[word(channel, key)] |= bit(key);
    } else {
      bits[word(channel, key)] &= ~bit(key);
    }
  }
  bool any() const noexcept {
    for (const std::uint64_t w : bits) {
      if (w != 0) {
        return true;
      }
    }
    return false;
  }
};

struct Node {
  NodeKind kind = NodeKind::Track;
  std::uint64_t trackId = 0;
  int level = 0;

  std::vector<ClipSource> clips;  // por início
  std::vector<InsertSlot> inserts;
  std::vector<Connection> inputs;
  std::vector<CompiledLane> lanes;
  int volumeLane = -1;
  int panLane = -1;

  // Fader: alvo (comando da interface) e aplicado (suavizado).
  float volume = 1.0f;  // linear
  float pan = 0.0f;
  float appliedL = 1.0f;
  float appliedR = 1.0f;
  bool audible = true;    // mudo/solo resolvidos na compilação
  bool needsPre = false;  // algum envio pré-fader lê daqui
  bool receivesKeyboard = false;
  // Monitoração da entrada (etapa 5): canal da entrada somado ao começo da
  // cadeia; -1 sem monitoração.
  int inputChannel = -1;
  bool inputStereo = true;

  // MIDI para os instrumentos da cadeia (etapa 5): notas dos clips, e os
  // eventos deste bloco (clips + ao vivo, por deslocamento). Sem instrumento
  // na cadeia, events.capacity == 0.
  std::vector<ClipNoteEvent> noteEvents;  // por t
  std::vector<plugins::PluginEvent> eventStorage;
  plugins::EventBuffer events;
  // Os eventos com os ParamMod de um insert (só com modulação polifônica).
  std::vector<plugins::PluginEvent> modEventStorage;
  plugins::EventBuffer modEvents;
  SoundingNotes sounding;         // estado da thread de áudio
  std::int64_t nextNotePos = -1;  // onde o próximo bloco começa se o tempo não pular
  bool releaseSounding = false;   // grafo novo: soltar o que o anterior deixou soando

  std::uint32_t chainLatency = 0;
  std::uint32_t inLatency = 0;
  std::uint32_t maxTail = 0;
  std::int64_t silentSamples = 0;
  bool suspended = false;

  // Buffers (maxBlock quadros cada) dentro de CompiledGraph::storage.
  float* buf[2] = {nullptr, nullptr};
  float* scratch[2] = {nullptr, nullptr};
  float* pre[2] = {nullptr, nullptr};
  float* post[2] = {nullptr, nullptr};
  float* clipTmp[2] = {nullptr, nullptr};

  // Telemetria para a interface.
  std::atomic<float> peakL{0.0f};
  std::atomic<float> peakR{0.0f};
  std::atomic<std::uint32_t> nonFinite{0};
  std::atomic<std::uint32_t> diskUnderruns{0};

  std::uint32_t outLatency() const noexcept { return inLatency + chainLatency; }
};

struct CompiledGraph {
  double sampleRate = 48000.0;
  std::uint32_t maxBlock = 0;
  std::uint64_t generation = 0;

  std::vector<std::unique_ptr<Node>> nodes;  // ordem topológica; o master é o último
  std::vector<std::pair<int, int>> levels;   // [início, fim) em nodes, processáveis em paralelo
  std::vector<float> storage;
  std::vector<plugins::ParamChange> paramStorage;
  std::vector<plugins::PluginEvent> eventStorage;
  // Eventos ao vivo (teclado do computador e MIDI externo) do callback em
  // curso, por deslocamento desde o início dele; e os que caem no bloco
  // processado agora (deslocamento desde o início do bloco). Só a trilha
  // marcada (receivesKeyboard) recebe, junto com as notas dos clips dela.
  plugins::EventBuffer liveEvents;
  plugins::EventBuffer blockEvents;
  std::vector<CompiledMidiControl> midiControls;
  std::vector<LiveParam> liveParams;  // capacidade fixa; liveParamCount em uso
  std::uint32_t liveParamCount = 0;
  std::vector<std::shared_ptr<ClipStream>> streams;  // posse dos rings

  model::TempoMap tempo;
  std::uint32_t totalLatency = 0;

  Node& master() { return *nodes.back(); }
  Node* findNode(std::uint64_t trackId) noexcept {
    for (auto& n : nodes) {
      if (n->trackId == trackId) {
        return n.get();
      }
    }
    return nullptr;
  }
};

}  // namespace naar::audio
