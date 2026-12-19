#include "render/video_renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <format>

#include "core/log.h"
#include "platform/win/d3d11_device.h"

namespace naar::render {
namespace {

using Microsoft::WRL::ComPtr;

constexpr char kVertexShader[] = R"(
float4 main(uint id : SV_VertexID) : SV_Position {
  float2 uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
)";

// R'G'B' para Y'CbCr BT.709 de faixa limitada, em 8 bits. O croma é a média
// dos 4 pixels de cada bloco 2x2 (4:2:0).
constexpr char kLumaShader[] = R"(
Texture2D<float4> rgb : register(t0);
float main(float4 pos : SV_Position) : SV_Target {
  float3 c = rgb.Load(int3(pos.xy, 0)).rgb;
  return (16.0 + 219.0 * dot(c, float3(0.2126, 0.7152, 0.0722))) / 255.0;
}
)";

constexpr char kChromaShader[] = R"(
Texture2D<float4> rgb : register(t0);
float2 main(float4 pos : SV_Position) : SV_Target {
  int2 p = int2(pos.xy) * 2;
  float3 c = (rgb.Load(int3(p, 0)).rgb + rgb.Load(int3(p + int2(1, 0), 0)).rgb +
              rgb.Load(int3(p + int2(0, 1), 0)).rgb + rgb.Load(int3(p + int2(1, 1), 0)).rgb) * 0.25;
  float y = dot(c, float3(0.2126, 0.7152, 0.0722));
  float2 cbcr = float2((c.b - y) / 1.8556, (c.r - y) / 1.5748);
  return (128.0 + 224.0 * cbcr) / 255.0;
}
)";

bool compile(const char* source, std::size_t size, const char* target, ComPtr<ID3DBlob>* out) {
  ComPtr<ID3DBlob> errors;
  const HRESULT hr = D3DCompile(source, size, nullptr, nullptr, nullptr, "main", target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out->GetAddressOf(), &errors);
  if (FAILED(hr)) {
    log::error("Shader da exportação ({}): {}", target,
               errors ? static_cast<const char*>(errors->GetBufferPointer()) : "erro");
    return false;
  }
  return true;
}

bool makeTexture(ID3D11Device* device, DXGI_FORMAT format, int w, int h, bool staging,
                 ComPtr<ID3D11Texture2D>* out) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(w);
  desc.Height = static_cast<UINT>(h);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  if (staging) {
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  } else {
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  }
  return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, out->ReleaseAndGetAddressOf()));
}

}  // namespace

VideoRenderer::VideoRenderer() = default;

VideoRenderer::~VideoRenderer() {
  decoders_.clear();
}

bool VideoRenderer::open(ID3D11Device* device, ID3D11Multithread* lock, bool hardwareDecode,
                         video::VideoTimeline timeline, int width, int height, PixelInput format,
                         std::string* error) {
  device_ = device;
  lock_ = lock;
  hardware_ = hardwareDecode;
  timeline_ = std::move(timeline);
  width_ = width;
  height_ = height;
  format_ = format;
  device_->GetImmediateContext(&ctx_);
  const platform::DeviceLock guard(lock_);
  if (!converter_.create(device_)) {
    *error = "conversor de vídeo";
    return false;
  }
  bool ok = makeTexture(device_, DXGI_FORMAT_B8G8R8A8_UNORM, width_, height_, false, &rgb_) &&
            SUCCEEDED(device_->CreateRenderTargetView(rgb_.Get(), nullptr, &rgbTarget_)) &&
            SUCCEEDED(device_->CreateShaderResourceView(rgb_.Get(), nullptr, &rgbView_));
  if (ok && format_ == PixelInput::Nv12) {
    ComPtr<ID3DBlob> vs;
    ComPtr<ID3DBlob> luma;
    ComPtr<ID3DBlob> chroma;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    ok =
        compile(kVertexShader, sizeof(kVertexShader) - 1, "vs_5_0", &vs) &&
        compile(kLumaShader, sizeof(kLumaShader) - 1, "ps_5_0", &luma) &&
        compile(kChromaShader, sizeof(kChromaShader) - 1, "ps_5_0", &chroma) &&
        SUCCEEDED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                              &vs_)) &&
        SUCCEEDED(device_->CreatePixelShader(luma->GetBufferPointer(), luma->GetBufferSize(),
                                             nullptr, &lumaPs_)) &&
        SUCCEEDED(device_->CreatePixelShader(chroma->GetBufferPointer(), chroma->GetBufferSize(),
                                             nullptr, &chromaPs_)) &&
        SUCCEEDED(device_->CreateRasterizerState(&rd, &raster_)) &&
        makeTexture(device_, DXGI_FORMAT_R8_UNORM, width_, height_, false, &lumaTex_) &&
        makeTexture(device_, DXGI_FORMAT_R8G8_UNORM, width_ / 2, height_ / 2, false, &chromaTex_) &&
        SUCCEEDED(device_->CreateRenderTargetView(lumaTex_.Get(), nullptr, &lumaTarget_)) &&
        SUCCEEDED(device_->CreateRenderTargetView(chromaTex_.Get(), nullptr, &chromaTarget_)) &&
        makeTexture(device_, DXGI_FORMAT_R8_UNORM, width_, height_, true, &staging_[0]) &&
        makeTexture(device_, DXGI_FORMAT_R8G8_UNORM, width_ / 2, height_ / 2, true, &staging_[1]);
    strides_[0] = width_;
    strides_[1] = width_;
    buffers_[0].resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_));
    buffers_[1].resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_ / 2));
  } else if (ok) {
    ok = makeTexture(device_, DXGI_FORMAT_B8G8R8A8_UNORM, width_, height_, true, &staging_[0]);
    strides_[0] = width_ * 4;
    buffers_[0].resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4);
  }
  if (!ok) {
    *error = std::format("texturas de {}x{} para a exportação", width_, height_);
    return false;
  }
  planePtrs_[0] = buffers_[0].data();
  planePtrs_[1] = buffers_[1].empty() ? nullptr : buffers_[1].data();
  return true;
}

void VideoRenderer::fillBlack() {
  if (format_ == PixelInput::Nv12) {
    std::fill(buffers_[0].begin(), buffers_[0].end(), std::uint8_t{16});
    std::fill(buffers_[1].begin(), buffers_[1].end(), std::uint8_t{128});
  } else {
    for (std::size_t i = 0; i < buffers_[0].size(); i += 4) {
      buffers_[0][i] = 0;
      buffers_[0][i + 1] = 0;
      buffers_[0][i + 2] = 0;
      buffers_[0][i + 3] = 255;
    }
  }
}

VideoRenderer::Decoder* VideoRenderer::decoderFor(const video::VideoTimeline::Clip& clip,
                                                  std::string* error) {
  auto it = decoders_.find(clip.id);
  if (it == decoders_.end()) {
    Decoder d;
    d.decoder = std::make_unique<video::VideoDecoder>();
    d.end = clip.start + clip.length;
    video::VideoDecoder::Options o;
    o.device = device_;
    o.lock = lock_;
    o.hardware = hardware_;
    if (!d.decoder->open(clip.path, clip.fileStream, o, error)) {
      *error = std::format("{}: {}", clip.path, *error);
      return nullptr;
    }
    it = decoders_.emplace(clip.id, std::move(d)).first;
  }
  return &it->second;
}

bool VideoRenderer::render(Flicks time, std::string* error) {
  const video::LocatedClip at = video::locateClip(timeline_, time);
  if (at.clip == nullptr) {
    if (!blackShown_) {
      fillBlack();
      blackShown_ = true;
      shownClip_ = 0;
    }
    return true;
  }
  if (at.clip->id != shownClip_) {
    // Clip novo: fecha os decodificadores dos que já acabaram.
    std::erase_if(decoders_, [&](const auto& e) { return e.second.end <= time; });
  }
  Decoder* d = decoderFor(*at.clip, error);
  if (d == nullptr) {
    return false;
  }
  std::int64_t sf = at.sourceFrame;
  if (const std::int64_t end = d->decoder->frameCount(); end > 0) {
    sf = std::min(sf, end - 1);
  }
  if (at.clip->id == shownClip_ && !blackShown_ && d->rendered == sf) {
    return true;  // mesmo quadro da fonte (saída com mais quadros por segundo)
  }
  // Para trás, ou um quadro-chave no caminho de um salto: busca.
  const std::int64_t key = d->decoder->keyframeAtOrBefore(sf);
  if (d->decoded < 0 || d->decoded > sf || (sf > d->decoded + 1 && key > d->decoded)) {
    d->decoder->seek(sf);
    d->decoded = -1;
  }
  while (d->decoded < sf) {
    std::int64_t f = -1;
    if (!d->decoder->decodeNext(&f)) {
      break;  // fim do arquivo: fica o último quadro
    }
    d->decoded = f;
    ++decoded_;
  }
  if (d->decoded < 0) {
    fillBlack();
    blackShown_ = true;
    shownClip_ = 0;
    return true;
  }
  if (!convertDecoded(*d, error)) {
    return false;
  }
  if (d->decoder->hardwareFrames()) {
    hardwareDecoders_ = std::max(hardwareDecoders_, 1);
  }
  d->rendered = sf;
  shownClip_ = at.clip->id;
  blackShown_ = false;
  return true;
}

bool VideoRenderer::convertDecoded(Decoder& d, std::string* error) {
  if (!d.decoder->render(converter_, ctx_.Get(), rgbTarget_.Get(), width_, height_)) {
    *error = "conversão do quadro";
    return false;
  }
  return readBack(error);
}

bool VideoRenderer::readBack(std::string* error) {
  const platform::DeviceLock guard(lock_);
  if (format_ == PixelInput::Nv12) {
    ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx_->OMSetDepthStencilState(nullptr, 0);
    ctx_->RSSetState(raster_.Get());
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(vs_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = rgbView_.Get();
    const struct {
      ID3D11RenderTargetView* target;
      ID3D11PixelShader* shader;
      int w;
      int h;
    } passes[2] = {{lumaTarget_.Get(), lumaPs_.Get(), width_, height_},
                   {chromaTarget_.Get(), chromaPs_.Get(), width_ / 2, height_ / 2}};
    for (const auto& p : passes) {
      ID3D11RenderTargetView* target = p.target;
      ctx_->OMSetRenderTargets(1, &target, nullptr);
      const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(p.w), static_cast<float>(p.h),
                              0.0f, 1.0f};
      ctx_->RSSetViewports(1, &vp);
      ctx_->PSSetShader(p.shader, nullptr, 0);
      ctx_->PSSetShaderResources(0, 1, &srv);
      ctx_->Draw(3, 0);
    }
    ID3D11ShaderResourceView* none = nullptr;
    ctx_->PSSetShaderResources(0, 1, &none);
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    ctx_->CopyResource(staging_[0].Get(), lumaTex_.Get());
    ctx_->CopyResource(staging_[1].Get(), chromaTex_.Get());
  } else {
    ctx_->CopyResource(staging_[0].Get(), rgb_.Get());
  }
  const int planes = format_ == PixelInput::Nv12 ? 2 : 1;
  for (int i = 0; i < planes; ++i) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx_->Map(staging_[i].Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      *error = "leitura do quadro da GPU";
      return false;
    }
    const int rows = i == 0 ? height_ : height_ / 2;
    const auto rowBytes = static_cast<std::size_t>(strides_[i]);
    for (int y = 0; y < rows; ++y) {
      std::memcpy(buffers_[i].data() + static_cast<std::size_t>(y) * rowBytes,
                  static_cast<const std::uint8_t*>(mapped.pData) +
                      static_cast<std::size_t>(y) * mapped.RowPitch,
                  rowBytes);
    }
    ctx_->Unmap(staging_[i].Get(), 0);
  }
  return true;
}

}  // namespace naar::render
