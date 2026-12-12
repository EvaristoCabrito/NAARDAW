#pragma once

// Leitura de arquivos de áudio pelo FFmpeg (seção 5, "Streaming de disco").
// Nunca roda na thread de áudio: é usada pela thread de disco, pela de picos
// e pela importação.

#include <cstdint>
#include <memory>
#include <string>

#include "model/project.h"

namespace naar::audio {

// Lê os fluxos e a duração do arquivo, mais tamanho, data e o hash rápido
// (tamanho + data + 64 KB iniciais, seção 4). path: UTF-8.
bool probeMedia(const std::string& path, model::Media* out, std::string* error);

// Hash rápido: FNV-1a de 64 bits sobre tamanho, data e os primeiros 64 KB.
std::uint64_t quickHash(const std::string& path, std::uint64_t size, std::uint64_t time);

// Decodifica um fluxo de áudio já convertido para float estéreo planar na taxa
// pedida. Mono vai igual para os dois lados; mais de 2 canais são mixados
// para estéreo pelo libswresample.
class AudioDecoder {
 public:
  AudioDecoder();
  ~AudioDecoder();
  AudioDecoder(const AudioDecoder&) = delete;
  AudioDecoder& operator=(const AudioDecoder&) = delete;

  // audioStream: n-ésimo fluxo de áudio do arquivo. outputRate 0: a do arquivo.
  bool open(const std::string& path, int audioStream, int outputRate, std::string* error);
  void close();
  bool isOpen() const noexcept;

  int sourceRate() const noexcept;
  int sourceChannels() const noexcept;
  // Duração na taxa de saída (0 se o arquivo não informar).
  std::int64_t lengthFrames() const noexcept;

  // A próxima leitura começa no quadro `frame` (taxa de saída). Exato na
  // mesma taxa; com conversão de taxa, exato até a fase do filtro.
  bool seek(std::int64_t frame);
  std::int64_t position() const noexcept;

  // Lê até `frames` quadros. Devolve quantos leu; menos que o pedido só no fim
  // do arquivo (ou erro de leitura, que conta como fim).
  int read(float* left, float* right, int frames);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace naar::audio
