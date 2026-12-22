#include "audio/engine.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

#include "core/log.h"
#include "core/log_codes.h"

namespace naar::audio {

// --- DelayLine e automação --------------------------------------------------------

void DelayLine::process(const float* inL, const float* inR, float* outL, float* outR, int n,
                        float g0, float g1) noexcept {
  const float step = n > 0 ? (g1 - g0) / static_cast<float>(n) : 0.0f;
  float g = g0;
  if (delay <= 0) {
    for (int i = 0; i < n; ++i) {
      g += step;
      outL[i] += inL[i] * g;
      outR[i] += inR[i] * g;
    }
    return;
  }
  const auto d = static_cast<std::size_t>(delay);
  for (int i = 0; i < n; ++i) {
    g += step;
    const float yl = left[pos];
    const float yr = right[pos];
    left[pos] = inL[i];
    right[pos] = inR[i];
    pos = pos + 1 == d ? 0 : pos + 1;
    outL[i] += yl * g;
    outR[i] += yr * g;
  }
}

double CompiledLane::valueAt(std::int64_t t) const noexcept {
  if (points.empty()) {
    return 0.0;
  }
  if (t <= points.front().t) {
    return points.front().value;
  }
  if (t >= points.back().t) {
    return points.back().value;
  }
  // Busca binária sem alocar.
  std::size_t lo = 0;
  std::size_t hi = points.size() - 1;
  while (hi - lo > 1) {
    const std::size_t mid = (lo + hi) / 2;
    if (points[mid].t <= t) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  const Point& a = points[lo];
  const Point& b = points[hi];
  if (b.t == a.t) {
    return b.value;
  }
  const double x = static_cast<double>(t - a.t) / static_cast<double>(b.t - a.t);
  return a.value + (b.value - a.value) * model::curveValue(a.curve, x);
}

std::int64_t midiClockNow() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// --- Motor ------------------------------------------------------------------------

namespace {

struct LevelContext {
  Engine* engine;
  CompiledGraph* graph;
  int begin;
};

void processLevelNode(void* context, int index) noexcept {
  auto* c = static_cast<LevelContext*>(context);
  c->engine->processNode(
      *c->graph->nodes[static_cast<std::size_t>(c->begin) + static_cast<std::size_t>(index)]);
}

float peakOf(const float* x, std::uint32_t n) noexcept {
  float p = 0.0f;
  for (std::uint32_t i = 0; i < n; ++i) {
    p = std::max(p, std::fabs(x[i]));
  }
  return p;
}

void storeMax(std::atomic<float>& a, float v) noexcept {
  if (v > a.load(std::memory_order_relaxed)) {
    a.store(v, std::memory_order_relaxed);
  }
}

// Ganho de um clip no instante t (amostras na timeline).
float clipGainAt(const ClipSource& c, std::int64_t t) noexcept {
  double g = c.gain;
  if (c.fadeIn > 0 && t - c.start < c.fadeIn) {
    g *= model::curveValue(c.fadeInCurve,
                           static_cast<double>(t - c.start) / static_cast<double>(c.fadeIn));
  }
  if (c.fadeOut > 0 && c.end - t <= c.fadeOut) {
    g *= model::curveValue(c.fadeOutCurve,
                           static_cast<double>(c.end - t) / static_cast<double>(c.fadeOut));
  }
  return static_cast<float>(g);
}

}  // namespace

Engine::Engine() {
  prepare(48000.0, 512, 0);
}

Engine::~Engine() {
  workers_.stop();
  Command c;
  while (commands_.tryPop(c)) {
    if (c.type == Command::Type::Graph) {
      delete c.graph;  // NOLINT(cppcoreguidelines-owning-memory)
    }
  }
  CompiledGraph* g = nullptr;
  while (retired_.tryPop(g)) {
    delete g;  // NOLINT(cppcoreguidelines-owning-memory)
  }
  delete current_.load();  // NOLINT(cppcoreguidelines-owning-memory)
}

void Engine::prepare(double sampleRate, std::uint32_t maxBlock, int workerThreads) {
  sampleRate_ = sampleRate;
  maxBlock_ = std::max<std::uint32_t>(maxBlock, 16);
  transport_ = plugins::TransportInfo{};
  transport_.sampleRate = sampleRate;
  if (workers_.threads() != workerThreads) {
    workers_.start(workerThreads);
  }
}

void Engine::setStreaming(bool streaming) {
  if (streaming) {
    audioFinished_.store(false);
    streaming_ = true;
  } else {
    streaming_ = false;
    applyCommands();
  }
}

bool Engine::uiOwnsCommands() const {
  return !streaming_ || audioFinished_.load(std::memory_order_acquire);
}

void Engine::setGraph(std::unique_ptr<CompiledGraph> graph) {
  graph->generation = ++requestedGeneration_;
  Command c;
  c.type = Command::Type::Graph;
  c.graph = graph.release();
  if (!commands_.tryPush(c)) {
    // Fila cheia: a interface manda grafos aos poucos; não deve acontecer.
    log::error("Fila de comandos do motor cheia; grafo descartado");
    delete c.graph;  // NOLINT(cppcoreguidelines-owning-memory)
    return;
  }
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

std::unique_ptr<CompiledGraph> Engine::takeRetired() {
  CompiledGraph* g = nullptr;
  return retired_.tryPop(g) ? std::unique_ptr<CompiledGraph>(g) : nullptr;
}

void Engine::locate(std::uint32_t epoch, std::int64_t origin, LoopRange loop) {
  Command c;
  c.type = Command::Type::Locate;
  c.epoch = epoch;
  c.origin = origin;
  c.loop = loop;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::play() {
  Command c;
  c.type = Command::Type::Play;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::stop() {
  Command c;
  c.type = Command::Type::Stop;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::setParam(std::uint64_t track, ParamKind kind, float value, std::uint64_t send) {
  Command c;
  c.type = Command::Type::Param;
  c.track = track;
  c.param = kind;
  c.value = value;
  c.send = send;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::holdLane(std::uint64_t track, const model::AutomationTarget& target, bool hold) {
  Command c;
  c.type = Command::Type::HoldLane;
  c.track = track;
  c.laneKind = target.kind;
  c.send = target.slot;
  c.paramId = target.param;
  c.hold = hold;
  if (!commands_.tryPush(c)) {
    log::code(log::kCodeQueueFull, 0, 9);
  }
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::startRecording(RecordSession* session) {
  Command c;
  c.type = Command::Type::Record;
  c.record = session;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::stopRecording() {
  Command c;
  c.type = Command::Type::StopRecord;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::calibrate(CalibrationRun* run) {
  Command c;
  c.type = Command::Type::Calibrate;
  c.calibration = run;
  commands_.tryPush(c);
  if (uiOwnsCommands()) {
    applyCommands();
  }
}

void Engine::noteOn(int note, float velocity) {
  notes_.tryPush({true, false, static_cast<std::uint8_t>(note), velocity});
}

void Engine::noteOff(int note) {
  notes_.tryPush({false, false, static_cast<std::uint8_t>(note), 0.0f});
}

void Engine::allNotesOff() {
  notes_.tryPush({false, true, 0, 0.0f});
}

void Engine::applyParam(const Command& c) noexcept {
  CompiledGraph* g = current_.load(std::memory_order_relaxed);
  if (g == nullptr) {
    return;
  }
  Node* n = g->findNode(c.track);
  if (n == nullptr) {
    return;
  }
  switch (c.param) {
    case ParamKind::Volume:
      n->volume = c.value;
      break;
    case ParamKind::Pan:
      n->pan = c.value;
      break;
    case ParamKind::SendLevel:
      for (auto& node : g->nodes) {
        for (Connection& conn : node->inputs) {
          if (conn.isSend && conn.sendId == c.send) {
            conn.level = c.value;
          }
        }
      }
      break;
  }
}

void Engine::applyHold(const Command& c) noexcept {
  CompiledGraph* g = current_.load(std::memory_order_relaxed);
  Node* n = g != nullptr ? g->findNode(c.track) : nullptr;
  if (n == nullptr) {
    return;
  }
  for (CompiledLane& lane : n->lanes) {
    const bool same =
        lane.kind == c.laneKind && (c.laneKind != model::AutomationTargetKind::PluginParam ||
                                    (lane.slot == c.send && lane.param == c.paramId));
    if (same) {
      lane.held = c.hold;
      lane.lastSent = -1.0;  // ao soltar, a curva volta a mandar o valor
    }
  }
}

void Engine::applyCommands() noexcept {
  Command c;
  while (commands_.tryPop(c)) {
    switch (c.type) {
      case Command::Type::Graph: {
        CompiledGraph* old = current_.load(std::memory_order_relaxed);
        if (old != nullptr) {
          // As teclas que os clips deixaram soando passam para o nó novo da
          // mesma trilha, que as solta no primeiro bloco.
          for (const auto& prev : old->nodes) {
            if (!prev->sounding.any()) {
              continue;
            }
            if (Node* next = c.graph->findNode(prev->trackId);
                next != nullptr && next->events.capacity > 0) {
              next->sounding = prev->sounding;
              next->releaseSounding = true;
            }
          }
        }
        current_.store(c.graph, std::memory_order_release);
        if (old != nullptr && !retired_.tryPush(old)) {
          // A interface não recolheu os anteriores: o grafo vaza em vez de
          // ser destruído na thread de áudio.
          log::code(log::kCodeQueueFull, 0, 7);
        }
        appliedGeneration_.store(c.graph->generation, std::memory_order_release);
        break;
      }
      case Command::Type::Play:
        wantPlay_ = true;
        break;
      case Command::Type::Stop:
        wantPlay_ = false;
        rolling_ = false;
        break;
      case Command::Type::Locate:
        epoch_ = c.epoch;
        map_ = PlaybackMap{c.origin, c.loop};
        k_ = 0;
        rolling_ = false;
        clickRemaining_ = 0;
        clock_.k.store(0, std::memory_order_release);
        clock_.epoch.store(epoch_, std::memory_order_release);
        position_.store(c.origin, std::memory_order_relaxed);
        break;
      case Command::Type::Param:
        applyParam(c);
        break;
      case Command::Type::HoldLane:
        applyHold(c);
        break;
      case Command::Type::Record:
        if (recording_ != nullptr) {
          finishedRecord_.store(recording_, std::memory_order_release);
        }
        recording_ = c.record;
        pendingPad_ = 0;
        pendingSkip_ = 0;
        break;
      case Command::Type::StopRecord:
        if (recording_ != nullptr) {
          finishedRecord_.store(recording_, std::memory_order_release);
          recording_ = nullptr;
        }
        break;
      case Command::Type::Calibrate:
        if (calibration_ != nullptr) {
          calibration_->done.store(true, std::memory_order_release);
        }
        calibration_ = c.calibration;
        break;
      case Command::Type::None:
        break;
    }
  }
}

void Engine::audioStarting(const platform::AudioStreamFormat& /*format*/) {
  running_.store(true);
  applyCommands();
}

void Engine::audioStopped() {
  applyCommands();
  // A calibração não termina sem áudio.
  if (calibration_ != nullptr) {
    calibration_->done.store(true, std::memory_order_release);
    calibration_ = nullptr;
  }
  roundTrip_.store(-1, std::memory_order_relaxed);
  clockLastFrames_ = 0;  // o próximo callback recomeça o relógio do vídeo
  running_.store(false);
  playing_.store(false);
  audioFinished_.store(true, std::memory_order_release);
}

void Engine::process(const platform::AudioInputBlock& input, float* const* outputs,
                     std::uint32_t channels, std::uint32_t frames) noexcept {
  processAt(input, outputs, channels, frames, midiClockNow());
}

void Engine::processAt(const platform::AudioInputBlock& input, float* const* outputs,
                       std::uint32_t channels, std::uint32_t frames, std::int64_t now) noexcept {
  const auto t0 = std::chrono::steady_clock::now();
  applyCommands();
  roundTrip_.store(input.channels != nullptr ? input.roundTrip : -1, std::memory_order_relaxed);
  processBlock(input, outputs, channels, frames, true, now);
  const std::chrono::duration<double> dt = std::chrono::steady_clock::now() - t0;
  recordLoad(dt.count(), frames);
}

void Engine::recordLoad(double seconds, std::uint32_t frames) noexcept {
  if (frames == 0) {
    return;
  }
  const double load = seconds * sampleRate_ / static_cast<double>(frames) * 100.0;
  const int bucket = std::clamp(static_cast<int>(load * 2.0), 0, kLoadBuckets - 1);
  loadHist_[static_cast<std::size_t>(bucket)].fetch_add(1, std::memory_order_relaxed);
  storeMax(loadMax_, static_cast<float>(load));
}

Engine::AudioClock Engine::audioClock() const noexcept {
  AudioClock c;
  for (;;) {
    const std::uint32_t before = clockSeq_.load(std::memory_order_acquire);
    c.sample = clockSample_.load(std::memory_order_relaxed);
    c.time = clockTime_.load(std::memory_order_relaxed);
    c.frames = clockFrames_.load(std::memory_order_relaxed);
    c.rolling = clockRolling_.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint32_t after = clockSeq_.load(std::memory_order_relaxed);
    if (before == after && (before & 1u) == 0) {
      return c;
    }
  }
}

Engine::LoadStats Engine::loadStats() const {
  LoadStats s;
  std::uint64_t total = 0;
  std::array<std::uint32_t, kLoadBuckets> h{};
  for (int i = 0; i < kLoadBuckets; ++i) {
    h[static_cast<std::size_t>(i)] = loadHist_[static_cast<std::size_t>(i)].load();
    total += h[static_cast<std::size_t>(i)];
  }
  s.blocks = total;
  s.max = loadMax_.load();
  if (total == 0) {
    return s;
  }
  std::uint64_t acc = 0;
  bool got50 = false;
  for (int i = 0; i < kLoadBuckets; ++i) {
    acc += h[static_cast<std::size_t>(i)];
    if (!got50 && acc * 2 >= total) {
      s.p50 = static_cast<float>(i + 1) / 2.0f;
      got50 = true;
    }
    if (acc * 100 >= total * 99) {
      s.p99 = static_cast<float>(i + 1) / 2.0f;
      break;
    }
  }
  return s;
}

void Engine::resetLoadStats() {
  for (auto& b : loadHist_) {
    b.store(0);
  }
  loadMax_.store(0.0f);
}

// Junta os eventos ao vivo do callback: as notas do teclado do computador no
// início dele e o MIDI externo no ponto que dá latência de exatamente um
// callback (D-051). Sem grafo, só esvazia as filas.
void Engine::collectLive(CompiledGraph* g, std::uint32_t frames, std::int64_t now) noexcept {
  using T = plugins::PluginEvent::Type;
  if (g != nullptr) {
    g->liveEvents.clear();
    g->liveParamCount = 0;
  }
  const auto add = [&](const plugins::PluginEvent& e) {
    if (g != nullptr && !g->liveEvents.push(e)) {
      log::code(log::kCodeQueueFull, e.data1, 3);
    }
  };
  Note msg;
  while (notes_.tryPop(msg)) {
    if (msg.allOff) {
      for (int note = 0; note < 128; ++note) {
        add({T::NoteOff, 0, static_cast<std::uint8_t>(note), 0, 0.0f, -1});
      }
      continue;
    }
    add({msg.on ? T::NoteOn : T::NoteOff, 0, msg.note, 0, msg.velocity, -1});
  }

  const double samplesPerNs = sampleRate_ * 1e-9;
  const auto last = static_cast<std::int64_t>(std::max<std::uint32_t>(frames, 1)) - 1;
  MidiInput m;
  while (midiIn_.tryPop(m)) {
    // O callback anterior cobriu `frames` amostras até `now`: a mensagem que
    // chegou d antes de now entra em frames - d. Atrasos maiores (callback
    // atrasado, fila cheia) entram no início do bloco.
    const auto age = std::llround(static_cast<double>(now - m.time) * samplesPerNs);
    const auto offset = static_cast<std::int32_t>(
        std::clamp<std::int64_t>(static_cast<std::int64_t>(frames) - age, 0, last));
    const auto channel = static_cast<std::uint8_t>(m.status & 0x0F);
    const float v1 = static_cast<float>(m.data1 & 0x7F) / 127.0f;
    const float v2 = static_cast<float>(m.data2 & 0x7F) / 127.0f;
    switch (m.status & 0xF0) {
      case 0x90:
        if (m.data2 != 0) {
          add({T::NoteOn, channel, m.data1, offset, v2, -1});
          break;
        }
        [[fallthrough]];  // nota com velocidade 0 = soltar
      case 0x80:
        add({T::NoteOff, channel, m.data1, offset, v2, -1});
        break;
      case 0xB0: {
        controllerCount_ = (controllerCount_ + 1) & 0xFFFF;
        lastController_.store(std::max<std::uint32_t>(controllerCount_, 1) << 16 |
                                  static_cast<std::uint32_t>(channel) << 8 | (m.data1 & 0x7F),
                              std::memory_order_relaxed);
        bool mapped = false;
        if (g != nullptr) {
          for (const CompiledMidiControl& c : g->midiControls) {
            if (c.controller != m.data1 || (c.channel >= 0 && c.channel != channel)) {
              continue;
            }
            mapped = true;
            if (g->liveParamCount < g->liveParams.size()) {
              g->liveParams[g->liveParamCount++] = {c.node, c.insert, c.param, offset, v2};
            } else {
              log::code(log::kCodeQueueFull, c.param, 5);
            }
          }
        }
        if (!mapped) {
          add({T::ControlChange, channel, m.data1, offset, v2, -1});
        }
        break;
      }
      case 0xE0: {
        const int bend = (m.data1 & 0x7F) | ((m.data2 & 0x7F) << 7);
        add({T::PitchBend, channel, 0, offset, static_cast<float>(bend) / 16383.0f, -1});
        break;
      }
      case 0xD0:
        add({T::ChannelPressure, channel, 0, offset, v1, -1});
        break;
      case 0xA0:
        add({T::PolyPressure, channel, m.data1, offset, v2, -1});
        break;
      default:
        break;  // program change, sysex e tempo real ficam de fora
    }
  }
  if (g == nullptr) {
    return;
  }
  // Ordem por deslocamento, estável (chegam quase em ordem; sem alocar).
  plugins::PluginEvent* e = g->liveEvents.data;
  for (std::uint32_t i = 1; i < g->liveEvents.count; ++i) {
    const plugins::PluginEvent x = e[i];
    std::uint32_t j = i;
    while (j > 0 && e[j - 1].sampleOffset > x.sampleOffset) {
      e[j] = e[j - 1];
      --j;
    }
    e[j] = x;
  }
}

// Os eventos e parâmetros ao vivo que caem em [from, from + len) do callback,
// com deslocamento desde o início do bloco.
void Engine::sliceLive(CompiledGraph& g, std::uint32_t from, std::uint32_t len) noexcept {
  g.blockEvents.clear();
  const auto lo = static_cast<std::int32_t>(from);
  const auto hi = static_cast<std::int32_t>(from + len);
  for (std::uint32_t i = 0; i < g.liveEvents.count; ++i) {
    plugins::PluginEvent e = g.liveEvents.data[i];
    if (e.sampleOffset >= lo && e.sampleOffset < hi) {
      e.sampleOffset -= lo;
      g.blockEvents.push(e);
    }
  }
  for (std::uint32_t i = 0; i < g.liveParamCount; ++i) {
    const LiveParam& p = g.liveParams[i];
    if (p.offset < lo || p.offset >= hi || p.node < 0 ||
        static_cast<std::size_t>(p.node) >= g.nodes.size()) {
      continue;
    }
    Node& node = *g.nodes[static_cast<std::size_t>(p.node)];
    if (p.insert < 0 || static_cast<std::size_t>(p.insert) >= node.inserts.size()) {
      continue;
    }
    if (!node.inserts[static_cast<std::size_t>(p.insert)].params.push(
            {p.param, p.offset - lo, p.value})) {
      log::code(log::kCodeQueueFull, p.param, 6);
    }
    node.silentSamples = 0;  // o plugin acorda para receber o parâmetro
    node.suspended = false;
  }
}

void Engine::fillTransport(const CompiledGraph& g) noexcept {
  const auto rate = static_cast<std::int64_t>(sampleRate_);
  const Flicks t = samplesToFlicks(blockPos_, rate);
  const model::TempoPoint& tp = g.tempo.at(t);
  transport_.sampleRate = sampleRate_;
  transport_.playing = rolling_;
  transport_.tempo = tp.bpm;
  transport_.timeSigNumerator = tp.numerator;
  transport_.timeSigDenominator = tp.denominator;
  transport_.samplePosition = blockPos_;
  transport_.ppqPosition = g.tempo.quartersAt(t);
  transport_.barStartPpq = g.tempo.barStartQuarters(t);
  transport_.looping = map_.loop.active(map_.origin);
  if (transport_.looping) {
    transport_.loopStartPpq = g.tempo.quartersAt(samplesToFlicks(map_.loop.start, rate));
    transport_.loopEndPpq = g.tempo.quartersAt(samplesToFlicks(map_.loop.end, rate));
  }
}

void Engine::processBlock(const platform::AudioInputBlock& input, float* const* outputs,
                          std::uint32_t channels, std::uint32_t frames, bool live,
                          std::int64_t now) noexcept {
  CompiledGraph* g = current_.load(std::memory_order_relaxed);
  if (wantPlay_ && !rolling_ && epoch_ != 0 &&
      clock_.readyEpoch.load(std::memory_order_acquire) == epoch_) {
    rolling_ = true;
  }
  playing_.store(wantPlay_, std::memory_order_relaxed);
  waiting_.store(wantPlay_ && !rolling_, std::memory_order_relaxed);
  callbackFrames_ = frames;
  if (live) {
    // O callback acorda com atraso variável (fração de ms), e a imagem a 60 qps
    // num monitor de 60 Hz pularia e repetiria quadros com esse tremor. O
    // instante publicado segue o previsto pelas amostras entregues, corrigido
    // aos poucos pelo medido. Um salto (dispositivo parado ou reiniciado) é
    // aceito direto.
    const double measured = static_cast<double>(now);
    const double expected =
        clockSmoothNs_ + static_cast<double>(clockLastFrames_) * 1e9 / sampleRate_;
    const double error = measured - expected;
    clockSmoothNs_ =
        clockLastFrames_ == 0 || std::abs(error) > 4e6 ? measured : expected + error / 32.0;
    clockLastFrames_ = frames;
    // Seqlock: ímpar enquanto escreve.
    const std::uint32_t seq = clockSeq_.load(std::memory_order_relaxed);
    clockSeq_.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    clockSample_.store(map_.positionAt(k_), std::memory_order_relaxed);
    clockTime_.store(std::llround(clockSmoothNs_), std::memory_order_relaxed);
    clockFrames_.store(frames, std::memory_order_relaxed);
    clockRolling_.store(rolling_, std::memory_order_relaxed);
    clockSeq_.store(seq + 2, std::memory_order_release);
  }
  if (live) {
    collectLive(g, frames, now);
  } else if (g != nullptr) {
    g->liveEvents.clear();
    g->liveParamCount = 0;
  }
  std::uint32_t done = 0;
  while (done < frames) {
    std::uint32_t len = std::min(frames - done, maxBlock_);
    if (rolling_) {
      len = static_cast<std::uint32_t>(std::min<std::int64_t>(len, map_.runLength(k_)));
    }
    blockPos_ = map_.positionAt(k_);
    blockFrames_ = len;
    inCount_ = input.channels != nullptr ? std::min(input.count, kMaxInputs) : 0;
    inRoundTrip_ = input.roundTrip;
    for (std::uint32_t c = 0; c < inCount_; ++c) {
      inSub_[c] = input.channels[c] + done;
    }
    float* sub[8] = {};
    const std::uint32_t ch = std::min<std::uint32_t>(channels, 8);
    for (std::uint32_t c = 0; c < ch; ++c) {
      sub[c] = outputs[c] + done;
      std::fill_n(sub[c], len, 0.0f);
    }
    if (g != nullptr && !g->nodes.empty()) {
      sliceLive(*g, done, len);
      recordMidi(*g);
      fillTransport(*g);
      runGraph(*g, len);
      Node& m = g->master();
      if (ch >= 2) {
        std::copy_n(m.post[0], len, sub[0]);
        std::copy_n(m.post[1], len, sub[1]);
      } else if (ch == 1) {
        for (std::uint32_t i = 0; i < len; ++i) {
          sub[0][i] = 0.5f * (m.post[0][i] + m.post[1][i]);
        }
      }
      if (!live && tap_ != nullptr) {
        tap_->block(*g, len);
      }
    }
    if (rolling_ && metronome_.load(std::memory_order_relaxed)) {
      renderMetronome(sub, ch, len);
    }
    recordBlock(g, len);
    if (live) {
      calibrationBlock(sub, ch, len);
      streamFrames_ += len;
    }
    if (rolling_) {
      k_ += len;
      clock_.k.store(k_, std::memory_order_release);
    }
    done += len;
  }
  inCount_ = 0;
  position_.store(map_.positionAt(k_), std::memory_order_relaxed);
}

void Engine::runGraph(CompiledGraph& g, std::uint32_t /*frames*/) noexcept {
  for (const auto& [begin, end] : g.levels) {
    const int count = end - begin;
    if (count > 1 && workers_.threads() > 0) {
      LevelContext ctx{this, &g, begin};
      workers_.run(count, &processLevelNode, &ctx);
    } else {
      for (int i = begin; i < end; ++i) {
        processNode(*g.nodes[static_cast<std::size_t>(i)]);
      }
    }
  }
}

void Engine::readClips(Node& node) noexcept {
  const std::int64_t pos = blockPos_;
  const auto n = static_cast<int>(blockFrames_);
  const std::int64_t end = pos + n;
  for (const ClipSource& c : node.clips) {
    if (c.start >= end || c.end <= pos) {
      continue;
    }
    const ClipStream::ReadResult r =
        c.stream->read(epoch_, k_, n, node.clipTmp[0], node.clipTmp[1]);
    if (r == ClipStream::ReadResult::Underrun || r == ClipStream::ReadResult::NotReady) {
      node.diskUnderruns.fetch_add(1, std::memory_order_relaxed);
      diskUnderruns_.fetch_add(1, std::memory_order_relaxed);
    }
    const int from = static_cast<int>(std::max<std::int64_t>(0, c.start - pos));
    const int to = static_cast<int>(std::min<std::int64_t>(n, c.end - pos));
    const bool plain = c.gain == 1.0f && (c.fadeIn == 0 || pos + from - c.start >= c.fadeIn) &&
                       (c.fadeOut == 0 || c.end - (pos + to) >= c.fadeOut);
    for (int i = from; i < to; ++i) {
      const float gain = plain ? 1.0f : clipGainAt(c, pos + i);
      node.buf[0][i] += node.clipTmp[0][i] * gain;
      node.buf[1][i] += node.clipTmp[1][i] * gain;
    }
  }
}

void Engine::mixInputs(Node& node) noexcept {
  CompiledGraph* g = current_.load(std::memory_order_relaxed);
  const auto n = static_cast<int>(blockFrames_);
  for (Connection& conn : node.inputs) {
    Node& src = *g->nodes[static_cast<std::size_t>(conn.source)];
    const float g0 = conn.current;
    const float g1 = src.audible ? conn.level : 0.0f;
    conn.current = g1;
    float* const* in = conn.preFader ? src.pre : src.post;
    conn.delay.process(in[0], in[1], node.buf[0], node.buf[1], n, g0, g1);
  }
}

bool Engine::emitAutomation(Node& node) noexcept {
  if (!rolling_) {
    return false;
  }
  bool sent = false;
  const std::int64_t pos = blockPos_;
  const auto n = static_cast<std::int64_t>(blockFrames_);
  for (CompiledLane& lane : node.lanes) {
    if (lane.kind != model::AutomationTargetKind::PluginParam || lane.insert < 0 ||
        lane.points.empty() || lane.held) {
      continue;
    }
    plugins::ParamChangeBuffer& out = node.inserts[static_cast<std::size_t>(lane.insert)].params;
    const auto push = [&](std::int64_t offset, double v) {
      if (v == lane.lastSent) {
        return;
      }
      if (!out.push({lane.param, static_cast<std::int32_t>(offset), v})) {
        log::code(log::kCodeQueueFull, lane.param, 4);
      }
      lane.lastSent = v;
      sent = true;
    };
    push(0, lane.valueAt(pos));
    // Pontos dentro do bloco, com deslocamento exato; curvas não lineares em
    // pedaços de 64 amostras (o plugin interpola linearmente entre pontos).
    std::int64_t next = 64;
    for (const CompiledLane::Point& p : lane.points) {
      if (p.t <= pos) {
        continue;
      }
      if (p.t >= pos + n) {
        break;
      }
      while (next < p.t - pos) {
        push(next, lane.valueAt(pos + next));
        next += 64;
      }
      push(p.t - pos, p.value);
      next = p.t - pos + 64;
    }
    while (next < n - 1) {
      push(next, lane.valueAt(pos + next));
      next += 64;
    }
    push(n - 1, lane.valueAt(pos + n - 1));
  }
  return sent;
}

void Engine::gatherEvents(Node& node) noexcept {
  using T = plugins::PluginEvent::Type;
  if (node.events.capacity == 0) {
    return;
  }
  node.events.clear();
  const auto push = [&](const plugins::PluginEvent& e) {
    if (!node.events.push(e)) {
      log::code(log::kCodeQueueFull, e.data1, 8);
    }
  };
  const std::int64_t pos = blockPos_;
  const auto n = static_cast<std::int64_t>(blockFrames_);
  // Tempo pulou (posicionar, volta do loop), parou ou o grafo mudou: solta.
  if (node.sounding.any() && (!rolling_ || node.releaseSounding || pos != node.nextNotePos)) {
    for (int ch = 0; ch < 16; ++ch) {
      for (int key = 0; key < 128; ++key) {
        if (node.sounding.test(ch, key)) {
          push({T::NoteOff, static_cast<std::uint8_t>(ch), static_cast<std::uint8_t>(key), 0, 0.0f,
                -1});
        }
      }
    }
    node.sounding = SoundingNotes{};
  }
  node.releaseSounding = false;
  if (rolling_ && !node.noteEvents.empty()) {
    // Primeiro evento em pos ou depois (busca binária, sem alocar).
    std::size_t lo = 0;
    std::size_t hi = node.noteEvents.size();
    while (lo < hi) {
      const std::size_t mid = (lo + hi) / 2;
      if (node.noteEvents[mid].t < pos) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    for (std::size_t i = lo; i < node.noteEvents.size() && node.noteEvents[i].t < pos + n; ++i) {
      const ClipNoteEvent& e = node.noteEvents[i];
      const auto offset = static_cast<std::int32_t>(e.t - pos);
      using K = ClipNoteEvent::Kind;
      if (e.kind == K::On) {
        push({T::NoteOn, e.channel, e.key, offset, e.value, e.noteId});
        node.sounding.set(e.channel, e.key, true);
      } else if (!node.sounding.test(e.channel, e.key)) {
        // A nota que começou antes de posicionar fica muda: nem expressão
        // nem soltar.
        continue;
      } else if (e.kind == K::Expression) {
        plugins::PluginEvent x{T::NoteExpression, e.channel, e.key, offset, e.value, e.noteId};
        x.expression = e.expression;
        push(x);
      } else {
        push({T::NoteOff, e.channel, e.key, offset, 0.0f, e.noteId});
        node.sounding.set(e.channel, e.key, false);
      }
    }
  }
  node.nextNotePos = rolling_ ? pos + n : -1;
  if (node.receivesKeyboard) {
    CompiledGraph* g = current_.load(std::memory_order_relaxed);
    for (std::uint32_t i = 0; i < g->blockEvents.count; ++i) {
      push(g->blockEvents.data[i]);
    }
    // Junta as duas listas por deslocamento (estável; poucas por bloco).
    plugins::PluginEvent* e = node.events.data;
    for (std::uint32_t i = 1; i < node.events.count; ++i) {
      const plugins::PluginEvent x = e[i];
      std::uint32_t j = i;
      while (j > 0 && e[j - 1].sampleOffset > x.sampleOffset) {
        e[j] = e[j - 1];
        --j;
      }
      e[j] = x;
    }
  }
}

// Os eventos do nó e, depois de cada expressão de nota, o ParamMod de cada
// rota do insert com essa fonte (etapa 9).
const plugins::EventBuffer* Engine::withPolyMods(Node& node, const InsertSlot& ins) noexcept {
  using T = plugins::PluginEvent::Type;
  plugins::EventBuffer& out = node.modEvents;
  out.clear();
  bool full = false;
  for (std::uint32_t i = 0; i < node.events.count; ++i) {
    const plugins::PluginEvent& e = node.events.data[i];
    full = !out.push(e) || full;
    if (e.type != T::NoteExpression) {
      continue;
    }
    for (const CompiledPolyMod& m : ins.polyMods) {
      if (m.source != e.expression) {
        continue;
      }
      plugins::PluginEvent mod = e;
      mod.type = T::ParamMod;
      mod.param = m.param;
      mod.value = static_cast<float>(
          std::clamp(m.depth * noteExpressionAmount(e.expression, e.value), -1.0, 1.0));
      full = !out.push(mod) || full;
    }
  }
  if (full) {
    log::code(log::kCodeQueueFull, static_cast<std::int64_t>(ins.slotId), 10);
  }
  return &out;
}

void Engine::runInserts(Node& node) noexcept {
  const auto n = static_cast<int>(blockFrames_);
  for (InsertSlot& ins : node.inserts) {
    plugins::ProcessBlock b;
    b.inputs = node.buf;
    b.numInputChannels = 2;
    b.outputs = node.scratch;
    b.numOutputChannels = 2;
    b.numFrames = n;
    b.inEvents = ins.instrument && node.events.capacity > 0 ? &node.events : nullptr;
    if (b.inEvents != nullptr && !ins.polyMods.empty()) {
      b.inEvents = withPolyMods(node, ins);
    }
    b.inParams = &ins.params;
    b.transport = &transport_;
    ins.plugin->process(b);
    for (int c = 0; c < 2; ++c) {
      for (int i = 0; i < n; ++i) {
        if (!std::isfinite(node.scratch[c][i])) {
          std::fill_n(node.scratch[c], n, 0.0f);
          node.nonFinite.fetch_add(1, std::memory_order_relaxed);
          nonFinite_.fetch_add(1, std::memory_order_relaxed);
          log::code(log::kCodePluginNonFinite, c, static_cast<std::int64_t>(ins.slotId));
          break;
        }
      }
    }
    std::swap(node.buf[0], node.scratch[0]);
    std::swap(node.buf[1], node.scratch[1]);
    ins.params.clear();
  }
}

void Engine::applyFader(Node& node) noexcept {
  const auto n = static_cast<int>(blockFrames_);
  const std::int64_t pos = blockPos_;
  // Faixa que toca: tem pontos e não está sendo gravada (segurada).
  const auto plays = [&](int lane) {
    return lane >= 0 && !node.lanes[static_cast<std::size_t>(lane)].points.empty() &&
           !node.lanes[static_cast<std::size_t>(lane)].held;
  };
  const bool automated = rolling_ && (plays(node.volumeLane) || plays(node.panLane));
  const auto gainsAt = [&](std::int64_t t, float* gl, float* gr) {
    float vol = node.volume;
    float pan = node.pan;
    if (automated && plays(node.volumeLane)) {
      const CompiledLane& l = node.lanes[static_cast<std::size_t>(node.volumeLane)];
      vol = model::dbToGain(model::normalizedToVolume(l.valueAt(t)));
    }
    if (automated && plays(node.panLane)) {
      const CompiledLane& l = node.lanes[static_cast<std::size_t>(node.panLane)];
      pan = model::normalizedToPan(l.valueAt(t));
    }
    float l = 1.0f;
    float r = 1.0f;
    model::panGains(pan, &l, &r);
    const float a = node.audible ? 1.0f : 0.0f;
    *gl = vol * l * a;
    *gr = vol * r * a;
  };
  const int chunk = automated ? 64 : n;
  for (int start = 0; start < n; start += chunk) {
    const int len = std::min(chunk, n - start);
    float tl = 0.0f;
    float tr = 0.0f;
    gainsAt(pos + start + len, &tl, &tr);
    const float sl = (tl - node.appliedL) / static_cast<float>(len);
    const float sr = (tr - node.appliedR) / static_cast<float>(len);
    float gl = node.appliedL;
    float gr = node.appliedR;
    for (int i = start; i < start + len; ++i) {
      gl += sl;
      gr += sr;
      node.post[0][i] = node.buf[0][i] * gl;
      node.post[1][i] = node.buf[1][i] * gr;
    }
    node.appliedL = tl;
    node.appliedR = tr;
  }
  storeMax(node.peakL, peakOf(node.post[0], blockFrames_));
  storeMax(node.peakR, peakOf(node.post[1], blockFrames_));
}

void Engine::monitorInput(Node& node) noexcept {
  const auto ch = static_cast<std::uint32_t>(node.inputChannel);
  if (node.inputChannel < 0 || ch >= inCount_) {
    return;
  }
  const float* l = inSub_[ch];
  const float* r = node.inputStereo && ch + 1 < inCount_ ? inSub_[ch + 1] : l;
  for (std::uint32_t i = 0; i < blockFrames_; ++i) {
    node.buf[0][i] += l[i];
    node.buf[1][i] += r[i];
  }
}

void Engine::recordMidi(const CompiledGraph& g) noexcept {
  RecordSession* r = recording_;
  if (r == nullptr || !r->recordMidi || !rolling_) {
    return;
  }
  using T = plugins::PluginEvent::Type;
  // A nota toca no bloco seguinte ao que ela chegou (collectLive) e sai pela
  // latência do PDC e da saída: o músico ouvia a timeline essa soma antes.
  const std::int64_t heard = static_cast<std::int64_t>(callbackFrames_) +
                             static_cast<std::int64_t>(g.totalLatency) +
                             outputLatency_.load(std::memory_order_relaxed);
  using K = RecordedMidi::Kind;
  for (std::uint32_t i = 0; i < g.blockEvents.count; ++i) {
    const plugins::PluginEvent& e = g.blockEvents.data[i];
    RecordedMidi m;
    switch (e.type) {
      case T::NoteOn:
      case T::NoteOff:
        m.kind = K::Note;
        break;
      case T::PitchBend:
        m.kind = K::Bend;
        break;
      case T::ChannelPressure:
        m.kind = K::ChannelPressure;
        break;
      case T::PolyPressure:
        m.kind = K::KeyPressure;
        break;
      case T::ControlChange:
        if (e.data1 != 74) {
          continue;
        }
        m.kind = K::Brightness;
        break;
      default:
        continue;
    }
    m.pos = blockPos_ + e.sampleOffset - heard;
    m.channel = e.channel;
    m.key = e.data1;
    m.on = e.type == T::NoteOn;
    m.velocity = e.value;
    if (!r->midi.tryPush(m)) {
      r->midiOverflows.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void Engine::recordBlock(const CompiledGraph* g, std::uint32_t frames) noexcept {
  RecordSession* r = recording_;
  if (r == nullptr || !rolling_) {
    return;
  }
  const bool known = inRoundTrip_ >= 0 && inCount_ > 0;
  if (known) {
    const std::int64_t offset = static_cast<std::int64_t>(g != nullptr ? g->totalLatency : 0) +
                                inRoundTrip_ + inputCalibration_.load(std::memory_order_relaxed);
    if (!r->started.load(std::memory_order_relaxed)) {
      recordOffset_ = offset;
      r->start.store(blockPos_ - offset, std::memory_order_relaxed);
      r->started.store(true, std::memory_order_release);
    } else if (offset != recordOffset_) {
      // A ida e volta ou o PDC mudou: a mesma amostra de entrada agora vale
      // outro lugar. Mais atraso: pula amostras; menos: põe silêncio.
      if (offset > recordOffset_) {
        pendingSkip_ += offset - recordOffset_;
      } else {
        pendingPad_ += recordOffset_ - offset;
      }
      recordOffset_ = offset;
    }
  } else if (!r->started.load(std::memory_order_relaxed)) {
    return;  // a entrada ainda se formando: a gravação começa quando ela chegar
  } else {
    r->inputGaps.fetch_add(1, std::memory_order_relaxed);
  }
  const auto pad = static_cast<std::uint32_t>(std::min<std::int64_t>(pendingPad_, 1 << 20));
  const auto skip =
      known ? static_cast<std::uint32_t>(std::min<std::int64_t>(pendingSkip_, frames)) : 0u;
  const std::uint32_t total = pad + frames - skip;
  for (RecordTake& take : r->takes) {
    const int chs = take.channels();
    const auto c0 = static_cast<std::uint32_t>(take.inputChannel);
    const float* l = known && c0 < inCount_ ? inSub_[c0] : nullptr;
    const float* rr = take.stereo && known && c0 + 1 < inCount_ ? inSub_[c0 + 1] : l;
    const bool ok = take.ring->write(static_cast<std::size_t>(total) * chs, [&](std::size_t i) {
      const auto frame = static_cast<std::uint32_t>(i / static_cast<std::size_t>(chs));
      if (frame < pad || l == nullptr) {
        return 0.0f;
      }
      const std::uint32_t at = skip + frame - pad;
      return (i % static_cast<std::size_t>(chs)) == 0 ? l[at] : rr[at];
    });
    if (!ok) {
      r->overflows.fetch_add(1, std::memory_order_relaxed);
    }
    take.ring->notePeak();
  }
  pendingPad_ -= pad;
  pendingSkip_ -= skip;
  r->frames.fetch_add(total, std::memory_order_release);
}

void Engine::calibrationBlock(float* const* outputs, std::uint32_t channels,
                              std::uint32_t frames) noexcept {
  CalibrationRun* run = calibration_;
  if (run == nullptr || inCount_ == 0 || inRoundTrip_ < 0) {
    return;
  }
  if (!run->started) {
    // O impulso na primeira amostra deste bloco, em todos os canais.
    run->started = true;
    run->impulseAt = streamFrames_;
    run->alignedStart = streamFrames_ - inRoundTrip_;
    for (std::uint32_t c = 0; c < channels; ++c) {
      outputs[c][0] += 0.5f;
    }
  }
  // A entrada guardada em ordem: o índice alinhado continua de onde parou.
  const auto n =
      static_cast<std::uint32_t>(std::min<std::size_t>(frames, run->buffer.size() - run->filled));
  for (std::uint32_t i = 0; i < n; ++i) {
    float v = 0.0f;
    for (std::uint32_t c = 0; c < inCount_; ++c) {
      v += inSub_[c][i];
    }
    run->buffer[run->filled + i] = v;
  }
  run->filled += n;
  if (run->filled == run->buffer.size()) {
    calibration_ = nullptr;
    run->done.store(true, std::memory_order_release);
  }
}

void Engine::processNode(Node& node) noexcept {
  const std::uint32_t n = blockFrames_;
  std::fill_n(node.buf[0], n, 0.0f);
  std::fill_n(node.buf[1], n, 0.0f);
  if (node.kind == NodeKind::Track) {
    if (rolling_) {
      readClips(node);
    }
    monitorInput(node);
  } else {
    mixInputs(node);
  }
  gatherEvents(node);
  bool inputActive =
      peakOf(node.buf[0], n) > 0.0f || peakOf(node.buf[1], n) > 0.0f || node.events.count > 0;
  for (const InsertSlot& ins : node.inserts) {
    // O plugin pediu para rodar (uma edição no editor dele, por exemplo).
    if (ins.plugin->takeProcessRequest()) {
      inputActive = true;
    }
  }
  // A automação que mudou acorda a trilha: o plugin segue a curva (e o
  // editor dele mostra) mesmo sem som passando.
  if (emitAutomation(node)) {
    inputActive = true;
  }
  if (inputActive) {
    node.silentSamples = 0;
    node.suspended = false;
  }
  if (!node.suspended && !node.inserts.empty()) {
    runInserts(node);
    const bool outputActive = peakOf(node.buf[0], n) > 0.0f || peakOf(node.buf[1], n) > 0.0f;
    if (!inputActive && !outputActive) {
      // Cauda: entrada e saída em silêncio por mais que a latência da cadeia
      // somada à maior cauda (o que entrou ainda pode estar na fila do plugin).
      node.silentSamples += n;
      if (node.maxTail != UINT32_MAX &&
          node.silentSamples > static_cast<std::int64_t>(node.maxTail) +
                                   static_cast<std::int64_t>(node.chainLatency) + n) {
        node.suspended = true;
      }
    } else if (outputActive) {
      node.silentSamples = 0;
    }
  }
  if (node.needsPre) {
    // pre[] aponta para o resultado da cadeia (buf pode ter trocado com scratch).
    node.pre[0] = node.buf[0];
    node.pre[1] = node.buf[1];
  }
  applyFader(node);
}

void Engine::renderMetronome(float* const* outputs, std::uint32_t channels,
                             std::uint32_t frames) noexcept {
  CompiledGraph* g = current_.load(std::memory_order_relaxed);
  if (g == nullptr || channels == 0) {
    return;
  }
  const auto rate = static_cast<std::int64_t>(sampleRate_);
  // A saída deste bloco é a timeline de PDC amostras atrás: o clique junto.
  const std::int64_t pos = blockPos_ - static_cast<std::int64_t>(g->totalLatency);
  const Flicks t0 = samplesToFlicks(std::max<std::int64_t>(pos, 0), rate);
  const Flicks t1 = samplesToFlicks(std::max<std::int64_t>(pos + frames, 0), rate);
  const model::TempoPoint& tp = g->tempo.at(t0);
  const double beat = 4.0 / static_cast<double>(tp.denominator);
  const double q0 = g->tempo.quartersAt(t0);
  const double q1 = g->tempo.quartersAt(t1);
  double qb = std::ceil(q0 / beat - 1e-9) * beat;
  const int clickLen = static_cast<int>(sampleRate_ * 0.03);
  std::uint32_t i = 0;
  const auto renderUntil = [&](std::uint32_t stop) {
    for (; i < stop; ++i) {
      if (clickRemaining_ <= 0) {
        continue;
      }
      const double env = static_cast<double>(clickRemaining_) / clickLen;
      const auto s =
          static_cast<float>(0.5 * env * env * std::sin(clickPhase_ * 2.0 * std::numbers::pi));
      clickPhase_ += clickFreq_ / sampleRate_;
      --clickRemaining_;
      for (std::uint32_t c = 0; c < std::min<std::uint32_t>(channels, 2); ++c) {
        outputs[c][i] += s;
      }
    }
  };
  while (qb < q1) {
    const Flicks tb = g->tempo.timeAtQuarters(qb);
    const std::int64_t offset =
        std::clamp<std::int64_t>(flicksToSamples(tb, rate) - pos, 0, frames - 1);
    renderUntil(static_cast<std::uint32_t>(offset));
    const bool downbeat = std::fabs(g->tempo.barStartQuarters(tb) - qb) < 1e-6;
    clickFreq_ = downbeat ? 1500.0 : 1000.0;
    clickPhase_ = 0.0;
    clickRemaining_ = clickLen;
    qb += beat;
  }
  renderUntil(frames);
}

void Engine::waitForDisk(CompiledGraph& g, std::uint32_t frames) {
  if (!wantPlay_) {
    return;
  }
  // Pré-carga da época.
  for (int i = 0;
       i < 20000 && epoch_ != 0 && clock_.readyEpoch.load(std::memory_order_acquire) != epoch_;
       ++i) {
    Sleep(1);
  }
  const std::int64_t pos = map_.positionAt(k_);
  const std::int64_t end = pos + frames;
  for (auto& node : g.nodes) {
    for (const ClipSource& c : node->clips) {
      if (c.start >= end || c.end <= pos) {
        continue;
      }
      for (int i = 0; i < 20000; ++i) {
        if (c.stream->epoch() == epoch_ &&
            c.stream->writeK() >= k_ + static_cast<std::int64_t>(frames)) {
          break;
        }
        Sleep(1);
      }
    }
  }
}

void Engine::renderOffline(float* const* outputs, std::uint32_t channels, std::uint32_t frames) {
  offline_ = true;
  applyCommands();
  std::uint32_t done = 0;
  while (done < frames) {
    std::uint32_t n = std::min(frames - done, maxBlock_);
    CompiledGraph* g = current_.load(std::memory_order_relaxed);
    if (g != nullptr) {
      waitForDisk(*g, n);
      if (rolling_ || wantPlay_) {
        n = static_cast<std::uint32_t>(std::min<std::int64_t>(n, map_.runLength(k_)));
      }
    }
    float* sub[8] = {};
    for (std::uint32_t c = 0; c < std::min<std::uint32_t>(channels, 8); ++c) {
      sub[c] = outputs[c] + done;
    }
    processBlock(platform::AudioInputBlock{}, sub, channels, n, false, 0);
    done += n;
  }
  offline_ = false;
}

}  // namespace naar::audio
