#pragma once

// Imagens da exportação (seções 7 e 11): para cada quadro de saída, as
// camadas que o preview mostraria naquele instante (video::shotAt), com cada
// clip decodificado do arquivo original na GPU (ou por software), os efeitos
// OFX na CPU, e a composição na GPU (video::Compositor) no tamanho da
// exportação. O quadro composto vem para a CPU em NV12 (BT.709 limitado,
// convertido na GPU) ou BGRA.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/time.h"
#include "render/media_writer.h"
#include "video/compositor.h"
#include "video/effects.h"
#include "video/layer_processor.h"
#include "video/video_timeline.h"

struct ID3D11Multithread;

namespace naar::render {

class VideoRenderer {
 public:
  VideoRenderer();
  ~VideoRenderer();
  VideoRenderer(const VideoRenderer&) = delete;
  VideoRenderer& operator=(const VideoRenderer&) = delete;

  // width e height pares. effects: o host OFX (nullptr: um clip com efeitos
  // é erro).
  bool open(ID3D11Device* device, ID3D11Multithread* lock, bool hardwareDecode,
            video::VideoTimeline timeline, int width, int height, PixelInput format,
            video::EffectHost* effects, std::string* error);

  // A imagem do instante `time` (o início do quadro de saída).
  bool render(Flicks time, std::string* error);
  // Planos da última imagem: NV12 (Y, UV) ou BGRA (só o primeiro).
  const std::uint8_t* const* planes() const { return planePtrs_; }
  const int* strides() const { return strides_; }
  // Bytes do plano i (0 se não existir).
  std::size_t planeBytes(int i) const { return buffers_[i].size(); }

  std::int64_t decodedFrames() const;
  int hardwareDecoders() const { return hardwareDecoders_; }

 private:
  using ComPtrTexture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
  struct Image {
    ComPtrTexture texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    int width = 0;
    int height = 0;
  };
  struct Source {
    ID3D11ShaderResourceView* srv = nullptr;
    int width = 0;  // proporção (tamanho da fonte)
    int height = 0;
  };

  // Imagem do clip sem posicionar (decodificada, ou com os efeitos).
  bool clipSource(const video::VideoTimeline::Clip& clip, Flicks time, Source* out,
                  std::string* error);
  bool processedSource(const video::ProcessItem& item, Flicks time, std::uint64_t slot, Source* out,
                       std::string* error);
  Image* image(std::uint64_t slot, int width, int height, DXGI_FORMAT format);
  void fillBlack();
  bool readBack(ID3D11ShaderResourceView* composite, std::string* error);

  ID3D11Device* device_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
  ID3D11Multithread* lock_ = nullptr;
  bool hardware_ = true;
  video::VideoTimeline timeline_;
  int width_ = 0;
  int height_ = 0;
  PixelInput format_ = PixelInput::Nv12;
  video::FrameConverter converter_;
  video::Compositor compositor_;
  std::unique_ptr<video::LayerProcessor> processor_;
  video::CpuImage cpu_;

  ComPtrTexture rgb_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rgbTarget_;
  ComPtrTexture lumaTex_;
  ComPtrTexture chromaTex_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> lumaTarget_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> chromaTarget_;
  ComPtrTexture staging_[2];
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> lumaPs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> chromaPs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> copyPs_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;

  std::vector<std::uint8_t> buffers_[2];
  const std::uint8_t* planePtrs_[2] = {nullptr, nullptr};
  int strides_[2] = {0, 0};

  std::map<std::uint64_t, std::unique_ptr<video::FrameReader>> readers_;  // por clip
  std::map<std::uint64_t, Image> images_;  // por clip (ou camada processada)
  std::uint64_t lastSignature_ = 0;
  bool hasLast_ = false;
  std::int64_t decoded_ = 0;
  int hardwareDecoders_ = 0;
};

}  // namespace naar::render
