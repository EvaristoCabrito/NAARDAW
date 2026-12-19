#pragma once

// Conversão de quadros de vídeo para BGRA na GPU (etapa 6, seção 7): YUV em
// dois planos (NV12/P010, saída do D3D11VA), em três planos (saída dos
// decodificadores por software) ou RGBA já convertido, com a matriz e a faixa
// do arquivo, escalado para o tamanho do destino (qualidade do preview). HDR
// (PQ ou HLG) vira SDR com um mapeamento de tons simples.
//
// Usa o contexto imediato: quem chama segura a trava do dispositivo
// (platform::DeviceLock) durante convert().

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>

namespace naar::video {

using Microsoft::WRL::ComPtr;

enum class Matrix : std::uint8_t { Bt601, Bt709, Bt2020 };
enum class Transfer : std::uint8_t { Sdr, Pq, Hlg };

struct ColorInfo {
  Matrix matrix = Matrix::Bt709;
  bool fullRange = false;
  Transfer transfer = Transfer::Sdr;
  int bitDepth = 8;
  // Amostras de bitDepth bits guardadas em 16 bits: alinhadas em cima (P010)
  // ou embaixo (yuv420p10le).
  bool msbAligned = false;
};

struct ConvertSource {
  enum class Layout : std::uint8_t { TwoPlane, ThreePlane, Rgba };
  Layout layout = Layout::TwoPlane;
  // TwoPlane: Y, UV. ThreePlane: Y, U, V. Rgba: a imagem.
  ID3D11ShaderResourceView* planes[3] = {};
  ColorInfo color;
};

class FrameConverter {
 public:
  bool create(ID3D11Device* device);
  void reset();
  bool ready() const { return vs_ != nullptr; }

  // Desenha a fonte inteira em dst (width x height pixels).
  void convert(ID3D11DeviceContext* ctx, const ConvertSource& src, ID3D11RenderTargetView* dst,
               int width, int height);

 private:
  ComPtr<ID3D11VertexShader> vs_;
  ComPtr<ID3D11PixelShader> ps_[3];
  ComPtr<ID3D11Buffer> constants_;
  ComPtr<ID3D11SamplerState> sampler_;
  ComPtr<ID3D11RasterizerState> raster_;
  ComPtr<ID3D11BlendState> blend_;
  ComPtr<ID3D11DepthStencilState> depth_;
};

}  // namespace naar::video
