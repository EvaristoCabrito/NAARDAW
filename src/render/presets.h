#pragma once

// Predefinições e opções da exportação (seção 11).

#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

#include "core/time.h"

namespace naar::render {

enum class Preset : std::uint8_t {
  WebH264,
  WebHevc,
  MasterProRes,
  MasterDnxhr,
  AudioWav,
  AudioFlac,
  AudioMp3,
  Stems,
};

struct PresetInfo {
  Preset id;
  const char* key;        // linha de comando (--preset)
  const char* name;       // interface
  const char* extension;  // com o ponto
  bool video;
};

std::span<const PresetInfo> presets() noexcept;
const PresetInfo& presetInfo(Preset preset) noexcept;
bool parsePreset(std::string_view key, Preset* out) noexcept;

// Só áudio WAV e stems: profundidade da amostra.
enum class WavFormat : std::uint8_t { Pcm16, Pcm24, Float32 };

struct ExportSettings {
  Preset preset = Preset::WebH264;
  // Arquivo de saída. Stems: um arquivo por trilha ou barramento, com este
  // nome seguido do número e do nome da trilha.
  std::filesystem::path output;
  // Intervalo da timeline e cauda depois dele (reverbs e delays).
  Flicks start = 0;
  Flicks end = 0;
  Flicks tail = 2 * kFlicksPerSecond;
  // Vídeo: 0 = o do projeto. Largura e altura são arredondadas para pares.
  int width = 0;
  int height = 0;
  Rational frameRate{0, 1};
  // Só áudio WAV (Pcm16 leva dither TPDF). Stems são sempre PCM 24 bits.
  WavFormat wav = WavFormat::Pcm24;
};

// Taxa do vídeo das predefinições Web (VBR), em kbit/s: 8 Mbit/s em 1080p
// até 30 qps, proporcional à área, 1,5 vez acima de 30 qps; HEVC com 60%.
int webBitrateKbps(int width, int height, Rational fps, bool hevc) noexcept;

}  // namespace naar::render
