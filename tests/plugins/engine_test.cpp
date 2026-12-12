// Motor da etapa 2 com plugins VST3 de verdade: compensação de latência,
// saída inválida e automação de parâmetro.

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
      engine.process(ptrs, 2, kBlock);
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
      engine.process(ptrs, 2, kBlock);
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