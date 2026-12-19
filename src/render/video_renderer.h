#pragma once

// Imagens da exportação (seção 7): para cada quadro de saída, o clip que o
// preview mostraria naquele instante (video::locateClip), decodificado do
// arquivo original na GPU (ou por software), convertido e redimensionado na
// GPU para o tamanho da exportação e trazido para a CPU, em NV12 (BT.709
// limitado, convertido na GPU) ou BGRA.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/time.h"
#include "render/media_writer.h"
#include "video/frame_converter.h"
#include "video/video_decoder.h"
#include "video/video_player.h"

struct ID3D11Multithread;

namespace naar::render {

class VideoRenderer {
 public:
  VideoRenderer();
  ~VideoRenderer();
  VideoRenderer(const VideoRenderer&) = delete;
  VideoRenderer& operator=(const VideoRenderer&) = delete;

  // width e height pares.
  bool open(ID3D11Device* device, ID3D11Multithread* lock, bool hardwareDecode,
            video::VideoTimeline timeline, int width, int height, PixelInput format,
            std::string* error);

  // A imagem do instante `time` (o início do quadro de saída).
  bool render(Flicks time, std::string* error);
  // Planos da última imagem: NV12 (Y, UV) ou BGRA (só o primeiro).
  const std::uint8_t* const* planes() const { return planePtrs_; }
  const int* strides() const { return strides_; }
  // Bytes do plano i (0 se não existir).
  std::size_t planeBytes(int i) const { return buffers_[i].size(); }

  std::int64_t decodedFrames() const { return decoded_; }
  int hardwareDecoders() const { return hardwareDecoders_; }

 private:
  using ComPtrTexture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
  struct Decoder {
    std::unique_ptr<video::VideoDecoder> decoder;
    Flicks end = 0;              // fim do clip na timeline
    std::int64_t decoded = -1;   // último quadro decodificado
    std::int64_t rendered = -1;  // quadro que está em planes()
  };

  Decoder* decoderFor(const video::VideoTimeline::Clip& clip, std::string* error);
  bool convertDecoded(Decoder& d, std::string* error);
  void fillBlack();
  bool readBack(std::string* error);

  ID3D11Device* device_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
  ID3D11Multithread* lock_ = nullptr;
  bool hardware_ = true;
  video::VideoTimeline timeline_;
  int width_ = 0;
  int height_ = 0;
  PixelInput format_ = PixelInput::Nv12;
  video::FrameConverter converter_;

  ComPtrTexture rgb_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rgbTarget_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rgbView_;
  ComPtrTexture lumaTex_;
  ComPtrTexture chromaTex_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> lumaTarget_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> chromaTarget_;
  ComPtrTexture staging_[2];
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> lumaPs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> chromaPs_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;

  std::vector<std::uint8_t> buffers_[2];
  const std::uint8_t* planePtrs_[2] = {nullptr, nullptr};
  int strides_[2] = {0, 0};

  std::map<std::uint64_t, Decoder> decoders_;
  std::uint64_t shownClip_ = 0;  // clip de planes() (0: preto)
  bool blackShown_ = false;
  std::int64_t decoded_ = 0;
  int hardwareDecoders_ = 0;
};

}  // namespace naar::render
