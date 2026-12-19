#pragma once

// Decodificador de um fluxo de vídeo (etapa 6, seção 7). Usa D3D11VA no
// dispositivo único do programa quando o driver decodifica o codec (H.264,
// HEVC, VP9, AV1 em 4:2:0); senão, o decodificador por software do FFmpeg
// com várias threads (ProRes, DNxHD, MJPEG, PNG e o que a GPU não faz).
//
// Quadros numerados pela taxa do fluxo a partir do início (pts arredondado
// para o quadro mais próximo). Uma thread por decodificador; render() usa o
// contexto imediato e pede a trava do dispositivo.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/time.h"
#include "video/frame_converter.h"

struct ID3D11Multithread;

namespace naar::video {

class VideoDecoder {
 public:
  struct Options {
    ID3D11Device* device = nullptr;     // nullptr: sem GPU (só decodifica)
    ID3D11Multithread* lock = nullptr;  // trava do dispositivo
    bool hardware = true;               // tentar D3D11VA
    int threads = 0;                    // software: 0 = automático
  };

  VideoDecoder();
  ~VideoDecoder();
  VideoDecoder(const VideoDecoder&) = delete;
  VideoDecoder& operator=(const VideoDecoder&) = delete;

  // fileStream: índice do fluxo no arquivo (MediaStream::index).
  bool open(const std::string& path, int fileStream, const Options& options, std::string* error);
  void close();
  bool isOpen() const;

  // O último quadro decodificado veio da GPU.
  bool hardwareFrames() const;
  // O arquivo é HDR (PQ ou HLG): o preview converte para SDR (seção 7).
  bool hdr() const;
  int width() const;
  int height() const;
  Rational frameRate() const;
  std::int64_t frameCount() const;  // estimado pela duração (0: desconhecido)

  // Posiciona no quadro-chave anterior a `frame`: os próximos decodeNext()
  // começam nele e chegam a `frame` em ordem.
  bool seek(std::int64_t frame);
  // Quadro-chave mais recente em ou antes de `frame`, pelo índice do arquivo
  // (-1: sem índice).
  std::int64_t keyframeAtOrBefore(std::int64_t frame) const;
  // Todos os quadros-chave do índice, em ordem (vazio: sem índice).
  std::vector<std::int64_t> keyframes() const;
  // Decodifica o próximo quadro. false no fim do fluxo ou em erro.
  bool decodeNext(std::int64_t* frame);
  bool atEnd() const;
  // Índice que o próximo decodeNext() deve devolver (-1 logo depois de seek).
  std::int64_t nextFrame() const;

  // Converte o último quadro decodificado em dst (width x height). Segura a
  // trava do dispositivo.
  bool render(FrameConverter& converter, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* dst,
              int width, int height);
  // O último quadro (decodificado por software) em RGBA 8 bits, width x
  // height, linhas contíguas (miniaturas).
  bool readRgba(int width, int height, std::vector<std::uint8_t>* out);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace naar::video
