// Motor da etapa 2: leitura de mídia, streaming, grafo, mixagem e render
// offline, sem dispositivo de áudio.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include <windows.h>

#include "audio/disk_streamer.h"
#include "audio/engine.h"
#include "audio/graph_builder.h"
#include "audio/media_reader.h"
#include "core/rt_check.h"
#include "model/edits.h"
#include "model/project.h"
#include "model/project_file.h"
#include "platform/win/paths.h"
#include "render_support.h"

using namespace naar;
using namespace naar::model;
using namespace naartest;

namespace {

constexpr int kRate = 48000;
// Para contas em size_t e em int64 sem multiplicar em int.
constexpr std::size_t kRateSize = kRate;
constexpr std::int64_t kRate64 = kRate;

Flicks samples(std::int64_t n) {
  return samplesToFlicks(n, kRate);
}

std::string utf8(const std::filesystem::path& p) {
  return platform::toUtf8(p.wstring());
}

struct Fixture {
  Project project = makeEmptyProject();
  TempFolder dir{"engine"};

  Id addMedia(const char* name, const Stereo& audio, int channels = 2, int rate = kRate) {
    const auto path = dir.path() / name;
    writeWavFloat(path, audio, rate, channels);
    Transaction tx(project, "mídia");
    return edits::addMedia(tx, probe(path));
  }
  Id addTrack(TrackKind kind = TrackKind::Audio) {
    Transaction tx(project, "trilha");
    return edits::addTrack(tx, kind, "T", 99);
  }
  Id addClip(Id track, Id media, std::int64_t start, std::int64_t length, std::int64_t offset = 0) {
    Transaction tx(project, "clip");
    Clip c;
    c.media = media;
    c.start = samples(start);
    c.length = samples(length);
    c.sourceOffset = samples(offset);
    return edits::addClip(tx, track, c);
  }
  Track& track(Id id) { return *project.findTrack(id); }
};

// O que o clip [start, start+length) com deslocamento `offset` toca.
Stereo placed(const Stereo& src, std::size_t frames, std::size_t start, std::size_t length,
              std::size_t offset) {
  Stereo out;
  out.left.assign(frames, 0.0f);
  out.right.assign(frames, 0.0f);
  for (std::size_t i = 0; i < length && start + i < frames && offset + i < src.size(); ++i) {
    out.left[start + i] = src.left[offset + i];
    out.right[start + i] = src.right[offset + i];
  }
  return out;
}

bool bitEqual(const Stereo& a, const Stereo& b) {
  return a.size() == b.size() &&
         std::memcmp(a.left.data(), b.left.data(), a.size() * sizeof(float)) == 0 &&
         std::memcmp(a.right.data(), b.right.data(), a.size() * sizeof(float)) == 0;
}

}  // namespace

TEST_CASE("mídia: probe e leitura exata de WAV float, com seek") {
  TempFolder dir("media");
  const Stereo src = noise(100000, 1);
  const auto path = dir.path() / "ruído.wav";
  writeWavFloat(path, src, kRate, 2);

  const Media m = probe(path);
  REQUIRE(m.streams.size() == 1);
  CHECK(m.streams[0].channels == 2);
  CHECK(m.streams[0].sampleRate == kRate);
  CHECK(m.duration == samples(100000));
  CHECK(m.fileSize > 0);
  CHECK(m.quickHash != 0);

  audio::AudioDecoder dec;
  std::string error;
  REQUIRE_MESSAGE(dec.open(utf8(path), 0, kRate, &error), error);
  CHECK(dec.lengthFrames() == 100000);
  Stereo got;
  got.left.resize(100000);
  got.right.resize(100000);
  CHECK(dec.read(got.left.data(), got.right.data(), 100000) == 100000);
  CHECK(bitEqual(got, src));

  REQUIRE(dec.seek(12345));
  float l[1000];
  float r[1000];
  CHECK(dec.read(l, r, 1000) == 1000);
  CHECK(std::equal(std::begin(l), std::end(l), src.left.begin() + 12345));
  CHECK(std::equal(std::begin(r), std::end(r), src.right.begin() + 12345));
}

TEST_CASE("mídia: PCM 24 bits, mono para estéreo e conversão de taxa") {
  TempFolder dir("media2");
  const Stereo tone = sine(44100, 441.0, 44100.0, 0.5f);
  writeWavFloat(dir.path() / "mono.wav", tone, 44100, 1);
  writeWavPcm(dir.path() / "pcm24.wav", tone, kRate, 24);

  audio::AudioDecoder dec;
  std::string error;
  REQUIRE(dec.open(utf8(dir.path() / "mono.wav"), 0, kRate, &error));
  CHECK(dec.sourceChannels() == 1);
  CHECK(dec.sourceRate() == 44100);
  CHECK(std::llabs(dec.lengthFrames() - kRate) <= 1);
  std::vector<float> l(60000);
  std::vector<float> r(60000);
  const int n = dec.read(l.data(), r.data(), 60000);
  CHECK(std::abs(n - kRate) <= 64);
  CHECK(std::memcmp(l.data(), r.data(), static_cast<std::size_t>(n) * sizeof(float)) == 0);
  // A senoide de 441 Hz passa a ter período de 48000/441 amostras.
  float pk = 0.0f;
  for (int i = 1000; i < 40000; ++i) {
    pk = std::max(pk, std::fabs(l[static_cast<std::size_t>(i)]));
  }
  CHECK(pk == doctest::Approx(0.5f).epsilon(0.01));

  dec.close();
  REQUIRE(dec.open(utf8(dir.path() / "pcm24.wav"), 0, kRate, &error));
  std::vector<float> l24(44100);
  std::vector<float> r24(44100);
  CHECK(dec.read(l24.data(), r24.data(), 44100) == 44100);
  float err = 0.0f;
  for (std::size_t i = 0; i < 44100; ++i) {
    err = std::max(err, std::fabs(l24[i] - tone.left[i]));
  }
  CHECK(err < 1.0f / 8388607.0f * 2.0f);
}

TEST_CASE("motor: clip curto (na RAM) toca no lugar exato") {
  Fixture f;
  const Stereo src = noise(48000, 2);
  const Id media = f.addMedia("a.wav", src);
  const Id t = f.addTrack();
  f.addClip(t, media, 10000, 30000, 5000);
  const Stereo out = render(f.project, 60000);
  CHECK(bitEqual(out, placed(src, 60000, 10000, 30000, 5000)));
}

TEST_CASE("motor: arquivo longo vem do disco pelo ring") {
  Fixture f;
  const Stereo src = noise(15 * kRateSize, 3);  // acima do limite de 10 s da RAM
  const Id media = f.addMedia("longo.wav", src);
  const Id t = f.addTrack();
  f.addClip(t, media, kRate / 2, 12 * kRate64, 2 * kRate64);
  const std::size_t frames = 13 * kRateSize;
  const Stereo out = render(f.project, frames);
  CHECK(bitEqual(out, placed(src, frames, kRate / 2, 12 * kRateSize, 2 * kRateSize)));
}

TEST_CASE("motor: começar do meio e tocar em loop") {
  Fixture f;
  const Stereo src = noise(15 * kRateSize, 4);
  const Id media = f.addMedia("longo.wav", src);
  const Id t = f.addTrack();
  f.addClip(t, media, 0, 15 * kRate64);

  RenderOptions opt;
  opt.origin = 3 * kRate64;
  opt.loop = {true, 4 * kRate64, 5 * kRate64};
  const std::size_t frames = 4 * kRateSize;
  const Stereo out = render(f.project, frames, opt);
  Stereo expect;
  expect.left.resize(frames);
  expect.right.resize(frames);
  for (std::size_t k = 0; k < frames; ++k) {
    std::size_t pos = 3 * kRateSize + k;
    if (pos >= 5 * static_cast<std::size_t>(kRate)) {
      pos = 4 * kRateSize + (pos - 5 * kRateSize) % kRate;
    }
    expect.left[k] = src.left[pos];
    expect.right[k] = src.right[pos];
  }
  CHECK(bitEqual(out, expect));
}

TEST_CASE("motor: ganho do clip, fades, volume e pan") {
  Fixture f;
  const Stereo src = sine(kRate, 100.0, kRate, 0.5f);
  const Id media = f.addMedia("a.wav", src);
  const Id t = f.addTrack();
  const Id clip = f.addClip(t, media, 0, kRate);
  {
    Transaction tx(f.project, "ajustes");
    const std::vector<Id> sel{clip};
    edits::setClipGain(tx, sel, -6.0f);
    edits::setFade(tx, clip, true, {samples(4800), CurveShape::Linear});
    edits::setFade(tx, clip, false, {samples(9600), CurveShape::Smooth});
    Track* tr = tx.track(t);
    tr->volumeDb = -3.0f;
    tr->pan = 0.5f;
  }
  const Stereo out = render(f.project, kRate);
  float pl = 0.0f;
  float pr = 0.0f;
  panGains(0.5f, &pl, &pr);
  const double g = dbToGain(-6.0f) * dbToGain(-3.0f);
  double err = 0.0;
  for (std::size_t i = 0; i < kRate; ++i) {
    double fade = 1.0;
    if (i < 4800) {
      fade *= curveValue(CurveShape::Linear, static_cast<double>(i) / 4800.0);
    }
    if (kRate - i <= 9600) {
      fade *= curveValue(CurveShape::Smooth, static_cast<double>(kRate - i) / 9600.0);
    }
    const double x = src.left[i] * g * fade;
    err = std::max({err, std::fabs(out.left[i] - x * pl), std::fabs(out.right[i] - x * pr)});
  }
  CHECK(err < 1e-6);
}

TEST_CASE("motor: barramento, envio pré e pós-fader, mudo e solo") {
  Fixture f;
  const Stereo a = noise(kRate / 2, 5);
  const Stereo b = noise(kRate / 2, 6);
  const Id ma = f.addMedia("a.wav", a);
  const Id mb = f.addMedia("b.wav", b);
  const Id ta = f.addTrack();
  const Id tb = f.addTrack();
  const Id bus = f.addTrack(TrackKind::Bus);
  f.addClip(ta, ma, 0, kRate / 2);
  f.addClip(tb, mb, 0, kRate / 2);
  {
    Transaction tx(f.project, "roteamento");
    edits::setOutput(tx, tb, bus);  // B -> barramento -> master
    const Id send = edits::addSend(tx, ta, bus);
    Track* tr = tx.track(ta);
    tr->sends[0].levelDb = -6.0f;
    tr->volumeDb = -12.0f;
    tx.track(bus)->volumeDb = -6.0f;
    CHECK(send != kNoId);
  }
  const std::size_t n = kRate / 2;
  const float ga = dbToGain(-12.0f);
  const float gs = dbToGain(-6.0f);
  const float gbus = dbToGain(-6.0f);

  const auto expect = [&](bool aOn, bool bOn, bool pre) {
    Stereo e;
    e.left.resize(n);
    e.right.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
      for (int c = 0; c < 2; ++c) {
        const float xa = c == 0 ? a.left[i] : a.right[i];
        const float xb = c == 0 ? b.left[i] : b.right[i];
        const float sendIn = pre ? xa : xa * ga;
        const float busIn = (aOn ? sendIn * gs : 0.0f) + (bOn ? xb : 0.0f);
        (c == 0 ? e.left : e.right)[i] = (aOn ? xa * ga : 0.0f) + busIn * gbus;
      }
    }
    return e;
  };

  CHECK(maxDifference(render(f.project, n), expect(true, true, false)) < 1e-6f);

  f.track(ta).sends[0].preFader = true;
  CHECK(maxDifference(render(f.project, n), expect(true, true, true)) < 1e-6f);

  f.track(ta).mute = true;  // o envio pré-fader de uma trilha muda também cala
  CHECK(maxDifference(render(f.project, n), expect(false, true, true)) < 1e-6f);

  f.track(ta).mute = false;
  f.track(tb).solo = true;  // solo em B: o barramento segue (B passa por ele), A cala
  CHECK(maxDifference(render(f.project, n), expect(false, true, true)) < 1e-6f);
}

TEST_CASE("motor: automação de volume em leitura") {
  Fixture f;
  const Stereo src = sine(kRate, 200.0, kRate, 0.5f);
  const Id media = f.addMedia("a.wav", src);
  const Id t = f.addTrack();
  f.addClip(t, media, 0, kRate);
  {
    Transaction tx(f.project, "automação");
    const Id lane = edits::ensureLane(tx, t, {AutomationTargetKind::Volume, kNoId, 0, {}});
    edits::setLanePoints(tx, t, lane,
                         {{0, volumeToNormalized(0.0f), CurveShape::Linear},
                          {samples(kRate), volumeToNormalized(kMinVolumeDb), CurveShape::Linear}});
  }
  const Stereo out = render(f.project, kRate);
  // Começa inteiro e acaba em silêncio, caindo sempre.
  const auto rms = [&](std::size_t from) {
    double s = 0.0;
    for (std::size_t i = from; i < from + 4800; ++i) {
      s += static_cast<double>(out.left[i]) * out.left[i];
    }
    return std::sqrt(s / 4800.0);
  };
  CHECK(rms(0) > 0.3);
  double last = rms(0);
  for (std::size_t at = 4800; at + 4800 <= kRate; at += 4800) {
    const double v = rms(at);
    CHECK(v < last);
    last = v;
  }
  CHECK(last < 0.01);
}

TEST_CASE("motor: workers dão o mesmo resultado bit a bit") {
  Fixture f;
  const Id bus = f.addTrack(TrackKind::Bus);
  for (int i = 0; i < 8; ++i) {
    const Id m = f.addMedia(("t" + std::to_string(i) + ".wav").c_str(),
                            noise(kRate, 10 + static_cast<std::uint32_t>(i)));
    const Id t = f.addTrack();
    f.addClip(t, m, std::int64_t{i} * 1000, kRate - std::int64_t{i} * 1000);
    Transaction tx(f.project, "rota");
    if (i % 2 == 0) {
      edits::setOutput(tx, t, bus);
    }
    tx.track(t)->pan = static_cast<float>(i - 4) / 4.0f;
  }
  RenderOptions serial;
  RenderOptions parallel;
  parallel.workers = 3;
  const Stereo a = render(f.project, kRate, serial);
  const Stereo b = render(f.project, kRate, parallel);
  CHECK(peak(a) > 0.1f);
  CHECK(bitEqual(a, b));
}

TEST_CASE("salvar e abrir: o JSON e o render saem idênticos") {
  Fixture f;
  const Id bus = f.addTrack(TrackKind::Bus);
  for (int i = 0; i < 4; ++i) {
    const Id m = f.addMedia(("t" + std::to_string(i) + ".wav").c_str(),
                            noise(2 * kRateSize, 20 + static_cast<std::uint32_t>(i)));
    const Id t = f.addTrack();
    const Id c = f.addClip(t, m, std::int64_t{i} * 7000, 2 * kRate64 - std::int64_t{i} * 7000,
                           std::int64_t{i} * 100);
    Transaction tx(f.project, "ajustes");
    edits::setFade(tx, c, true, {samples(2000 + i * 500), static_cast<CurveShape>(i)});
    edits::addSend(tx, t, bus);
    tx.track(t)->volumeDb = -1.5f * static_cast<float>(i);
    const Id lane = edits::ensureLane(tx, t, {AutomationTargetKind::Pan, kNoId, 0, {}});
    edits::setLanePoints(tx, t, lane, {{0, 0.2, CurveShape::Slow}, {samples(kRate), 0.9}});
  }
  const SerializedProject saved = serializeProject(f.project, f.dir.path());
  Project loaded;
  std::string error;
  ParseOptions opt;
  opt.projectDir = f.dir.path();
  REQUIRE_MESSAGE(parseProject(saved.json, opt, &loaded, &error), error);
  CHECK(serializeProject(loaded, f.dir.path()).json == saved.json);
  CHECK(loaded == f.project);

  const Stereo a = render(f.project, 2 * kRateSize);
  const Stereo b = render(loaded, 2 * kRateSize);
  CHECK(peak(a) > 0.1f);
  CHECK(bitEqual(a, b));
}

TEST_CASE("motor: o callback não aloca nem trava (verificador de tempo real)") {
  Fixture f;
  const Id m = f.addMedia("longo.wav", noise(12 * kRateSize, 30));
  const Id bus = f.addTrack(TrackKind::Bus);
  for (int i = 0; i < 4; ++i) {
    const Id t = f.addTrack();
    f.addClip(t, m, 0, 12 * kRate64);
    Transaction tx(f.project, "rota");
    edits::addSend(tx, t, bus);
    const Id lane = edits::ensureLane(tx, t, {AutomationTargetKind::Volume, kNoId, 0, {}});
    edits::setLanePoints(tx, t, lane, {{0, 0.5}, {samples(kRate), 0.8}});
  }

  audio::Engine engine;
  engine.prepare(kRate, 128, 2);
  audio::DiskStreamer disk(engine.clock());
  disk.start(kRate);
  audio::GraphBuildInput in;
  in.project = &f.project;
  in.sampleRate = kRate;
  in.maxBlock = 128;
  in.streamer = &disk;
  engine.setGraph(audio::buildGraph(in));
  disk.locate(1, 0, {});
  engine.locate(1, 0, {});
  engine.play();
  // Espera a pré-carga como o dispositivo faria: blocos de silêncio.
  std::vector<float> l(128);
  std::vector<float> r(128);
  float* out[2] = {l.data(), r.data()};
  engine.setStreaming(true);
  for (int i = 0; i < 4000 && !(engine.playing() && !engine.waiting()); ++i) {
    {
      const rt::ScopedRealtimeThread realtime;
      engine.process(naar::platform::AudioInputBlock{}, out, 2, 128);
    }
    Sleep(1);
  }
  REQUIRE_FALSE(engine.waiting());
  // 1 s de áudio em tempo real, no ritmo do disco.
  for (int b = 0; b < kRate / 128; ++b) {
    {
      const rt::ScopedRealtimeThread realtime;
      engine.process(naar::platform::AudioInputBlock{}, out, 2, 128);
    }
    if (b % 8 == 0) {
      Sleep(1);
    }
  }
  engine.audioStopped();
  engine.setStreaming(false);
  CHECK(engine.diskUnderruns() == 0);
  CHECK(engine.position() > kRate / 2);
  const audio::Engine::LoadStats load = engine.loadStats();
  CHECK(load.blocks > 300);
  disk.stop();
}
