#include "video/compositor.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <numbers>

#include "core/log.h"

namespace naar::video {
namespace {

using Microsoft::WRL::ComPtr;

constexpr char kVertexShader[] = R"(
float4 main(uint id : SV_VertexID) : SV_Position {
  float2 uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
)";

// Para cada pixel do quadro: a posição na imagem (transformação inversa), o
// recorte, a cor pré-multiplicada pelos pesos, e a mistura com o quadro
// anterior (pré-multiplicado também).
constexpr char kPixelShader[] = R"(
cbuffer Layer : register(b0) {
  float4 row0[2];
  float4 row1[2];
  float4 crop[2];    // u mínimo, v mínimo, u máximo, v máximo
  float4 weight[2];  // cor, cobertura
  uint blend;
  uint count;
  float2 pad;
};
SamplerState smp : register(s0);
Texture2D<float4> dst : register(t0);
Texture2D<float4> img0 : register(t1);
Texture2D<float4> img1 : register(t2);

float4 place(Texture2D<float4> img, int i, float2 p) {
  float3 h = float3(p, 1.0);
  float2 uv = float2(dot(row0[i].xyz, h), dot(row1[i].xyz, h));
  if (any(uv < crop[i].xy) || any(uv > crop[i].zw)) {
    return float4(0.0, 0.0, 0.0, 0.0);
  }
  float4 c = img.SampleLevel(smp, uv, 0);
  float a = saturate(c.a);
  return float4(c.rgb * a * weight[i].x, a * weight[i].y);
}

float4 main(float4 pos : SV_Position) : SV_Target {
  float4 d = dst.Load(int3(pos.xy, 0));
  float4 s = place(img0, 0, pos.xy);
  if (count > 1) {
    s += place(img1, 1, pos.xy);
  }
  float3 o;
  if (blend == 1) {
    o = d.rgb + s.rgb;
  } else if (blend == 2) {
    o = d.rgb * (1.0 - s.a) + d.rgb * s.rgb;
  } else if (blend == 3) {
    o = d.rgb + s.rgb - d.rgb * s.rgb;
  } else {
    o = d.rgb * (1.0 - s.a) + s.rgb;
  }
  return float4(o, saturate(d.a + s.a * (1.0 - d.a)));
}
)";

struct Constants {
  float row0[2][4];
  float row1[2][4];
  float crop[2][4];
  float weight[2][4];
  std::uint32_t blend;
  std::uint32_t count;
  float pad[2];
};
static_assert(sizeof(Constants) % 16 == 0);

bool compile(const char* source, std::size_t size, const char* target, ComPtr<ID3DBlob>* out) {
  ComPtr<ID3DBlob> errors;
  const HRESULT hr = D3DCompile(source, size, nullptr, nullptr, nullptr, "main", target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out->GetAddressOf(), &errors);
  if (FAILED(hr)) {
    log::error("Shader do compositor ({}): {}", target,
               errors ? static_cast<const char*>(errors->GetBufferPointer()) : "erro");
    return false;
  }
  return true;
}

// Transformação inversa: do pixel do quadro (centro do pixel) à coordenada
// 0..1 da imagem.
void inverse(const LayerImage& img, int canvasW, int canvasH, int projectW, int projectH,
             float row0[4], float row1[4], float crop[4]) {
  const Layout& l = img.layout;
  const double sw = std::max(img.width, 1);
  const double sh = std::max(img.height, 1);
  const double cw = canvasW;
  const double ch = canvasH;
  const double fit = std::min(cw / sw, ch / sh);
  const double s = fit * std::max(l.scale, 1e-6);
  const double cx = cw / 2.0 + l.x * cw / std::max(projectW, 1);
  const double cy = ch / 2.0 + l.y * ch / std::max(projectH, 1);
  const double rad = l.rotation * std::numbers::pi / 180.0;
  const double cs = std::cos(rad);
  const double sn = std::sin(rad);
  // u = (cos (px - cx) + sin (py - cy)) / (s sw) + 1/2
  // v = (-sin (px - cx) + cos (py - cy)) / (s sh) + 1/2
  row0[0] = static_cast<float>(cs / (s * sw));
  row0[1] = static_cast<float>(sn / (s * sw));
  row0[2] = static_cast<float>(0.5 - (cs * cx + sn * cy) / (s * sw));
  row0[3] = 0.0f;
  row1[0] = static_cast<float>(-sn / (s * sh));
  row1[1] = static_cast<float>(cs / (s * sh));
  row1[2] = static_cast<float>(0.5 - (-sn * cx + cs * cy) / (s * sh));
  row1[3] = 0.0f;
  crop[0] = static_cast<float>(std::clamp(l.cropLeft, 0.0, 1.0));
  crop[1] = static_cast<float>(std::clamp(l.cropTop, 0.0, 1.0));
  crop[2] = static_cast<float>(1.0 - std::clamp(l.cropRight, 0.0, 1.0));
  crop[3] = static_cast<float>(1.0 - std::clamp(l.cropBottom, 0.0, 1.0));
}

}  // namespace

LayerImage placed(ID3D11ShaderResourceView* srv, int width, int height, const Layout& layout,
                  double opacity) {
  LayerImage img;
  img.srv = srv;
  img.width = width;
  img.height = height;
  img.layout = layout;
  img.rgbWeight = static_cast<float>(opacity);
  img.alphaWeight = static_cast<float>(opacity);
  return img;
}

Layer shotLayer(const Shot& shot, Flicks time, ImageRef clip, ImageRef from) {
  Layer layer;
  layer.blend = shot.clip->layout.blend;
  const double opB = shot.clip->opacityAt(time);
  LayerImage ib = placed(clip.srv, clip.width, clip.height, shot.clip->layout, opB);
  layer.images[0] = ib;
  if (shot.from == nullptr) {
    return layer;
  }
  const double opA = shot.from->opacityAt(time);
  const double p = shot.progress;
  LayerImage ia = placed(from.srv, from.width, from.height, shot.from->layout, opA);
  if (shot.clip->transition == Transition::Dissolve) {
    ia.rgbWeight = ia.alphaWeight = static_cast<float>(opA * (1.0 - p));
    ib.rgbWeight = ib.alphaWeight = static_cast<float>(opB * p);
    layer.images[0] = ia;
    layer.images[1] = ib;
    layer.count = 2;
  } else if (p < 0.5) {
    // Fade para preto: a de saída escurece até a metade...
    ia.rgbWeight = static_cast<float>(opA * (1.0 - 2.0 * p));
    layer.images[0] = ia;
  } else {
    // ...e a de chegada clareia a partir do preto.
    ib.rgbWeight = static_cast<float>(opB * (2.0 * p - 1.0));
    layer.images[0] = ib;
  }
  return layer;
}

Layer composedLayer(ImageRef image, Blend blend) {
  Layer layer;
  layer.blend = blend;
  layer.images[0] = placed(image.srv, image.width, image.height, Layout{}, 1.0);
  return layer;
}

bool isPlain(const Layer& layer, int canvasWidth, int canvasHeight) {
  if (layer.count != 1 || layer.blend == Blend::Multiply) {
    return false;
  }
  const LayerImage& img = layer.images[0];
  const Layout& l = img.layout;
  // Proporção da imagem igual à do quadro (com 1 pixel de folga).
  const double fit = std::min(static_cast<double>(canvasWidth) / std::max(img.width, 1),
                              static_cast<double>(canvasHeight) / std::max(img.height, 1));
  const bool covers = std::abs(img.width * fit - canvasWidth) < 1.0 &&
                      std::abs(img.height * fit - canvasHeight) < 1.0;
  return covers && img.rgbWeight == 1.0f && img.alphaWeight == 1.0f && l.x == 0.0 && l.y == 0.0 &&
         l.scale == 1.0 && l.rotation == 0.0 && l.cropLeft == 0.0 && l.cropTop == 0.0 &&
         l.cropRight == 0.0 && l.cropBottom == 0.0;
}

bool Compositor::create(ID3D11Device* device) {
  reset();
  device_ = device;
  ComPtr<ID3DBlob> vs;
  ComPtr<ID3DBlob> ps;
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(Constants);
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  D3D11_SAMPLER_DESC sd{};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  D3D11_RASTERIZER_DESC rd{};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.DepthClipEnable = TRUE;
  D3D11_BLEND_DESC blend{};
  blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  D3D11_DEPTH_STENCIL_DESC dd{};
  if (!compile(kVertexShader, sizeof(kVertexShader) - 1, "vs_4_0", &vs) ||
      !compile(kPixelShader, sizeof(kPixelShader) - 1, "ps_4_0", &ps) ||
      FAILED(
          device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vs_)) ||
      FAILED(
          device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_)) ||
      FAILED(device->CreateBuffer(&bd, nullptr, &constants_)) ||
      FAILED(device->CreateSamplerState(&sd, &sampler_)) ||
      FAILED(device->CreateRasterizerState(&rd, &raster_)) ||
      FAILED(device->CreateBlendState(&blend, &blend_)) ||
      FAILED(device->CreateDepthStencilState(&dd, &depth_))) {
    log::error("Compositor de vídeo não foi criado");
    reset();
    return false;
  }
  return true;
}

void Compositor::reset() {
  vs_.Reset();
  ps_.Reset();
  constants_.Reset();
  sampler_.Reset();
  raster_.Reset();
  blend_.Reset();
  depth_.Reset();
  targets_[0].reset();
  targets_[1].reset();
  pool_.clear();
  device_ = nullptr;
}

void Compositor::setFormat(DXGI_FORMAT format) {
  if (format != format_) {
    format_ = format;
    pool_.clear();
  }
}

bool Compositor::ensureTargets(int width, int height) {
  // Dois alvos livres do tamanho pedido. Um quadro ainda nas mãos de quem
  // chamou (o preview mostrando o anterior) não é reescrito.
  std::erase_if(pool_, [&](const auto& f) {
    return f.use_count() == 1 && (f->width != width || f->height != height);
  });
  int found = 0;
  for (const auto& f : pool_) {
    if (found < 2 && f.use_count() == 1 && f->width == width && f->height == height) {
      targets_[found++] = f;
    }
  }
  while (found < 2) {
    auto f = std::make_shared<CachedFrame>();
    f->width = width;
    f->height = height;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format_;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &f->texture)) ||
        FAILED(device_->CreateShaderResourceView(f->texture.Get(), nullptr, &f->srv)) ||
        FAILED(device_->CreateRenderTargetView(f->texture.Get(), nullptr, &f->rtv))) {
      log::error("Alvo do compositor de {}x{} não foi criado", width, height);
      return false;
    }
    pool_.push_back(f);
    targets_[found++] = std::move(f);
  }
  return true;
}

std::shared_ptr<const CachedFrame> Compositor::compose(ID3D11DeviceContext* ctx, int width,
                                                       int height, int projectWidth,
                                                       int projectHeight,
                                                       std::span<const Layer> layers,
                                                       bool transparent) {
  if (!ready() || width <= 0 || height <= 0 || !ensureTargets(width, height)) {
    return nullptr;
  }
  for (const Layer& layer : layers) {
    for (int i = 0; i < layer.count; ++i) {
      if (layer.images[i].srv == nullptr) {
        return nullptr;
      }
    }
  }
  int cur = 0;
  const float clear[4] = {0.0f, 0.0f, 0.0f, transparent ? 0.0f : 1.0f};
  ctx->ClearRenderTargetView(targets_[cur]->rtv.Get(), clear);

  D3D11_VIEWPORT vp{};
  vp.Width = static_cast<float>(width);
  vp.Height = static_cast<float>(height);
  vp.MaxDepth = 1.0f;
  ctx->OMSetBlendState(blend_.Get(), nullptr, 0xFFFFFFFFu);
  ctx->OMSetDepthStencilState(depth_.Get(), 0);
  ctx->RSSetViewports(1, &vp);
  ctx->RSSetState(raster_.Get());
  ctx->IASetInputLayout(nullptr);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->VSSetShader(vs_.Get(), nullptr, 0);
  ctx->GSSetShader(nullptr, nullptr, 0);
  ctx->HSSetShader(nullptr, nullptr, 0);
  ctx->DSSetShader(nullptr, nullptr, 0);
  ctx->PSSetShader(ps_.Get(), nullptr, 0);
  ID3D11Buffer* cb = constants_.Get();
  ctx->PSSetConstantBuffers(0, 1, &cb);
  ID3D11SamplerState* smp = sampler_.Get();
  ctx->PSSetSamplers(0, 1, &smp);
  for (const Layer& layer : layers) {
    Constants k{};
    k.blend = static_cast<std::uint32_t>(layer.blend);
    k.count = static_cast<std::uint32_t>(std::clamp(layer.count, 1, 2));
    for (std::uint32_t i = 0; i < k.count; ++i) {
      const LayerImage& img = layer.images[i];
      inverse(img, width, height, projectWidth, projectHeight, k.row0[i], k.row1[i], k.crop[i]);
      k.weight[i][0] = std::clamp(img.rgbWeight, 0.0f, 1.0f);
      k.weight[i][1] = std::clamp(img.alphaWeight, 0.0f, 1.0f);
    }
    ctx->UpdateSubresource(constants_.Get(), 0, nullptr, &k, 0, 0);
    const int next = 1 - cur;
    ID3D11RenderTargetView* rtv = targets_[next]->rtv.Get();
    ID3D11ShaderResourceView* none[3] = {};
    ctx->PSSetShaderResources(0, 3, none);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ID3D11ShaderResourceView* srvs[3] = {targets_[cur]->srv.Get(), layer.images[0].srv,
                                         k.count > 1 ? layer.images[1].srv : layer.images[0].srv};
    ctx->PSSetShaderResources(0, 3, srvs);
    ctx->Draw(3, 0);
    cur = next;
  }
  ID3D11ShaderResourceView* none[3] = {};
  ctx->PSSetShaderResources(0, 3, none);
  ctx->OMSetRenderTargets(0, nullptr, nullptr);
  std::shared_ptr<const CachedFrame> out = targets_[cur];
  targets_[0].reset();
  targets_[1].reset();
  return out;
}

}  // namespace naar::video
