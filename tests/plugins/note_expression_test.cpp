// Expressão por nota (etapa 9): a expressão das notas dos clips MIDI chega aos
// instrumentos na amostra do ponto: Note Expression no VST3 (volume e
// afinação, os tipos que o controller anuncia) e CLAP_EVENT_NOTE_EXPRESSION
// no CLAP; a modulação polifônica vira CLAP_EVENT_PARAM_MOD só na nota. Os
// plugins naar-params aplicam isso ao seno da nota que soa, comparado com o
// mesmo projeto sem expressão. Também com o plugin no naar-plughost.exe.

#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "model/edits.h"
#include "model/project.h"
#include "render_support.h"
#include "sandbox/sandboxed_instance.h"
#include "test_support.h"

using namespace naar;
using namespace naar::model;
using namespace naartest;

namespace {

constexpr int kRate = 48000;
constexpr std::uint32_t kBlock = 128;

Flicks seconds(double s) {
  return static_cast<Flicks>(std::llround(s * static_cast<double>(kFlicksPerSecond)));
}
std::size_t sampleAt(double s) {
  return static_cast<std::size_t>(flicksToSamples(seconds(s), kRate));
}

enum class Host : std::uint8_t { Vst3, Clap, Vst3Isolated, ClapIsolated };

const char* hostName(Host h) {
  switch (h) {
    case Host::Vst3:
      return "VST3";
    case Host::Clap:
      return "CLAP";
    case Host::Vst3Isolated:
      return "VST3 no naar-plughost.exe";
    case Host::ClapIsolated:
      return "CLAP no naar-plughost.exe";
  }
  return "?";
}

std::unique_ptr<plugins::IPluginInstance> loadParams(Host h) {
  const bool clap = h == Host::Clap || h == Host::ClapIsolated;
  std::unique_ptr<plugins::IPluginInstance> p =
      clap ? loadTestClap("naar-params") : loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  if (h == Host::Vst3Isolated || h == Host::ClapIsolated) {
    const plugins::PluginDescription d = p->description();
    p.reset();
    std::string error;
    p = sandbox::createSandboxedInstance(d, NAAR_PLUGHOST_EXE, &error);
    REQUIRE_MESSAGE(p != nullptr, error);
  }
  REQUIRE(p->prepare(kRate, static_cast<int>(kBlock), plugins::ProcessMode::Realtime));
  return p;
}

// Uma trilha com o instrumento naar-params e um clip MIDI com as notas dadas.
struct Rig {
  explicit Rig(Host h) : instance(loadParams(h)) {
    Transaction tx(project, "trilha");
    track = edits::addTrack(tx, TrackKind::Audio, "Instrumento", 0);
    PluginSlot s;
    s.format = h == Host::Clap || h == Host::ClapIsolated ? "clap" : "vst3";
    s.name = "naar-params";
    slot = edits::insertPlugin(tx, track, 0, s);
  }
  Project project = makeEmptyProject();
  std::unique_ptr<plugins::IPluginInstance> instance;
  Id track = kNoId;
  Id slot = kNoId;
  Id clip = kNoId;

  void setNotes(const std::vector<MidiNote>& notes, Flicks length) {
    Transaction tx(project, "notas");
    if (clip == kNoId) {
      Clip c;
      c.kind = ClipKind::Midi;
      c.length = length;
      clip = edits::addClip(tx, track, c);
    }
    edits::setNotes(tx, clip, notes);
  }
  Stereo play(std::size_t frames) {
    instance->reset();
    RenderOptions o;
    o.block = kBlock;
    o.plugin = [this](Id id) { return id == slot ? instance.get() : nullptr; };
    return render(project, frames, o);
  }
};

MidiNote note(double start, double length, int key) {
  MidiNote n;
  n.start = seconds(start);
  n.length = seconds(length);
  n.key = key;
  n.velocity = 100;
  return n;
}

// Maior diferença entre `got` e `factor` x `ref` em [from, to).
float worst(const Stereo& got, const Stereo& ref, double factor, std::size_t from, std::size_t to) {
  float m = 0.0f;
  for (std::size_t i = from; i < to; ++i) {
    m = std::max(m, std::fabs(got.left[i] - static_cast<float>(factor) * ref.left[i]));
  }
  return m;
}

int crossings(const Stereo& s, std::size_t from, std::size_t to) {
  int n = 0;
  for (std::size_t i = from + 1; i < to; ++i) {
    if ((s.left[i - 1] < 0.0f) != (s.left[i] < 0.0f)) {
      ++n;
    }
  }
  return n;
}

}  // namespace

TEST_CASE("Note Expression (etapa 9): volume e afinação da nota chegam na amostra do ponto") {
  for (const Host h : {Host::Vst3, Host::Clap, Host::Vst3Isolated, Host::ClapIsolated}) {
    CAPTURE(hostName(h));
    Rig r(h);
    MidiNote n = note(0.0, 1.0, 69);
    r.setNotes({n}, seconds(1.2));
    const std::size_t frames = sampleAt(1.2);
    const Stereo ref = r.play(frames);
    REQUIRE(peak(ref) > 0.05f);

    // Volume 2 (+6 dB) em 0,25 s; uma oitava acima em 0,5 s.
    n.expression = {{seconds(0.25), NoteExpression::Volume, 2.0},
                    {seconds(0.5), NoteExpression::Tuning, 12.0}};
    r.setNotes({n}, seconds(1.2));
    const Stereo got = r.play(frames);
    const std::size_t a = sampleAt(0.25);
    const std::size_t b = sampleAt(0.5);
    CHECK(worst(got, ref, 1.0, 0, a) < 1e-6f);
    CHECK(worst(got, ref, 2.0, a, b) < 1e-5f);
    CHECK(std::fabs(got.left[a]) > 1.5f * std::fabs(ref.left[a]));
    // Depois da afinação: o dobro de passagens por zero (880 Hz), com o volume.
    const std::size_t c = sampleAt(0.55);
    const std::size_t d = sampleAt(0.95);
    const int before = crossings(ref, c, d);
    CHECK(before == doctest::Approx(2.0 * 440.0 * 0.4).epsilon(0.02));
    CHECK(crossings(got, c, d) == doctest::Approx(2.0 * before).epsilon(0.02));
    // Depois da nota, silêncio nos dois.
    CHECK(worst(got, ref, 1.0, sampleAt(1.01), frames) < 1e-6f);
  }
}

TEST_CASE(
    "modulação polifônica (etapa 9): a pressão da nota modula o nível dela no CLAP; a nota "
    "seguinte começa sem modulação") {
  for (const Host h : {Host::Clap, Host::ClapIsolated}) {
    CAPTURE(hostName(h));
    Rig r(h);
    // O nível (parâmetro 1) aceita modulação por nota; o ganho, não.
    bool polyLevel = false;
    bool polyGain = true;
    for (std::uint32_t i = 0; i < r.instance->paramCount(); ++i) {
      const plugins::ParamInfo info = r.instance->paramInfo(i);
      if (info.id == 1) {
        polyLevel = info.polyphonic;
      } else if (info.id == 0) {
        polyGain = info.polyphonic;
      }
    }
    CHECK(polyLevel);
    CHECK_FALSE(polyGain);

    MidiNote first = note(0.0, 0.5, 69);
    const MidiNote second = note(0.6, 0.3, 69);
    r.setNotes({first, second}, seconds(1.0));
    const std::size_t frames = sampleAt(1.0);
    const Stereo ref = r.play(frames);

    // Pressão 1 em 0,2 s com profundidade 0,5: o nível vai de 0,5 a 1 (o
    // dobro); volume 0,25 em 0,35 s: a metade disso.
    first.expression = {{seconds(0.2), NoteExpression::Pressure, 1.0},
                        {seconds(0.35), NoteExpression::Volume, 0.25}};
    r.setNotes({first, second}, seconds(1.0));
    {
      Transaction tx(r.project, "modulação");
      edits::setPolyMods(tx, r.track, r.slot, {{NoteExpression::Pressure, 1, 0.5}});
    }
    const Stereo got = r.play(frames);
    CHECK(worst(got, ref, 1.0, 0, sampleAt(0.2)) < 1e-6f);
    CHECK(worst(got, ref, 2.0, sampleAt(0.2), sampleAt(0.35)) < 1e-5f);
    CHECK(worst(got, ref, 0.5, sampleAt(0.35), sampleAt(0.5)) < 1e-5f);
    CHECK(worst(got, ref, 1.0, sampleAt(0.5), frames) < 1e-6f);

    // Sem a rota, a pressão não mexe no som (o plugin não tem pressão própria).
    {
      Transaction tx(r.project, "sem modulação");
      edits::setPolyMods(tx, r.track, r.slot, {});
    }
    const Stereo plain = r.play(frames);
    CHECK(worst(plain, ref, 1.0, 0, sampleAt(0.35)) < 1e-6f);
  }
}
