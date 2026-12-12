#pragma once

// Apoio aos testes do motor: mídia de teste e render offline de um projeto.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "audio/clip_stream.h"
#include "model/project.h"
#include "plugins/plugin_instance.h"

namespace naartest {

// Áudio estéreo planar.
struct Stereo {
  std::vector<float> left;
  std::vector<float> right;
  std::size_t size() const { return left.size(); }
};

// Ruído branco determinístico (−6 dBFS de pico), canais diferentes.
Stereo noise(std::size_t frames, std::uint32_t seed);
// Senoide igual nos dois canais.
Stereo sine(std::size_t frames, double freq, double rate, float amplitude);

// WAV float 32 bits (formato 3). channels: 1 usa só left.
void writeWavFloat(const std::filesystem::path& path, const Stereo& audio, int rate, int channels);
// WAV PCM 16 ou 24 bits.
void writeWavPcm(const std::filesystem::path& path, const Stereo& audio, int rate, int bits);

// Mídia do modelo para um arquivo já gravado (via probeMedia).
naar::model::Media probe(const std::filesystem::path& path);

struct RenderOptions {
  double sampleRate = 48000.0;
  std::uint32_t block = 128;
  int workers = 0;
  std::int64_t origin = 0;  // amostras
  naar::audio::LoopRange loop;
  std::function<naar::plugins::IPluginInstance*(naar::model::Id)> plugin;
};

// Toca o projeto do início (origin) e devolve `frames` quadros da saída.
Stereo render(const naar::model::Project& project, std::size_t frames,
              const RenderOptions& options = {});

// Maior diferença absoluta entre dois sinais (do mesmo tamanho).
float maxDifference(const Stereo& a, const Stereo& b);
float peak(const Stereo& a);

// Pasta temporária única, apagada no destrutor.
class TempFolder {
 public:
  explicit TempFolder(const char* tag);
  ~TempFolder();
  TempFolder(const TempFolder&) = delete;
  TempFolder& operator=(const TempFolder&) = delete;
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace naartest
