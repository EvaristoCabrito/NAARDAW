// Gravação de áudio (etapa 5): entrada alinhada pela ida e volta, PDC e
// calibração (critério 1), 16 trilhas gravando sem falha de disco (critério
// 2), arquivos WAV/RF64 e, com NAAR_HARDWARE_TESTS=1, o loopback real do
// WASAPI.

#include <doctest/doctest.h>
#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "audio/recorder.h"
#include "model/edits.h"
#include "platform/audio_device.h"
#include "platform/win/paths.h"
#include "render_support.h"
#include "test_support.h"
#include "ui/edit_actions.h"
#include "ui/session.h"

using namespace naar;
using namespace naartest;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 128;

// Variável de ambiente (vazia se não existe).
std::string env(const char* name) {
  char* value = nullptr;
  std::size_t size = 0;
  std::string out;
  if (_dupenv_s(&value, &size, name) == 0 && value != nullptr) {
    out = value;
  }
  std::free(value);
  return out;
}

std::int64_t samplesOf(Flicks t) {
  return flicksToSamples(t, static_cast<std::int64_t>(kRate));
}

// Um WAV gravado (RIFF ou RF64, float 32 bits).
struct Recorded {
  int channels = 0;
  int rate = 0;
  std::uint64_t frames = 0;  // pelo cabeçalho
  std::vector<float> samples;
  bool rf64 = false;
};

std::uint32_t le32(const char* p) {
  std::uint32_t v = 0;
  std::memcpy(&v, p, 4);
  return v;
}
std::uint64_t le64(const char* p) {
  std::uint64_t v = 0;
  std::memcpy(&v, p, 8);
  return v;
}

Recorded readRecorded(const std::filesystem::path& file) {
  std::ifstream f(file, std::ios::binary);
  std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  Recorded r;
  REQUIRE(bytes.size() >= 12);
  r.rf64 = std::memcmp(bytes.data(), "RF64", 4) == 0;
  REQUIRE((r.rf64 || std::memcmp(bytes.data(), "RIFF", 4) == 0));
  std::uint64_t dataBytes64 = 0;
  std::size_t at = 12;
  while (at + 8 <= bytes.size()) {
    const char* id = bytes.data() + at;
    const std::uint32_t size = le32(id + 4);
    if (std::memcmp(id, "ds64", 4) == 0) {
      dataBytes64 = le64(id + 16);
      r.frames = le64(id + 24);
    } else if (std::memcmp(id, "fmt ", 4) == 0) {
      CHECK(le32(id + 8) % 65536 == 3);  // float
      r.channels = static_cast<int>(le32(id + 8) >> 16);
      r.rate = static_cast<int>(le32(id + 12));
    } else if (std::memcmp(id, "fact", 4) == 0 && !r.rf64) {
      r.frames = le32(id + 8);
    } else if (std::memcmp(id, "data", 4) == 0) {
      const std::uint64_t n = r.rf64 ? dataBytes64 : size;
      REQUIRE(at + 8 + n <= bytes.size());
      r.samples.resize(static_cast<std::size_t>(n / 4));
      std::memcpy(r.samples.data(), id + 8, static_cast<std::size_t>(n));
      break;
    }
    at += 8 + size + (size & 1);
  }
  REQUIRE(r.channels > 0);
  CHECK(r.samples.size() == r.frames * static_cast<std::uint64_t>(r.channels));
  return r;
}

plugins::PluginDescription vst3Description(const char* name) {
  auto probe = loadTestPlugin(name);
  REQUIRE(probe != nullptr);
  return probe->description();
}

// O cabo de loopback simulado: a entrada é a própria saída `delay` amostras
// depois; o relógio do "dispositivo" informa `reported` de ida e volta. A
// diferença é a latência que só a calibração vê (conversores, cabo).
struct LoopbackRig {
  explicit LoopbackRig(ui::Session& session) : s(session) {}

  ui::Session& s;
  int delay = 777;
  std::int64_t reported = 740;
  std::vector<float> history[2];
  std::int64_t stream = 0;

  void pump(int callbacks) {
    StereoBuffers out(kBlock);
    StereoBuffers in(kBlock);
    for (int k = 0; k < callbacks; ++k) {
      for (int c = 0; c < 2; ++c) {
        float* dst = c == 0 ? in.left.data() : in.right.data();
        for (int i = 0; i < kBlock; ++i) {
          const std::int64_t at = stream + i - delay;
          dst[i] = at >= 0 && at < static_cast<std::int64_t>(history[c].size())
                       ? history[c][static_cast<std::size_t>(at)]
                       : 0.0f;
        }
      }
      platform::AudioInputBlock block;
      block.channels = in.ptrs;
      block.count = 2;
      block.roundTrip = reported;
      s.engine().process(block, out.ptrs, 2, kBlock);
      history[0].insert(history[0].end(), out.left.begin(), out.left.end());
      history[1].insert(history[1].end(), out.right.begin(), out.right.end());
      stream += kBlock;
      s.tick();
      Sleep(1);  // perto do tempo real: o disco acompanha
    }
  }
  template <typename Pred>
  bool pumpUntil(Pred done, double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!done()) {
      if (std::chrono::steady_clock::now() > end) {
        return false;
      }
      pump(1);
    }
    return true;
  }
};

const model::Clip* onlyClip(const ui::Session& s, model::Id track) {
  const model::Track* t = s.project().findTrack(track);
  return t != nullptr && t->clips.size() == 1 ? &t->clips.front() : nullptr;
}

}  // namespace

TEST_CASE("gravação: WAV float vira RF64 acima do limite e o FFmpeg lê os dois") {
  TempDir dir("wav-rf64");
  std::vector<float> data(3000);
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<float>(i) / 4096.0f - 0.25f;
  }
  for (const bool rf64 : {false, true}) {
    CAPTURE(rf64);
    audio::WavWriter::setRf64Threshold(rf64 ? 100 : 0xFFFFFFFFull - 256);
    const auto file = dir.path() / (rf64 ? "rf64.wav" : "riff.wav");
    audio::WavWriter w;
    std::string error;
    REQUIRE_MESSAGE(w.open(file, 2, 44100, &error), error);
    REQUIRE(w.write(data.data(), 1000));
    REQUIRE(w.write(data.data() + 1000, 2000));
    REQUIRE(w.close(&error));
    const Recorded r = readRecorded(file);
    CHECK(r.rf64 == rf64);
    CHECK(r.channels == 2);
    CHECK(r.rate == 44100);
    CHECK(r.frames == 1500);
    CHECK(r.samples == data);
    const model::Media m = probe(file);
    CHECK(m.duration == samplesToFlicks(1500, 44100));
  }
  audio::WavWriter::setRf64Threshold(0xFFFFFFFFull - 256);
}

TEST_CASE(
    "critério 1: o próprio sinal gravado por loopback cai na amostra certa depois da "
    "compensação (ida e volta, calibração e PDC), mesmo com a latência mudando no meio") {
  TempDir dir("gravar-loopback");
  ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
  s.prepareAudio(kRate, kBlock, 0);

  // Trilha A toca cliques num WAV, atrás de um plugin de 1000 amostras de
  // latência (PDC). Trilha B grava a entrada (os dois canais do cabo).
  const std::vector<std::int64_t> clicks = {4800, 20000, 33333, 60001, 90000};
  Stereo audio;
  audio.left.assign(static_cast<std::size_t>(kRate) * 3, 0.0f);
  audio.right = audio.left;
  for (const std::int64_t c : clicks) {
    audio.left[static_cast<std::size_t>(c)] = 0.8f;
    audio.right[static_cast<std::size_t>(c)] = 0.8f;
  }
  const auto wav = dir.path() / "cliques.wav";
  writeWavFloat(wav, audio, static_cast<int>(kRate), 2);
  model::Id a = model::kNoId;
  model::Id b = model::kNoId;
  std::string error;
  s.edit("trilhas", [&](model::Transaction& tx) {
    a = model::edits::addTrack(tx, model::TrackKind::Audio, "Cliques", 0);
    b = model::edits::addTrack(tx, model::TrackKind::Audio, "Gravada", 1);
    model::Clip c;
    c.media = s.importMedia(tx, wav, &error);
    c.length = samplesToFlicks(static_cast<std::int64_t>(audio.size()), 48000);
    model::edits::addClip(tx, a, c);
    model::edits::setTrackInput(tx, b, {model::InputKind::Audio, 0, true});
    model::edits::setArmed(tx, b, true);
  });
  REQUIRE_MESSAGE(error.empty(), error);
  REQUIRE_MESSAGE(s.insertPlugin(a, 0, vst3Description("naar-latency"), &error) != model::kNoId,
                  error);

  LoopbackRig rig(s);
  rig.pump(4);
  REQUIRE(s.engine().currentGraph() != nullptr);
  CHECK(s.engine().currentGraph()->totalLatency == 1000);
  CHECK(s.engine().inputRoundTrip() == 740);

  // Calibração: o impulso volta 37 amostras depois do que o relógio informa.
  s.startCalibration();
  REQUIRE(rig.pumpUntil([&] { return s.calibrationState() != ui::Session::Calibration::Running; },
                        30.0));
  REQUIRE(s.calibrationState() == ui::Session::Calibration::Done);
  CHECK(s.calibrationValue() == rig.delay - rig.reported);

  // Grava do começo. No meio, a latência real e a informada sobem 100
  // amostras (o dispositivo refez a fila) e a entrada falta por 5 callbacks.
  s.locate(0);
  REQUIRE_MESSAGE(s.record(&error), error);
  CHECK(s.recording());
  const auto at = [&] { return s.engine().position(); };
  REQUIRE(rig.pumpUntil([&] { return at() > 43000; }, 30.0));
  rig.delay += 100;
  rig.reported += 100;
  rig.pump(20);
  const std::int64_t saved = rig.reported;
  rig.reported = -1;
  rig.pump(5);
  rig.reported = saved;
  REQUIRE(rig.pumpUntil([&] { return at() > 100000; }, 30.0));
  s.stop();
  CHECK_FALSE(s.recording());
  const audio::Recorder::Stats st = s.recordStats();
  CHECK(st.diskFailures() == 0);
  CHECK(st.inputGaps == 5);

  REQUIRE(s.lastRecorded().size() == 1);
  const model::Clip* clip = onlyClip(s, b);
  REQUIRE(clip != nullptr);
  const model::Media* media = s.project().findMedia(clip->media);
  REQUIRE(media != nullptr);
  const Recorded rec = readRecorded(platform::fromUtf8Path(media->path));
  CHECK(rec.channels == 2);
  // O começo da gravação ficou antes do zero (latências): cortado no clip.
  CHECK(clip->start == 0);
  CHECK(clip->sourceOffset > 0);
  std::vector<std::int64_t> found;
  for (std::size_t i = 0; i < rec.frames; ++i) {
    if (rec.samples[i * 2] > 0.4f && rec.samples[i * 2 + 1] > 0.4f) {
      found.push_back(samplesOf(clip->origin()) + static_cast<std::int64_t>(i));
    }
  }
  CHECK(found == clicks);
  // Desfazer tira o clip gravado num passo só.
  REQUIRE(s.undo());
  CHECK(s.project().findTrack(b)->clips.empty());
}

TEST_CASE(
    "gravação pela interface: armar escolhe a entrada, desfaz num passo; sem trilha armada "
    "a gravação diz por quê") {
  TempDir dir("armar");
  ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
  s.prepareAudio(kRate, kBlock, 0);
  model::Id t = model::kNoId;
  s.edit("trilha", [&](model::Transaction& tx) {
    t = model::edits::addTrack(tx, model::TrackKind::Audio, "Voz", 0);
  });
  std::string error;
  CHECK_FALSE(s.record(&error));
  CHECK(error.find("arme") != std::string::npos);
  CHECK_FALSE(s.recording());

  ui::actions::toggleArm(s, t);
  const model::Track* tr = s.project().findTrack(t);
  CHECK(tr->armed);
  CHECK(tr->input == model::TrackInput{model::InputKind::Audio, 0, true});
  ui::actions::toggleMonitor(s, t);
  CHECK(s.project().findTrack(t)->monitor);
  REQUIRE(s.undo());
  CHECK_FALSE(s.project().findTrack(t)->monitor);
  REQUIRE(s.undo());
  CHECK_FALSE(s.project().findTrack(t)->armed);
  CHECK(s.project().findTrack(t)->input.kind == model::InputKind::None);
  REQUIRE(s.redo());

  // Armada: grava do cursor; parar põe o clip na trilha e "Gravar" no desfazer.
  error.clear();
  REQUIRE_MESSAGE(s.record(&error), error);
  std::vector<float> tone(kBlock, 0.1f);
  const float* ins[2] = {tone.data(), tone.data()};
  StereoBuffers out(kBlock);
  for (int i = 0; i < 200; ++i) {
    s.engine().process(platform::AudioInputBlock{ins, 2, 300}, out.ptrs, 2, kBlock);
    s.tick();
    Sleep(1);
  }
  s.stop();
  REQUIRE(s.lastRecorded().size() == 1);
  REQUIRE(s.history().undoName() != nullptr);
  CHECK(*s.history().undoName() == "Gravar");
  // O arquivo fica na pasta de gravações (projeto sem nome: pasta de dados).
  const model::Clip* clip = onlyClip(s, t);
  REQUIRE(clip != nullptr);
  const auto file = platform::fromUtf8Path(s.project().findMedia(clip->media)->path);
  CHECK(file.parent_path() == s.recordingsFolder());
  CHECK(file.filename().wstring().starts_with(L"Voz "));
}

TEST_CASE("monitoração: a entrada de uma trilha monitorada sai no master, armada ou não") {
  TempDir dir("monitorar");
  ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
  s.prepareAudio(kRate, kBlock, 0);
  model::Id t = model::kNoId;
  s.edit("trilha", [&](model::Transaction& tx) {
    t = model::edits::addTrack(tx, model::TrackKind::Audio, "Voz", 0);
    model::edits::setTrackInput(tx, t, {model::InputKind::Audio, 1, false});
  });
  std::vector<float> zero(kBlock, 0.0f);
  std::vector<float> voice(kBlock, 0.25f);
  const float* ins[2] = {zero.data(), voice.data()};
  const platform::AudioInputBlock block{ins, 2, 500};
  StereoBuffers out(kBlock);
  const auto run = [&] {
    for (int i = 0; i < 3; ++i) {
      s.engine().process(block, out.ptrs, 2, kBlock);
      s.tick();
    }
  };
  run();
  CHECK(peak(Stereo{out.left, out.right}) == 0.0f);
  s.edit("monitorar", [&](model::Transaction& tx) { model::edits::setMonitor(tx, t, true); });
  run();
  // Mono no canal 2, centro com pan de potência constante: igual nos dois lados.
  CHECK(out.left.back() > 0.1f);
  CHECK(out.left.back() == out.right.back());
}

TEST_CASE("critério 2: 16 trilhas gravando sem falha de disco, amostra por amostra") {
  // CI: 60 s de áudio a 8x o tempo real. A medição longa (MEDICOES.md) roda
  // com NAAR_RECORD_SECONDS=1800 e NAAR_RECORD_SPEED=1.
  double seconds = 60.0;
  double speed = 8.0;
  if (const std::string v = env("NAAR_RECORD_SECONDS"); !v.empty()) {
    seconds = std::atof(v.c_str());
  }
  if (const std::string v = env("NAAR_RECORD_SPEED"); !v.empty()) {
    speed = std::atof(v.c_str());
  }
  constexpr int kTracks = 16;
  constexpr int kInputs = kTracks * 2;
  TempDir dir("gravar-16");
  ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
  s.prepareAudio(kRate, kBlock, 0);
  std::vector<model::Id> tracks;
  s.edit("trilhas", [&](model::Transaction& tx) {
    for (int i = 0; i < kTracks; ++i) {
      const model::Id t = model::edits::addTrack(tx, model::TrackKind::Audio,
                                                 "Trilha " + std::to_string(i + 1), 99);
      model::edits::setTrackInput(tx, t, {model::InputKind::Audio, i * 2, true});
      model::edits::setArmed(tx, t, true);
      tracks.push_back(t);
    }
  });
  // Cada canal da entrada conta as amostras (exato em float até 2^23) com um
  // deslocamento próprio: dá para conferir cada amostra gravada.
  constexpr std::int64_t kWrap = std::int64_t{1} << 23;
  const auto value = [&](std::int64_t n, int c) {
    return static_cast<float>((n + static_cast<std::int64_t>(c) * 1000003) % kWrap) /
           static_cast<float>(kWrap);
  };
  std::vector<std::vector<float>> in(kInputs, std::vector<float>(kBlock));
  std::vector<const float*> ptrs(kInputs);
  for (int c = 0; c < kInputs; ++c) {
    ptrs[static_cast<std::size_t>(c)] = in[static_cast<std::size_t>(c)].data();
  }
  StereoBuffers out(kBlock);
  std::int64_t stream = 0;
  const auto callback = [&] {
    for (int c = 0; c < kInputs; ++c) {
      for (int i = 0; i < kBlock; ++i) {
        in[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = value(stream + i, c);
      }
    }
    const platform::AudioInputBlock block{ptrs.data(), kInputs, 600};
    s.engine().process(block, out.ptrs, 2, kBlock);
    stream += kBlock;
  };
  std::string error;
  REQUIRE_MESSAGE(s.record(&error), error);
  // O motor só anda com o disco pronto, avisado por outra thread: conta a
  // partir daí, ou a margem de 4096 quadros dependeria do agendador.
  for (int i = 0; i < 5000 && (stream == 0 || s.engine().waiting()); ++i) {
    callback();
    Sleep(1);
  }
  REQUIRE_FALSE(s.engine().waiting());
  const std::int64_t begin = stream;
  const auto total = static_cast<std::int64_t>(seconds * kRate);
  const auto t0 = std::chrono::steady_clock::now();
  std::int64_t worstLag = 0;
  while (stream - begin < total + 4096) {
    callback();
    if (stream % 4096 == 0) {
      s.tick();
      // No ritmo pedido: espera quando está adiantado.
      const double due = static_cast<double>(stream - begin) / kRate / speed;
      const double now =
          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (now < due) {
        Sleep(static_cast<DWORD>((due - now) * 1000.0));
      } else {
        worstLag = std::max(worstLag, static_cast<std::int64_t>((now - due) * 1000.0));
      }
    }
  }
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const audio::Recorder::Stats live = s.recordStats();
  s.stop();
  const audio::Recorder::Stats st = s.recordStats();
  MESSAGE(seconds << " s de áudio, 16 trilhas estéreo, " << speed << "x: " << wall
                  << " s; fila mais cheia " << st.peakFill * 100.0 << "% ; maior atraso do laço "
                  << worstLag << " ms");
  CHECK(st.overflows == 0);
  CHECK(st.writeErrors == 0);
  CHECK(st.inputGaps == 0);
  CHECK(live.frames > static_cast<std::uint64_t>(total));
  REQUIRE(s.lastRecorded().size() == kTracks);
  // Cada arquivo: contínuo e com os canais da sua trilha. Os longos são
  // conferidos em janelas (começo, meio, fim).
  for (int i = 0; i < kTracks; ++i) {
    CAPTURE(i);
    const model::Clip* clip = onlyClip(s, tracks[static_cast<std::size_t>(i)]);
    REQUIRE(clip != nullptr);
    const auto file = platform::fromUtf8Path(s.project().findMedia(clip->media)->path);
    std::uintmax_t size = std::filesystem::file_size(file);
    CHECK(size == 94 + st.frames * 8);
    std::ifstream f(file, std::ios::binary);
    std::int64_t first = -1;  // a amostra da entrada que abre o arquivo
    const auto check = [&](std::uint64_t from, std::uint64_t count) {
      std::vector<float> w(static_cast<std::size_t>(count) * 2);
      f.seekg(static_cast<std::streamoff>(94 + from * 8));
      f.read(reinterpret_cast<char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
      REQUIRE(f.good());
      // A primeira amostra da janela diz qual amostra da entrada ela é.
      const std::int64_t k = std::llround(static_cast<double>(w[0]) * static_cast<double>(kWrap));
      const std::int64_t n = ((k - std::int64_t{i} * 2 * 1000003) % kWrap + kWrap) % kWrap;
      if (first < 0) {
        first = n;
      }
      // Contínuo desde o começo do arquivo.
      CHECK(n == (first + static_cast<std::int64_t>(from)) % kWrap);
      std::int64_t bad = 0;
      for (std::uint64_t j = 0; j < count; ++j) {
        const std::int64_t at = n + static_cast<std::int64_t>(j);
        bad += w[static_cast<std::size_t>(j * 2)] != value(at, i * 2) ? 1 : 0;
        bad += w[static_cast<std::size_t>(j * 2 + 1)] != value(at, i * 2 + 1) ? 1 : 0;
      }
      CHECK(bad == 0);
    };
    const std::uint64_t window = std::min<std::uint64_t>(st.frames, 480000);
    check(0, window);
    check(st.frames / 2 - window / 2, window);
    check(st.frames - window, window);
  }
}

TEST_CASE("loopback real do WASAPI (NAAR_HARDWARE_TESTS=1): calibrado, o clique volta no lugar") {
  if (env("NAAR_HARDWARE_TESTS").empty()) {
    MESSAGE(
        "NAAR_HARDWARE_TESTS não definida; o loopback do dispositivo de verdade não foi testado");
    return;
  }
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  TempDir dir("gravar-wasapi");
  auto device = platform::createWasapiDevice(nullptr, nullptr);
  platform::AudioDeviceConfig config;
  config.mode = platform::ShareMode::Shared;
  config.blockSize = 256;
  config.input = platform::InputSource::Loopback;
  std::string error;
  if (!device->open(config, &error)) {
    MESSAGE("sem dispositivo de saída: " << error);
    return;
  }
  const platform::AudioStreamFormat fmt = device->format();
  REQUIRE_MESSAGE(fmt.inputChannels > 0, fmt.inputError);
  const double rate = fmt.sampleRate;
  ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
  s.prepareAudio(rate, fmt.maxBlock, 0);
  // Cliques fracos (−26 dBFS) num WAV; a trilha B grava o loopback.
  std::vector<std::int64_t> clicks;
  Stereo audio;
  audio.left.assign(static_cast<std::size_t>(rate * 2.0), 0.0f);
  audio.right = audio.left;
  for (int i = 1; i <= 6; ++i) {
    const auto c = static_cast<std::int64_t>(rate * 0.25 * i) + std::int64_t{17} * i;
    clicks.push_back(c);
    audio.left[static_cast<std::size_t>(c)] = 0.05f;
    audio.right[static_cast<std::size_t>(c)] = 0.05f;
  }
  const auto wav = dir.path() / "cliques.wav";
  writeWavFloat(wav, audio, static_cast<int>(rate), 2);
  model::Id a = model::kNoId;
  model::Id b = model::kNoId;
  s.edit("trilhas", [&](model::Transaction& tx) {
    a = model::edits::addTrack(tx, model::TrackKind::Audio, "Cliques", 0);
    b = model::edits::addTrack(tx, model::TrackKind::Audio, "Loopback", 1);
    model::Clip c;
    c.media = s.importMedia(tx, wav, &error);
    c.length =
        samplesToFlicks(static_cast<std::int64_t>(audio.size()), static_cast<std::int64_t>(rate));
    model::edits::addClip(tx, a, c);
    model::edits::setTrackInput(tx, b, {model::InputKind::Audio, 0, true});
    model::edits::setArmed(tx, b, true);
  });
  s.tick();
  s.engine().setStreaming(true);
  REQUIRE_MESSAGE(device->start(&s.engine(), &error), error);
  const auto waitFor = [&](auto pred, double secs) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(secs);
    while (!pred() && std::chrono::steady_clock::now() < end) {
      s.tick();
      Sleep(5);
    }
    return pred();
  };
  REQUIRE(waitFor([&] { return s.engine().inputRoundTrip() >= 0; }, 5.0));
  s.startCalibration();
  REQUIRE(waitFor([&] { return s.calibrationState() != ui::Session::Calibration::Running; }, 5.0));
  REQUIRE(s.calibrationState() == ui::Session::Calibration::Done);
  const std::int64_t calibration = s.calibrationValue();

  // Dois takes na mesma partida do dispositivo e um depois de religá-lo. O
  // WASAPI compartilhado desloca o loopback a cada partida de um jeito que
  // nenhum relógio mostra (D-069): o terceiro só é medido e informado.
  std::vector<std::int64_t> sameSession;
  std::vector<std::int64_t> restarted;
  std::string trips;
  for (int take = 0; take < 3; ++take) {
    if (take == 2) {
      device->stop();
      s.engine().setStreaming(false);
      s.engine().setStreaming(true);
      REQUIRE(device->start(&s.engine(), &error));
      REQUIRE(waitFor([&] { return s.engine().inputRoundTrip() >= 0; }, 5.0));
    }
    trips += std::to_string(s.engine().inputRoundTrip()) + " ";
    s.locate(0);
    REQUIRE_MESSAGE(s.record(&error), error);
    REQUIRE(waitFor([&] { return s.engine().position() > static_cast<std::int64_t>(rate * 1.8); },
                    10.0));
    s.stop();
    const model::Track* tb = s.project().findTrack(b);
    REQUIRE(!tb->clips.empty());
    const model::Clip& clip = tb->clips.back();
    const Recorded rec =
        readRecorded(platform::fromUtf8Path(s.project().findMedia(clip.media)->path));
    const std::int64_t origin = flicksToSamples(clip.origin(), static_cast<std::int64_t>(rate));
    for (const std::int64_t c : clicks) {
      // O pico mais perto de cada clique.
      std::int64_t best = -1;
      float bestV = 0.0f;
      for (std::int64_t i = c - origin - 2000; i < c - origin + 2000; ++i) {
        if (i < 0 || i >= static_cast<std::int64_t>(rec.frames)) {
          continue;
        }
        const float v = std::fabs(rec.samples[static_cast<std::size_t>(i * rec.channels)]);
        if (v > bestV) {
          bestV = v;
          best = i;
        }
      }
      REQUIRE(bestV > 0.01f);
      (take < 2 ? sameSession : restarted).push_back(origin + best - c);
    }
  }
  device->stop();
  s.engine().setStreaming(false);
  device->close();
  const auto summary = [](const std::vector<std::int64_t>& v, std::int64_t* worst) {
    std::string list;
    *worst = 0;
    for (const std::int64_t e : v) {
      *worst = std::max(*worst, std::abs(e));
      list += std::to_string(e) + " ";
    }
    return list;
  };
  std::int64_t worstSame = 0;
  std::int64_t worstRestart = 0;
  const std::string same = summary(sameSession, &worstSame);
  const std::string again = summary(restarted, &worstRestart);
  MESSAGE("WASAPI loopback \"" << fmt.inputName << "\", " << rate << " Hz: ida e volta medida "
                               << trips << "amostras, calibração " << calibration
                               << "; erro por clique na mesma partida: " << same
                               << "; depois de religar: " << again);
  CHECK(worstSame <= 1);
  CHECK(worstRestart <= static_cast<std::int64_t>(rate / 1000.0));  // até 1 ms  CoUninitialize();
}
