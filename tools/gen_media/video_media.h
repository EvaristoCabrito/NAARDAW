#pragma once

// Vídeos de teste do naar-gen-media (etapa 6, seção 15; D-075).

#include <cstdint>
#include <filesystem>
#include <string>

#include "h264_writer.h"

namespace naar::testmedia {

// Hevc (etapa 8, proxies): só com um codificador de hardware da máquina
// (NVENC, AMF, Quick Sync ou Media Foundation); sem ele, writeVideo falha com
// kNoHevcEncoder no erro. O FFmpeg do build é LGPL, sem x265 (D-075).
enum class VideoCodec : std::uint8_t { H264, Mjpeg, ProRes, Hevc };
inline constexpr const char* kNoHevcEncoder = "sem codificador HEVC";

struct VideoSpec {
  int width = 1920;
  int height = 1080;
  int fpsNum = 60;
  int fpsDen = 1;
  double seconds = 60.0;
  VideoCodec codec = VideoCodec::H264;
  int gop = 0;           // 0: 2 segundos
  bool texture = false;  // H.264: ruído em movimento (bench) em vez de fundo plano
  bool flash = true;     // fundo plano: quadro branco a cada segundo (sincronia)
  bool audio = true;     // estéreo 48 kHz: bip de 1 kHz e 10 ms junto de cada flash
};

// Quadro do flash do segundo k e a amostra (48 kHz) em que o bip começa:
// o início exato desse quadro.
std::int64_t flashFrame(const VideoSpec& s, int second);
std::int64_t beepSample(const VideoSpec& s, int second);

// Grava em path (.mp4 para H.264 e MJPEG, .mov para ProRes e HEVC). Cada quadro
// leva o próprio número no código da última fileira (h264_writer.h).
bool writeVideo(const std::filesystem::path& path, const VideoSpec& spec, std::string* error);

}  // namespace naar::testmedia
