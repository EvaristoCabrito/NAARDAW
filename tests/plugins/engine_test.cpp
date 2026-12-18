// Motor com plugins VST3 de verdade: compensação de latência, saída inválida,
// teclado do computador, troca de grafo e MIDI externo (etapa 3); clips MIDI
// (etapa 5).

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <thread>

#include "audio/engine.h"
#include "audio/graph_builder.h"
#include "core/rt_check.h"
#include "model/edits.h"
#include "model/project.h"
#include "render_support.h"
#include "test_support.h"

using namespace naar;
using namespace naar::model;
using namespace naartest;

namespace {

constexpr int kRate = 48000;
constexpr std::uint32_t kBlock = 128;

struct PluginFixture {
  Project project = makeEmptyProject();
  TempFolder dir{"pdc"};
  std::map<Id, std::unique_ptr<plugins::IPluginInstance>> instances;

  Id addMedia(const Stereo& audio) {
    const auto path = dir.path() / "fonte.wav";
    writeWavFloat(path, audio, kRate, 2);
    Transaction tx(project, "mídia");
    return edits::addMedia(tx, probe(path));
  }
  Id addTrackWithClip(Id media, std::int64_t length) {
    Transaction tx(project, "trilha");
    const Id t = edits::addTrack(tx, TrackKind::Audio, "T", 99);
    Clip c;
    c.media = media;
    c.length = samplesToFlicks(length, kRate);
    edits::addClip(tx, t, c);
    return t;
  }
  Id addPlugin(Id track, const char* name) {
    auto inst = loadTestPlugin(name);
    REQUIRE(inst != nullptr);
    REQUIRE(inst->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
    Transaction tx(project, "plugin");
    PluginSlot slot;
    slot.name = name;
    const Id id = edits::insertPlugin(tx, track, 0, slot);
    instances[id] = std::move(inst);
    return id;
  }
  RenderOptions options() {
    RenderOptions o;
    o.block = kBlock;
    o.plugin = [this](Id slot) -> plugins::IPluginInstance* {
      const auto it = instances.find(slot);
      return it == instances.end() ? nullptr : it->second.get();
    };
    return o;
  }
  void resetPlugins() {
    for (auto& [id, p] : instances) {
      p->reset();
    }
  }
};

}  // namespace

TEST_CASE("PDC: plugin de 1000 amostras numa trilha fica alinhado com a outra (< -100 dB)") {
  PluginFixture f;
  const std::size_t n = kRate;
  const Stereo src = noise(n, 77);
  const Id media = f.addMedia(src);
  const Id a = f.addTrackWithClip(media, n);
  const Id b = f.addTrackWithClip(media, n);
  const Id slot = f.addPlugin(a, "naar-latency");
  REQUIRE(f.instances[slot]->latencySamples() == 1000);

  const std::size_t frames = n + 2000;
  f.project.findTrack(a)->solo = true;
  const Stereo outA = render(f.project, frames, f.options());
  f.resetPlugins();
  f.project.findTrack(a)->solo = false;
  f.project.findTrack(b)->solo = true;
  const Stereo outB = render(f.project, frames, f.options());

  // Os dois saem atrasados pela latência total, nem uma amostra a mais.
  CHECK(outA.left[1000] == src.left[0]);
  CHECK(outB.left[1000] == src.left[0]);
  CHECK(outA.left[999] == 0.0f);
  const float signal = peak(outA);
  REQUIRE(signal > 0.1f);
  const float diff = maxDifference(outA, outB);
  const double db = diff == 0.0f ? -400.0 : 20.0 * std::log10(diff / signal);
  MESSAGE("soma invertida: " << db << " dB");
  CHECK(db < -100.0);

  // As duas juntas: a soma é o dobro exato, sem pente de fase.
  f.resetPlugins();
  f.project.findTrack(b)->solo = false;
  const Stereo both = render(f.project, frames, f.options());
  float err = 0.0f;
  for (std::size_t i = 0; i < frames; ++i) {
    err = std::max(err, std::fabs(both.left[i] - 2.0f * outB.left[i]));
  }
  CHECK(err < 1e-6f);
}

TEST_CASE("PDC: cliques isolados atravessam o plugin de latência sem a trilha adormecer no meio") {
  // Entre um clique e outro a trilha fica em silêncio, mas o clique ainda está
  // na fila do plugin: a trilha só pode parar de processar depois da latência.
  PluginFixture f;
  const std::size_t n = std::size_t{kRate} * 2;
  Stereo src;
  src.left.assign(n, 0.0f);
  src.right = src.left;
  const std::vector<std::size_t> clicks = {4800, 20000, 33333, 60001, 90000};
  for (const std::size_t c : clicks) {
    src.left[c] = 0.8f;
    src.right[c] = 0.8f;
  }
  const Id a = f.addTrackWithClip(f.addMedia(src), static_cast<std::int64_t>(n));
  f.addPlugin(a, "naar-latency");
  const Stereo out = render(f.project, n + 2000, f.options());
  std::vector<std::size_t> found;
  for (std::size_t i = 0; i < out.left.size(); ++i) {
    if (out.left[i] > 0.4f) {
      found.push_back(i - 1000);
    }
  }
  CHECK(found == clicks);
}

TEST_CASE("motor: plugin que devolve NaN tem o bloco zerado, o resto segue") {
  PluginFixture f;
  const std::size_t n = kRate / 4;
  const Stereo src = noise(n, 78);
  const Id media = f.addMedia(src);
  const Id bad = f.addTrackWithClip(media, n);
  f.addTrackWithClip(media, n);
  const Id slot = f.addPlugin(bad, "naar-nan");
  f.instances[slot]->setParam(1, 1.0);  // liga o NaN
  const Stereo out = render(f.project, n, f.options());
  bool finite = true;
  for (std::size_t i = 0; i < n; ++i) {
    finite = finite && std::isfinite(out.left[i]) && std::isfinite(out.right[i]);
  }
  CHECK(finite);
  // Sobra só a trilha boa.
  CHECK(maxDifference(out, src) < 1e-6f);
}

namespace {

// Trilha só com o instrumento naar-params, que recebe o teclado do computador.
std::unique_ptr<audio::CompiledGraph> instrumentGraph(PluginFixture& f, Id track) {
  audio::GraphBuildInput in;
  in.project = &f.project;
  in.sampleRate = kRate;
  in.maxBlock = kBlock;
  in.plugin = f.options().plugin;
  in.keyboardTrack = track;
  return audio::buildGraph(in);
}

Id instrumentTrack(PluginFixture& f) {
  Id t = kNoId;
  {
    Transaction tx(f.project, "trilha");
    t = edits::addTrack(tx, TrackKind::Audio, "Instrumento", 0);
  }
  f.addPlugin(t, "naar-params");
  return t;
}

}  // namespace

TEST_CASE("motor: instrumento toca as notas do teclado sem alocar na thread de áudio") {
  PluginFixture f;
  const Id t = instrumentTrack(f);
  audio::Engine engine;
  engine.prepare(kRate, kBlock, 0);
  engine.setGraph(instrumentGraph(f, t));
  engine.setStreaming(true);  // daqui em diante este teste faz o papel da thread de áudio
  StereoBuffers out(static_cast<int>(kBlock));
  float* ptrs[2] = {out.left.data(), out.right.data()};
  engine.audioStarting({});
  const std::uint64_t before = realtimeViolations();
  float peakLeft = 0.0f;
  for (int b = 0; b < 400; ++b) {
    if (b % 40 == 0) {
      engine.noteOn(60 + (b / 40), 0.9f);
    } else if (b % 40 == 20) {
      engine.noteOff(60 + (b / 40));
    }
    std::fill(out.left.begin(), out.left.end(), 0.0f);
    std::fill(out.right.begin(), out.right.end(), 0.0f);
    {
      const rt::ScopedRealtimeThread realtime;
      engine.process(naar::platform::AudioInputBlock{}, ptrs, 2, kBlock);
    }
    for (const float s : out.left) {
      peakLeft = std::max(peakLeft, std::fabs(s));
    }
  }
  engine.allNotesOff();
  engine.audioStopped();
  engine.setStreaming(false);
  CHECK(realtimeViolations() == before);
  CHECK(peakLeft > 0.05f);
}

TEST_CASE("motor: troca de grafo com a thread de áudio rodando e depois de ela morrer") {
  PluginFixture f;
  const Id t = instrumentTrack(f);
  audio::Engine engine;
  engine.prepare(kRate, kBlock, 0);

  // Uma thread faz o papel do dispositivo: audioStarting, blocos, audioStopped.
  std::atomic<bool> stop{false};
  std::atomic<int> blocks{0};
  auto device = [&] {
    StereoBuffers out(static_cast<int>(kBlock));
    float* ptrs[2] = {out.left.data(), out.right.data()};
    engine.audioStarting({});
    while (!stop.load()) {
      engine.process(naar::platform::AudioInputBlock{}, ptrs, 2, kBlock);
      blocks.fetch_add(1);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    engine.audioStopped();
  };
  const auto waitBlocks = [&](int n) {
    while (blocks.load() < n) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };

  engine.setStreaming(true);
  std::thread audio(device);
  engine.setGraph(instrumentGraph(f, t));  // só a thread de áudio consome
  waitBlocks(20);
  CHECK(engine.appliedGeneration() == engine.requestedGeneration());
  engine.setGraph(instrumentGraph(f, t));
  waitBlocks(40);
  CHECK(engine.appliedGeneration() == engine.requestedGeneration());
  int retired = 0;
  while (engine.takeRetired() != nullptr) {
    ++retired;
  }
  CHECK(retired == 1);  // o primeiro grafo; o vazio inicial não existe

  // O dispositivo morre sozinho (sem stop() da interface) com o grafo dentro.
  engine.setGraph(instrumentGraph(f, t));
  stop.store(true);
  audio.join();
  // A interface assume a fila: o grafo entra e o anterior volta na hora.
  engine.setGraph(instrumentGraph(f, t));
  CHECK(engine.appliedGeneration() == engine.requestedGeneration());
  retired = 0;
  while (engine.takeRetired() != nullptr) {
    ++retired;
  }
  CHECK(retired == 2);
  engine.setStreaming(false);
}

namespace {

constexpr double kNsPerSample = 1e9 / kRate;

// Faz o papel do dispositivo com um relógio simulado: o callback k começa em
// k * período. A mensagem MIDI chega `ageSamples` antes do callback que a recebe.
struct MidiRig {
  PluginFixture f;
  Id track = kNoId;
  audio::Engine engine;
  std::int64_t base = audio::midiClockNow();
  std::int64_t callback = 0;
  std::uint32_t frames = kBlock;
  std::vector<float> left;
  std::vector<float> right;

  explicit MidiRig(std::uint32_t callbackFrames = kBlock) : frames(callbackFrames) {
    track = instrumentTrack(f);
    engine.prepare(kRate, kBlock, 0);
    engine.setGraph(instrumentGraph(f, track));
    engine.setStreaming(true);
    engine.audioStarting({});
    left.assign(frames, 0.0f);
    right.assign(frames, 0.0f);
  }
  ~MidiRig() {
    engine.audioStopped();
    engine.setStreaming(false);
  }
  MidiRig(const MidiRig&) = delete;
  MidiRig& operator=(const MidiRig&) = delete;

  std::int64_t startOf(std::int64_t k) const {
    return base + std::llround(static_cast<double>(k * frames) * kNsPerSample);
  }
  void send(std::uint8_t status, std::uint8_t d1, std::uint8_t d2, int ageSamples) {
    const std::int64_t at = startOf(callback) - std::llround(ageSamples * kNsPerSample);
    REQUIRE(engine.pushMidi({at, status, d1, d2}));
  }
  // Um callback; devolve a primeira amostra diferente de zero (-1 = silêncio).
  int run() {
    std::fill(left.begin(), left.end(), 0.0f);
    std::fill(right.begin(), right.end(), 0.0f);
    float* ptrs[2] = {left.data(), right.data()};
    {
      const rt::ScopedRealtimeThread realtime;
      engine.processAt(naar::platform::AudioInputBlock{}, ptrs, 2, frames, startOf(callback));
    }
    ++callback;
    for (std::uint32_t i = 0; i < frames; ++i) {
      if (left[i] != 0.0f) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }
};

}  // namespace

TEST_CASE("MIDI externo: a nota toca o instrumento com latência de exatamente um bloco") {
  MidiRig rig;
  const std::uint64_t before = realtimeViolations();
  REQUIRE(rig.run() == -1);
  // Chegadas em pontos diferentes do bloco anterior: a latência não varia.
  for (const int age : {1, 17, 64, 100, 127, 128}) {
    CAPTURE(age);
    rig.send(0x90, 60, 100, age);
    const int onset = rig.run();
    REQUIRE(onset >= 0);
    // Chegou `age` amostras antes deste callback e começou em `onset`.
    CHECK(onset + age == static_cast<int>(kBlock));
    rig.send(0x80, 60, 0, 1);
    rig.run();
    CHECK(rig.run() == -1);  // soltou
  }
  // Velocidade zero também solta.
  rig.send(0x90, 62, 90, 50);
  CHECK(rig.run() == static_cast<int>(kBlock) - 50);
  rig.send(0x90, 62, 0, 1);
  rig.run();
  CHECK(rig.run() == -1);
  CHECK(realtimeViolations() == before);
}

TEST_CASE("MIDI externo: callback maior que o bloco do motor divide os eventos no ponto certo") {
  MidiRig rig(kBlock * 2);  // o motor processa em dois pedaços de kBlock
  rig.run();
  rig.send(0x90, 60, 100, 56);
  CHECK(rig.run() == static_cast<int>(2 * kBlock) - 56);  // no segundo pedaço
}

TEST_CASE("MIDI externo: CC mapeado vira parâmetro no ponto certo, não chega como MIDI") {
  MidiRig rig;
  {
    Transaction tx(rig.f.project, "midi");
    const PluginSlot& slot = rig.f.project.findTrack(rig.track)->inserts.front();
    edits::addMidiControl(tx, rig.track, slot.id, {MidiControl::kAnyChannel, 7, 0});  // Ganho
    edits::addMidiControl(tx, rig.track, slot.id, {2, 10, 1});  // Tom, só no canal 3
  }
  rig.engine.setGraph(instrumentGraph(rig.f, rig.track));
  rig.send(0x90, 60, 100, 1);
  rig.run();
  REQUIRE(rig.run() >= 0);  // tocando com o ganho inicial

  plugins::IPluginInstance& p = *rig.f.instances.begin()->second;
  rig.send(0xB5, 7, 0, 40);  // canal 6, CC 7 = 0
  rig.run();
  const audio::CompiledGraph* g = rig.engine.currentGraph();
  REQUIRE(g != nullptr);
  REQUIRE(g->liveParamCount == 1);
  CHECK(g->liveParams[0].param == 0);
  CHECK(g->liveParams[0].offset == static_cast<std::int32_t>(kBlock) - 40);
  CHECK(g->liveParams[0].value == 0.0);
  CHECK(g->liveEvents.count == 0);  // o CC não foi para o plugin como MIDI
  CHECK(rig.run() == -1);           // ganho 0: silêncio
  // O controller (editor) acompanha o valor.
  p.idle();
  CHECK(p.paramValue(0) == doctest::Approx(0.0));
  const std::uint32_t last = rig.engine.lastController();
  CHECK((last & 0xFFFF) == (5u << 8 | 7u));
  CHECK((last >> 16) > 0);

  // Canal errado: não é o mapeamento do canal 3; passa como MIDI.
  rig.send(0xB0, 10, 64, 10);
  rig.run();
  CHECK(rig.engine.currentGraph()->liveParamCount == 0);
  CHECK(rig.engine.currentGraph()->liveEvents.count == 1);
  rig.send(0xB2, 10, 127, 10);
  rig.send(0xB2, 7, 127, 5);  // dois controladores no mesmo callback
  rig.run();
  CHECK(rig.engine.currentGraph()->liveParamCount == 2);
  CHECK(rig.run() >= 0);  // ganho de volta a 1
}
namespace {

// Começos de som: amostra diferente de zero depois de pelo menos `gap`
// amostras de silêncio.
std::vector<std::size_t> onsets(const Stereo& s, std::size_t gap) {
  std::vector<std::size_t> out;
  std::size_t quiet = gap;
  for (std::size_t i = 0; i < s.left.size(); ++i) {
    if (s.left[i] != 0.0f) {
      if (quiet >= gap) {
        out.push_back(i);
      }
      quiet = 0;
    } else {
      ++quiet;
    }
  }
  return out;
}

Id addMidiClip(PluginFixture& f, Id track, Flicks length, const std::vector<MidiNote>& notes) {
  Transaction tx(f.project, "clip MIDI");
  Clip c;
  c.kind = ClipKind::Midi;
  c.length = length;
  c.notes = notes;
  return edits::addClip(tx, track, c);
}

}  // namespace

TEST_CASE(
    "critério 3, no motor: com o andamento mudando no meio, cada nota MIDI toca na amostra do "
    "seu lugar no compasso") {
  PluginFixture f;
  const Id t = instrumentTrack(f);
  // 120 bpm: semínima = 0,5 s. Uma nota curta a cada semínima, por 6 compassos.
  constexpr Flicks kQuarter = kFlicksPerSecond / 2;
  std::vector<MidiNote> notes;
  notes.reserve(24);
  for (int i = 0; i < 24; ++i) {
    notes.push_back({kNoId, i * kQuarter, kQuarter / 4, 48 + i, 100, 0});
  }
  const Id clip = addMidiClip(f, t, 24 * kQuarter, notes);
  const auto quartersOf = [&] {
    std::vector<double> q;
    const Clip& c = *f.project.clip(clip);
    q.reserve(c.notes.size());
    for (const MidiNote& n : c.notes) {
      q.push_back(f.project.settings.tempo.quartersAt(c.origin() + n.start));
    }
    return q;
  };
  const std::vector<double> before = quartersOf();
  {
    // Compasso 3 em diante a 90 bpm; o começo a 150.
    Transaction tx(f.project, "andamento");
    const std::size_t i = edits::addTempoPoint(tx, f.project.settings.tempo.barStart(3));
    edits::setTempoPoint(tx, i, 90.0, 4, 4);
    edits::setTempoPoint(tx, 0, 150.0, 4, 4);
  }
  const std::vector<double> after = quartersOf();
  REQUIRE(after.size() == before.size());
  for (std::size_t i = 0; i < after.size(); ++i) {
    CHECK(after[i] == doctest::Approx(before[i]).epsilon(1e-9));
  }

  const TempoMap& tempo = f.project.settings.tempo;
  const auto expected = [&](std::size_t i) {
    return flicksToSamples(tempo.timeAtQuarters(static_cast<double>(i)), kRate);
  };
  const auto frames = static_cast<std::size_t>(expected(24) + kRate / 2);
  const Stereo out = render(f.project, frames, f.options());
  const std::vector<std::size_t> found = onsets(out, 64);
  REQUIRE(found.size() == 24);
  for (std::size_t i = 0; i < found.size(); ++i) {
    CAPTURE(i);
    CHECK(static_cast<std::int64_t>(found[i]) == expected(i));
  }
}

TEST_CASE("clips MIDI: a nota que atravessa a volta do loop é solta na volta; desligado sem som") {
  PluginFixture f;
  const Id t = instrumentTrack(f);
  // Loop de 1 s; a nota começa em 0,75 s e duraria 0,5 s.
  addMidiClip(f, t, 2 * kFlicksPerSecond,
              {{kNoId, kFlicksPerSecond * 3 / 4, kFlicksPerSecond / 2, 60, 100, 0}});
  RenderOptions o = f.options();
  o.loop = {true, 0, kRate};
  const Stereo out = render(f.project, std::size_t{2} * kRate, o);
  const auto from = static_cast<std::size_t>(kRate * 3 / 4);
  CHECK(out.left[from] != 0.0f);
  // Depois da volta (1 s), silêncio até a nota tocar de novo (1,75 s).
  float after = 0.0f;
  for (std::size_t i = kRate + kBlock; i < static_cast<std::size_t>(kRate) + from; ++i) {
    after = std::max(after, std::fabs(out.left[i]));
  }
  CHECK(after == 0.0f);
  CHECK(out.left[static_cast<std::size_t>(kRate) + from] != 0.0f);

  // Instrumento sem clip: nenhum som; trilha sem instrumento ignora as notas.
  PluginFixture g;
  Id plain = kNoId;
  {
    Transaction tx(g.project, "trilha");
    plain = edits::addTrack(tx, TrackKind::Audio, "Sem instrumento", 0);
  }
  addMidiClip(g, plain, kFlicksPerSecond, {{kNoId, 0, kFlicksPerSecond / 2, 60, 100, 0}});
  CHECK(peak(render(g.project, kRate, g.options())) == 0.0f);
}