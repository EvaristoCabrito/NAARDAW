#include "render/presets.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace naar::render {
namespace {

constexpr std::array<PresetInfo, 8> kPresets{{
    {Preset::WebH264, "web-h264", "Web H.264", ".mp4", true},
    {Preset::WebHevc, "web-hevc", "Web HEVC", ".mp4", true},
    {Preset::MasterProRes, "master-prores", "Master ProRes", ".mov", true},
    {Preset::MasterDnxhr, "master-dnxhr", "Master DNxHR", ".mov", true},
    {Preset::AudioWav, "wav", "Só áudio WAV", ".wav", false},
    {Preset::AudioFlac, "flac", "Só áudio FLAC", ".flac", false},
    {Preset::AudioMp3, "mp3", "Só áudio MP3", ".mp3", false},
    {Preset::Stems, "stems", "Stems", ".wav", false},
}};

}  // namespace

std::span<const PresetInfo> presets() noexcept {
  return kPresets;
}

const PresetInfo& presetInfo(Preset preset) noexcept {
  return kPresets[static_cast<std::size_t>(preset)];
}

bool parsePreset(std::string_view key, Preset* out) noexcept {
  for (const PresetInfo& p : kPresets) {
    if (key == p.key) {
      *out = p.id;
      return true;
    }
  }
  return false;
}

int webBitrateKbps(int width, int height, Rational fps, bool hevc) noexcept {
  const double area = static_cast<double>(width) * height / (1920.0 * 1080.0);
  const double rate =
      fps.den > 0 ? static_cast<double>(fps.num) / static_cast<double>(fps.den) : 30.0;
  double kbps = 8000.0 * area * (rate > 30.5 ? 1.5 : 1.0);
  if (hevc) {
    kbps *= 0.6;
  }
  return std::max(1000, static_cast<int>(std::lround(kbps)));
}

}  // namespace naar::render
