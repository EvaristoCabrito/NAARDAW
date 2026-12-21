#pragma once

// Composição das camadas de vídeo na GPU (etapa 8, seção 7): alvo na
// resolução pedida em R16G16B16A16_FLOAT; cada camada, de baixo para cima, é
// recortada, posicionada (posição, escala, rotação), pesada pela opacidade e
// misturada ao que já está no quadro (normal, somar, multiplicar, tela). Uma
// camada pode juntar duas imagens: as transições dissolver e fade para preto.
//
// Uma passada por camada, em dois alvos alternados (a passada lê o quadro
// anterior). Usa o contexto imediato: quem chama segura a trava do
// dispositivo (platform::DeviceLock).

#include <d3d11.h>
#include <wrl/client.h>

#include <memory>
#include <span>
#include <vector>

#include "video/frame_cache.h"
#include "video/video_timeline.h"

namespace naar::video {

// Uma imagem posicionada no quadro.
struct LayerImage {
  ID3D11ShaderResourceView* srv = nullptr;  // RGBA não pré-multiplicado
  // Tamanho da imagem para a proporção (o da fonte, não o da textura, que
  // pode estar reduzida pela qualidade ou ser um proxy).
  int width = 0;
  int height = 0;
  Layout layout;             // a opacidade não conta aqui: vale rgbWeight e alphaWeight
  float rgbWeight = 1.0f;    // multiplica a cor (fade para preto)
  float alphaWeight = 1.0f;  // multiplica a cobertura (opacidade, dissolver)
};

struct Layer {
  LayerImage images[2];
  int count = 1;  // 1 ou 2 (as duas somam: dissolver)
  Blend blend = Blend::Normal;
};

// Uma textura e o tamanho da imagem (proporção).
struct ImageRef {
  ID3D11ShaderResourceView* srv = nullptr;
  int width = 0;
  int height = 0;
};
// A camada que um shot (shotAt) mostra no instante: o clip com a opacidade
// do instante e, numa transição dissolver ou fade para preto, o clip de
// saída (from). A mistura é a do clip de chegada.
Layer shotLayer(const Shot& shot, Flicks time, ImageRef clip, ImageRef from);
// A camada de uma transição OFX: a imagem já posicionada no quadro.
Layer composedLayer(ImageRef image, Blend blend);

// Pesos de uma camada simples com a opacidade do instante.
LayerImage placed(ID3D11ShaderResourceView* srv, int width, int height, const Layout& layout,
                  double opacity);
// A camada é a própria imagem sem mudança: cobre o quadro inteiro, sem
// rotação nem recorte, opaca e numa mistura que sobre preto dá a imagem.
bool isPlain(const Layer& layer, int canvasWidth, int canvasHeight);

class Compositor {
 public:
  bool create(ID3D11Device* device);
  void reset();
  bool ready() const { return ps_ != nullptr; }

  // Compõe sobre preto opaco (ou transparente) num quadro width x height.
  // projectWidth e projectHeight dão a unidade de Layout::x e y. Devolve o
  // quadro (válido até o próximo compose), ou nullptr se faltar textura.
  std::shared_ptr<const CachedFrame> compose(ID3D11DeviceContext* ctx, int width, int height,
                                             int projectWidth, int projectHeight,
                                             std::span<const Layer> layers,
                                             bool transparent = false);

  // Formato dos alvos (R16G16B16A16_FLOAT por padrão).
  void setFormat(DXGI_FORMAT format);

 private:
  bool ensureTargets(int width, int height);

  ID3D11Device* device_ = nullptr;
  DXGI_FORMAT format_ = DXGI_FORMAT_R16G16B16A16_FLOAT;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_;
  std::vector<std::shared_ptr<CachedFrame>> pool_;
  std::shared_ptr<CachedFrame> targets_[2];  // os dois da composição em curso
};

}  // namespace naar::video
