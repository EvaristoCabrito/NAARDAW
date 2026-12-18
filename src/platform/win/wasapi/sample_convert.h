#pragma once

// Conversão entre canais planares float32 e o formato intercalado do
// dispositivo, nos dois sentidos. Sem alocação: roda na thread de áudio.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace naar::platform::wasapi {

enum class SampleFormat : std::uint8_t {
  Float32,    // 32 bits float
  Int32,      // 32 bits inteiros, 32 válidos
  Int24In32,  // contêiner de 32 bits, 24 bits válidos (alinhados à esquerda)
  Int24,      // 24 bits compactados (3 bytes)
  Int16,
};

constexpr std::uint32_t bytesPerSample(SampleFormat f) noexcept {
  switch (f) {
    case SampleFormat::Int24:
      return 3;
    case SampleFormat::Int16:
      return 2;
    default:
      return 4;
  }
}

constexpr const char* sampleFormatName(SampleFormat f) noexcept {
  switch (f) {
    case SampleFormat::Float32:
      return "float32";
    case SampleFormat::Int32:
      return "int32";
    case SampleFormat::Int24In32:
      return "int24-em-32";
    case SampleFormat::Int24:
      return "int24";
    case SampleFormat::Int16:
      return "int16";
  }
  return "?";
}

// Converte [-1, 1] para inteiro com arredondamento e saturação.
inline std::int32_t floatToInt(float v, int bits) noexcept {
  const double maxPos = static_cast<double>((std::int64_t{1} << (bits - 1)) - 1);
  const double minNeg = -static_cast<double>(std::int64_t{1} << (bits - 1));
  double s = static_cast<double>(v) * (maxPos + 1.0);
  if (!(s == s)) {  // NaN vira silêncio
    s = 0.0;
  }
  s = std::nearbyint(s);
  if (s > maxPos) {
    s = maxPos;
  } else if (s < minNeg) {
    s = minNeg;
  }
  return static_cast<std::int32_t>(s);
}

// planar[ch][frame] -> dest intercalado com deviceChannels canais.
// Canais do dispositivo além de sourceChannels recebem silêncio.
inline void interleave(const float* const* planar, std::uint32_t sourceChannels,
                       std::uint32_t deviceChannels, std::uint32_t frames, SampleFormat format,
                       void* dest) noexcept {
  auto* out = static_cast<std::uint8_t*>(dest);
  const std::uint32_t bps = bytesPerSample(format);
  for (std::uint32_t f = 0; f < frames; ++f) {
    for (std::uint32_t c = 0; c < deviceChannels; ++c) {
      const float v = c < sourceChannels ? planar[c][f] : 0.0f;
      switch (format) {
        case SampleFormat::Float32: {
          const float clean = (v == v) ? v : 0.0f;
          std::memcpy(out, &clean, 4);
          break;
        }
        case SampleFormat::Int32: {
          const std::int32_t s = floatToInt(v, 32);
          std::memcpy(out, &s, 4);
          break;
        }
        case SampleFormat::Int24In32: {
          const std::int32_t s = floatToInt(v, 24) * 256;  // 24 bits na parte alta
          std::memcpy(out, &s, 4);
          break;
        }
        case SampleFormat::Int24: {
          const std::int32_t s = floatToInt(v, 24);
          out[0] = static_cast<std::uint8_t>(s & 0xFF);
          out[1] = static_cast<std::uint8_t>((s >> 8) & 0xFF);
          out[2] = static_cast<std::uint8_t>((s >> 16) & 0xFF);
          break;
        }
        case SampleFormat::Int16: {
          const auto s = static_cast<std::int16_t>(floatToInt(v, 16));
          std::memcpy(out, &s, 2);
          break;
        }
      }
      out += bps;
    }
  }
}

// src intercalado com deviceChannels canais -> planar[ch][offset + frame],
// os primeiros `channels` canais. silent: só zeros (pacote marcado silencioso).
inline void deinterleave(const void* src, std::uint32_t deviceChannels, std::uint32_t frames,
                         SampleFormat format, bool silent, float* const* planar,
                         std::uint32_t channels, std::size_t offset) noexcept {
  const auto* in = static_cast<const std::uint8_t*>(src);
  const std::uint32_t bps = bytesPerSample(format);
  for (std::uint32_t f = 0; f < frames; ++f) {
    for (std::uint32_t c = 0; c < deviceChannels; ++c) {
      if (c < channels) {
        float v = 0.0f;
        if (!silent) {
          switch (format) {
            case SampleFormat::Float32:
              std::memcpy(&v, in, 4);
              v = (v == v) ? v : 0.0f;
              break;
            case SampleFormat::Int32: {
              std::int32_t s = 0;
              std::memcpy(&s, in, 4);
              v = static_cast<float>(static_cast<double>(s) / 2147483648.0);
              break;
            }
            case SampleFormat::Int24In32: {
              std::int32_t s = 0;
              std::memcpy(&s, in, 4);
              v = static_cast<float>(static_cast<double>(s / 256) / 8388608.0);
              break;
            }
            case SampleFormat::Int24: {
              std::int32_t s = in[0] | (in[1] << 8) | (in[2] << 16);
              if ((s & 0x800000) != 0) {
                s -= 0x1000000;
              }
              v = static_cast<float>(static_cast<double>(s) / 8388608.0);
              break;
            }
            case SampleFormat::Int16: {
              std::int16_t s = 0;
              std::memcpy(&s, in, 2);
              v = static_cast<float>(static_cast<double>(s) / 32768.0);
              break;
            }
          }
        }
        planar[c][offset + f] = v;
      }
      in += bps;
    }
  }
}

}  // namespace naar::platform::wasapi