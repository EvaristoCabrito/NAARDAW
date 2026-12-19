#pragma once

// Grava o arquivo exportado com os codificadores e os contêineres do FFmpeg
// (seção 11): um fluxo de vídeo e/ou um de áudio estéreo. O vídeo chega em
// NV12 (codificadores H.264/HEVC) ou BGRA (convertido aqui para o formato do
// ProRes e do DNxHR); o áudio chega em float planar e é convertido para o
// formato da amostra do codificador.
//
// O tempo de cada quadro e de cada amostra é a contagem do que já entrou:
// quadro n no tempo n / fps, amostra k no tempo k / taxa (seção 9, "Na
// exportação").

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "core/time.h"

namespace naar::render {

struct VideoStreamSpec {
  std::string encoder;  // h264_nvenc, hevc_mf, prores_ks, dnxhd...
  int width = 0;        // par
  int height = 0;       // par
  Rational frameRate{30, 1};
  int bitrateKbps = 0;  // > 0: VBR com esta taxa média (Web)
};

struct AudioStreamSpec {
  std::string encoder;  // aac, libmp3lame, flac, pcm_s16le, pcm_s24le, pcm_f32le
  int sampleRate = 48000;
  int bitrateKbps = 0;  // aac e mp3
  bool dither = false;  // pcm_s16le: dither TPDF (sequência fixa: mesmo resultado sempre)
};

enum class PixelInput : std::uint8_t { Nv12, Bgra };

class MediaWriter {
 public:
  MediaWriter();
  ~MediaWriter();  // sem finish(): fecha sem completar o arquivo
  MediaWriter(const MediaWriter&) = delete;
  MediaWriter& operator=(const MediaWriter&) = delete;

  // container: nome do formato no FFmpeg (mp4, mov, wav, flac, mp3).
  // faststart: MP4 com o índice no começo (para a web).
  bool open(const std::filesystem::path& file, const char* container, const VideoStreamSpec* video,
            const AudioStreamSpec* audio, bool faststart, std::string* error);

  PixelInput pixelInput() const;

  // Um quadro. Nv12: planes[0] = Y, planes[1] = UV intercalado. Bgra: planes[0].
  bool writeVideo(const std::uint8_t* const planes[2], const int strides[2], std::string* error);
  // frames amostras de cada canal (esquerdo, direito).
  bool writeAudio(const float* const channels[2], int frames, std::string* error);
  // Esvazia os codificadores, grava o índice e fecha o arquivo.
  bool finish(std::string* error);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Taxa de amostragem do áudio que o codificador aceita mais perto de `rate`
// (MP3: 32, 44,1 ou 48 kHz).
int supportedSampleRate(const char* encoder, int rate);

}  // namespace naar::render
