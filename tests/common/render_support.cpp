#include "render_support.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <numbers>
#include <random>
#include <stdexcept>

#include "audio/disk_streamer.h"
#include "audio/engine.h"
#include "audio/graph_builder.h"
#include "audio/media_reader.h"
#include "platform/win/paths.h"

namespace naartest {

using namespace naar;

Stereo noise(std::size_t frames, std::uint32_t seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> d(-0.5f, 0.5f);
  Stereo s;
  s.left.resize(frames);
  s.right.resize(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    s.left[i] = d(rng);
    s.right[i] = d(rng);
  }
  return s;
}

Stereo sine(std::size_t frames, double freq, double rate, float amplitude) {
  Stereo s;
  s.left.resize(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    s.left[i] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * freq *
                                                        static_cast<double>(i) / rate));
  }
  s.right = s.left;
  return s;
}

namespace {

void put16(std::ofstream& f, std::uint16_t v) {
  f.write(reinterpret_cast<const char*>(&v), 2);
}
void put32(std::ofstream& f, std::uint32_t v) {
  f.write(reinterpret_cast<const char*>(&v), 4);
}

void writeHeader(std::ofstream& f, int format, int channels, int rate, int bits,
                 std::uint32_t dataBytes) {
  f.write("RIFF", 4);
  put32(f, 36 + dataBytes);
  f.write("WAVEfmt ", 8);
  put32(f, 16);
  put16(f, static_cast<std::uint16_t>(format));
  put16(f, static_cast<std::uint16_t>(channels));
  put32(f, static_cast<std::uint32_t>(rate));
  put32(f, static_cast<std::uint32_t>(rate * channels * bits / 8));
  put16(f, static_cast<std::uint16_t>(channels * bits / 8));
  put16(f, static_cast<std::uint16_t>(bits));
  f.write("data", 4);
  put32(f, dataBytes);
}

}  // namespace

void writeWavFloat(const std::filesystem::path& path, const Stereo& audio, int rate, int channels) {
  std::ofstream f(path, std::ios::binary);
  const auto frames = static_cast<std::uint32_t>(audio.size());
  writeHeader(f, 3, channels, rate, 32, frames * static_cast<std::uint32_t>(channels) * 4);
  std::vector<float> inter(static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels));
  for (std::size_t i = 0; i < frames; ++i) {
    inter[i * static_cast<std::size_t>(channels)] = audio.left[i];
    if (channels == 2) {
      inter[i * 2 + 1] = audio.right[i];
    }
  }
  f.write(reinterpret_cast<const char*>(inter.data()),
          static_cast<std::streamsize>(inter.size() * sizeof(float)));
  if (!f) {
    throw std::runtime_error("falha ao gravar WAV de teste");
  }
}

void writeWavPcm(const std::filesystem::path& path, const Stereo& audio, int rate, int bits) {
  std::ofstream f(path, std::ios::binary);
  const auto frames = static_cast<std::uint32_t>(audio.size());
  const auto bytes = static_cast<std::uint32_t>(bits / 8);
  writeHeader(f, 1, 2, rate, bits, frames * 2 * bytes);
  const double scale = bits == 16 ? 32767.0 : 8388607.0;
  std::vector<char> data(static_cast<std::size_t>(frames) * 2 * bytes);
  std::size_t o = 0;
  for (std::size_t i = 0; i < frames; ++i) {
    for (const float s : {audio.left[i], audio.right[i]}) {
      const auto v = static_cast<std::int32_t>(std::lround(std::clamp(s, -1.0f, 1.0f) * scale));
      for (std::uint32_t b = 0; b < bytes; ++b) {
        data[o++] = static_cast<char>((v >> (8 * b)) & 0xff);
      }
    }
  }
  f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

model::Media probe(const std::filesystem::path& path) {
  model::Media m;
  std::string error;
  if (!audio::probeMedia(platform::toUtf8(path.wstring()), &m, &error)) {
    throw std::runtime_error("probe falhou: " + error);
  }
  return m;
}

Stereo render(const model::Project& project, std::size_t frames, const RenderOptions& options) {
  audio::Engine engine;
  engine.prepare(options.sampleRate, options.block, options.workers);
  audio::DiskStreamer disk(engine.clock());
  disk.start(static_cast<int>(options.sampleRate));

  audio::GraphBuildInput in;
  in.project = &project;
  in.sampleRate = options.sampleRate;
  in.maxBlock = options.block;
  in.plugin = options.plugin;
  in.streamer = &disk;
  engine.setGraph(audio::buildGraph(in));
  disk.locate(1, options.origin, options.loop);
  engine.locate(1, options.origin, options.loop);
  engine.play();

  Stereo out;
  out.left.resize(frames);
  out.right.resize(frames);
  // Em pedaços do tamanho de um período de dispositivo.
  const std::size_t period = 480;
  for (std::size_t done = 0; done < frames;) {
    const std::size_t n = std::min(period, frames - done);
    float* ptrs[2] = {out.left.data() + done, out.right.data() + done};
    engine.renderOffline(ptrs, 2, static_cast<std::uint32_t>(n));
    done += n;
  }
  disk.stop();
  return out;
}

float maxDifference(const Stereo& a, const Stereo& b) {
  float m = 0.0f;
  for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    m = std::max({m, std::fabs(a.left[i] - b.left[i]), std::fabs(a.right[i] - b.right[i])});
  }
  return m;
}

float peak(const Stereo& a) {
  float m = 0.0f;
  for (std::size_t i = 0; i < a.size(); ++i) {
    m = std::max({m, std::fabs(a.left[i]), std::fabs(a.right[i])});
  }
  return m;
}

TempFolder::TempFolder(const char* tag) {
  wchar_t base[MAX_PATH];
  GetTempPathW(MAX_PATH, base);
  path_ = std::filesystem::path(base) /
          (std::string("naar-") + tag + "-" + std::to_string(GetCurrentProcessId()) + "-" +
           std::to_string(GetTickCount64()));
  std::filesystem::create_directories(path_);
}

TempFolder::~TempFolder() {
  std::error_code ec;
  std::filesystem::remove_all(path_, ec);
}

}  // namespace naartest
