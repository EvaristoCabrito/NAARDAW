// Motor da etapa 2 com plugins VST3 de verdade: compensação de latência,
// saída inválida e automação de parâmetro.

#include <doctest/doctest.h>

#include <cmath>
#include <map>
#include <memory>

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
