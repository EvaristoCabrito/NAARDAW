// Exportação com plugin de latência (etapa 7, D-084 e D-086): a compensação
// de latência vale no arquivo e em cada stem.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "model/edits.h"
#include "model/project.h"
#include "render/exporter.h"
#include "render_support.h"
#include "test_support.h"

using namespace naar;
using namespace naar::model;
using namespace naartest;

namespace {

constexpr int kRate = 48000;

// WAV estéreo de float 32 ou PCM 24 (os dois que a exportação grava aqui).
Stereo readWav(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  const std::vector<char> bytes((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  REQUIRE(bytes.size() > 44);
  int bits = 0;
  bool isFloat = false;
  std::size_t pos = 12;
  Stereo out;
  while (pos + 8 <= bytes.size()) {
    std::uint32_t size = 0;
    std::memcpy(&size, bytes.data() + pos + 4, 4);
    const char* body = bytes.data() + pos + 8;
    if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0) {
      std::uint16_t format = 0;
      std::uint16_t bitsPerSample = 0;
      std::memcpy(&format, body, 2);
      std::memcpy(&bitsPerSample, body + 14, 2);
      bits = bitsPerSample;
      // 3: float; 0xFFFE: extensível, com o subtipo no GUID (primeiros 2 bytes).
      std::uint16_t sub = format;
      if (format == 0xFFFE) {
        std::memcpy(&sub, body + 24, 2);
      }
      isFloat = sub == 3;
    } else if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
      const int bytesPer = bits / 8;
      const std::size_t frames = size / static_cast<std::size_t>(2 * bytesPer);
      out.left.resize(frames);
      out.right.resize(frames);
      for (std::size_t i = 0; i < frames; ++i) {
        for (int c = 0; c < 2; ++c) {
          const char* p = body + (i * 2 + static_cast<std::size_t>(c)) * bytesPer;
          float v = 0.0f;
          if (isFloat) {
            std::memcpy(&v, p, 4);
          } else {
            const std::int32_t s =
                (static_cast<std::int32_t>(static_cast<std::uint8_t>(p[0]))) |
                (static_cast<std::int32_t>(static_cast<std::uint8_t>(p[1])) << 8) |
                (static_cast<std::int32_t>(static_cast<std::int8_t>(p[2])) << 16);
            v = static_cast<float>(s) / 8388608.0f;
          }
          (c == 0 ? out.left : out.right)[i] = v;
        }
      }
      return out;
    }
    pos += 8 + size + (size & 1);
  }
  FAIL("WAV sem dados: " << path.string());
  return out;
}

render::Exporter::Result exportProject(const Project& project, render::Preset preset,
                                       const std::filesystem::path& output,
                                       const std::function<plugins::IPluginInstance*(Id)>& plugin) {
  render::ExportJob job;
  job.project = project;
  job.settings.preset = preset;
  job.settings.output = output;
  job.settings.start = 0;
  job.settings.end = kFlicksPerSecond;
  job.settings.tail = 0;
  job.settings.wav = render::WavFormat::Float32;
  job.plugin = plugin;
  render::Exporter exporter;
  std::string error;
  REQUIRE_MESSAGE(exporter.start(std::move(job), &error), error);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!exporter.finished() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(exporter.finished());
  return exporter.take();
}

}  // namespace

TEST_CASE("exportação: plugin de 1000 amostras de latência sai alinhado no arquivo e nos stems") {
  TempFolder dir{"exportacao"};
  Project project = makeEmptyProject();
  const std::size_t n = kRate;
  const Stereo src = noise(n, 91);
  writeWavFloat(dir.path() / "fonte.wav", src, kRate, 2);
  Id a = 0;
  Id b = 0;
  Id slot = 0;
  {
    Transaction tx(project, "montagem");
    const Id media = edits::addMedia(tx, probe(dir.path() / "fonte.wav"));
    Clip c;
    c.media = media;
    c.length = kFlicksPerSecond;
    a = edits::addTrack(tx, TrackKind::Audio, "Com plugin", 99);
    edits::addClip(tx, a, c);
    b = edits::addTrack(tx, TrackKind::Audio, "Sem plugin", 99);
    edits::addClip(tx, b, c);
    PluginSlot s;
    s.name = "naar-latency";
    slot = edits::insertPlugin(tx, a, 0, s);
  }
  auto latency = loadTestPlugin("naar-latency");
  REQUIRE(latency != nullptr);
  REQUIRE(latency->prepare(kRate, 1024, plugins::ProcessMode::Offline));
  REQUIRE(latency->latencySamples() == 1000);
  const auto plugin = [&](Id id) -> plugins::IPluginInstance* {
    return id == slot ? latency.get() : nullptr;
  };

  const render::Exporter::Result mix =
      exportProject(project, render::Preset::AudioWav, dir.path() / "mix.wav", plugin);
  REQUIRE_MESSAGE(mix.ok, mix.error);
  latency->reset();
  const render::Exporter::Result stems =
      exportProject(project, render::Preset::Stems, dir.path() / "stems", plugin);
  REQUIRE_MESSAGE(stems.ok, stems.error);
  REQUIRE(stems.files.size() == 2);

  // A referência: o mesmo projeto pelo motor, que sai atrasado pela latência.
  latency->reset();
  RenderOptions o;
  o.block = 1024;
  o.plugin = plugin;
  const Stereo ref = naartest::render(project, n + 1000, o);

  const Stereo file = readWav(dir.path() / "mix.wav");
  REQUIRE(file.left.size() == n);
  float err = 0.0f;
  for (std::size_t i = 0; i < n; ++i) {
    err = std::max({err, std::fabs(file.left[i] - ref.left[i + 1000]),
                    std::fabs(file.right[i] - ref.right[i + 1000])});
  }
  MESSAGE("arquivo contra o motor: " << err);
  CHECK(peak(file) > 0.1f);
  CHECK(err < 1e-6f);

  // Cada stem alinhado: as duas trilhas têm o mesmo som, uma com o plugin.
  const Stereo withPlugin = readWav(stems.files[0]);
  const Stereo without = readWav(stems.files[1]);
  REQUIRE(withPlugin.left.size() == n);
  REQUIRE(without.left.size() == n);
  constexpr float kLsb24 = 1.0f / 8388608.0f;
  CHECK(peak(without) > 0.05f);
  CHECK(maxDifference(withPlugin, without) <= kLsb24);
  float sumErr = 0.0f;
  for (std::size_t i = 0; i < n; ++i) {
    sumErr = std::max(sumErr, std::fabs(withPlugin.left[i] + without.left[i] - file.left[i]));
  }
  CHECK(sumErr <= 2.0f * kLsb24);
}
