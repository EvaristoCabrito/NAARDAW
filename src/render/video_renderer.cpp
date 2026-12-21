#include "render/video_renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <bit>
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

// Composição em float para BGRA de 8 bits.
constexpr char kCopyShader[] = R"(
Texture2D<float4> rgb : register(t0);
float4 main(float4 pos : SV_Position) : SV_Target {
  return float4(saturate(rgb.Load(int3(pos.xy, 0)).rgb), 1.0);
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

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h * 0xBF58476D1CE4E5B9ull;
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
  processor_.reset();
  readers_.clear();
}

bool VideoRenderer::open(ID3D11Device* device, ID3D11Multithread* lock, bool hardwareDecode,
                         video::VideoTimeline timeline, int width, int height, PixelInput format,
                         video::EffectHost* effects, std::string* error) {
  device_ = device;
  lock_ = lock;
  hardware_ = hardwareDecode;
  timeline_ = std::move(timeline);
  width_ = width;
  height_ = height;
  format_ = format;
  device_->GetImmediateContext(&ctx_);
  processor_ = std::make_unique<video::LayerProcessor>(device_, lock_, hardware_, effects, true);
  const platform::DeviceLock guard(lock_);
  if (!converter_.create(device_) || !compositor_.create(device_)) {
    *error = "conversor ou compositor de vídeo";
    return false;
  }
  ComPtr<ID3DBlob> vs;
  ComPtr<ID3DBlob> luma;
  ComPtr<ID3DBlob> chroma;
  ComPtr<ID3DBlob> copy;
  D3D11_RASTERIZER_DESC rd{};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  bool ok = compile(kVertexShader, sizeof(kVertexShader) - 1, "vs_5_0", &vs) &&
            SUCCEEDED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(),
                                                  nullptr, &vs_)) &&
            SUCCEEDED(device_->CreateRasterizerState(&rd, &raster_));
  if (ok && format_ == PixelInput::Nv12) {
    ok =
        compile(kLumaShader, sizeof(kLumaShader) - 1, "ps_5_0", &luma) &&
        compile(kChromaShader, sizeof(kChromaShader) - 1, "ps_5_0", &chroma) &&
        SUCCEEDED(device_->CreatePixelShader(luma->GetBufferPointer(), luma->GetBufferSize(),
                                             nullptr, &lumaPs_)) &&
        SUCCEEDED(device_->CreatePixelShader(chroma->GetBufferPointer(), chroma->GetBufferSize(),
                                             nullptr, &chromaPs_)) &&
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
    ok = compile(kCopyShader, sizeof(kCopyShader) - 1, "ps_5_0", &copy) &&
         SUCCEEDED(device_->CreatePixelShader(copy->GetBufferPointer(), copy->GetBufferSize(),
                                              nullptr, &copyPs_)) &&
         makeTexture(device_, DXGI_FORMAT_B8G8R8A8_UNORM, width_, height_, false, &rgb_) &&
         SUCCEEDED(device_->CreateRenderTargetView(rgb_.Get(), nullptr, &rgbTarget_)) &&
         makeTexture(device_, DXGI_FORMAT_B8G8R8A8_UNORM, width_, height_, true, &staging_[0]);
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

std::int64_t VideoRenderer::decodedFrames() const {
  return decoded_ + (processor_ != nullptr ? processor_->decodedFrames() : 0);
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

VideoRenderer::Image* VideoRenderer::image(std::uint64_t slot, int width, int height,
                                           DXGI_FORMAT format) {
  auto it = images_.find(slot);
  if (it != images_.end() && it->second.width == width && it->second.height == height) {
    return &it->second;
  }
  Image img;
  img.width = width;
  img.height = height;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &img.texture)) ||
      FAILED(device_->CreateRenderTargetView(img.texture.Get(), nullptr, &img.rtv)) ||
      FAILED(device_->CreateShaderResourceView(img.texture.Get(), nullptr, &img.srv))) {
    return nullptr;
  }
  return &(images_[slot] = std::move(img));
}

bool VideoRenderer::processedSource(const video::ProcessItem& item, Flicks time, std::uint64_t slot,
                                    Source* out, std::string* error) {
  const std::int64_t frame = item.frameAt(time);
  if (!processor_->render(item, frame, 1, &cpu_, error)) {
    return false;
  }
  Image* img = image(slot, cpu_.width, cpu_.height, DXGI_FORMAT_R32G32B32A32_FLOAT);
  if (img == nullptr || !processor_->upload(cpu_, img->texture.Get(), error)) {
    if (error->empty()) {
      *error = "textura da camada com efeitos";
    }
    return false;
  }
  hardwareDecoders_ = std::max(hardwareDecoders_, processor_->hardwareFrames() ? 1 : 0);
  out->srv = img->srv.Get();
  if (item.transition) {
    out->width = item.projectWidth;
    out->height = item.projectHeight;
  } else {
    out->width = item.clip.width > 0 ? item.clip.width : cpu_.width;
    out->height = item.clip.height > 0 ? item.clip.height : cpu_.height;
  }
  return true;
}

bool VideoRenderer::clipSource(const video::VideoTimeline::Clip& clip, Flicks time, Source* out,
                               std::string* error) {
  if (clip.processed()) {
    video::Shot single;
    single.clip = &clip;
    return processedSource(video::processItem(timeline_, single, false), time, clip.id, out, error);
  }
  auto it = readers_.find(clip.id);
  if (it == readers_.end()) {
    auto r = std::make_unique<video::FrameReader>();
    video::VideoDecoder::Options o;
    o.device = device_;
    o.lock = lock_;
    o.hardware = hardware_;
    if (!r->open(clip.path, clip.fileStream, o, error)) {
      *error = std::format("{}: {}", clip.path, *error);
      return false;
    }
    it = readers_.emplace(clip.id, std::move(r)).first;
  }
  video::FrameReader& reader = *it->second;
  const std::int64_t before = reader.decodedCount();
  if (!reader.advanceTo(clip.sourceFrame(time))) {
    return true;  // nada decodificado: a camada fica de fora
  }
  decoded_ += reader.decodedCount() - before;
  const int w = reader.decoder().width();
  const int h = reader.decoder().height();
  Image* img = image(clip.id, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
  if (img == nullptr) {
    *error = std::format("textura de {}x{}", w, h);
    return false;
  }
  if (!reader.decoder().render(converter_, ctx_.Get(), img->rtv.Get(), w, h)) {
    *error = "conversão do quadro";
    return false;
  }
  if (reader.decoder().hardwareFrames()) {
    hardwareDecoders_ = std::max(hardwareDecoders_, 1);
  }
  out->srv = img->srv.Get();
  out->width = clip.width > 0 ? clip.width : w;
  out->height = clip.height > 0 ? clip.height : h;
  return true;
}

bool VideoRenderer::render(Flicks time, std::string* error) {
  // O que este quadro mostra: cada camada, o quadro de cada clip e os pesos.
  // Igual ao anterior (saída com mais quadros por segundo que a fonte): nada
  // a refazer.
  std::uint64_t sig = 0xCBF29CE484222325ull;
  int visible = 0;
  for (const auto& track : timeline_.tracks) {
    const video::Shot shot = video::shotAt(track, time);
    if (!shot) {
      sig = mix(sig, 0);
      continue;
    }
    ++visible;
    for (const video::VideoTimeline::Clip* c : {shot.clip, shot.from}) {
      if (c == nullptr) {
        continue;
      }
      // Um clip processado pode mudar a cada quadro do projeto (curvas).
      const std::int64_t frame = c->processed() || shot.clip->transition == video::Transition::Ofx
                                     ? flicksToFrames(time, timeline_.frameRate)
                                     : c->sourceFrame(time);
      sig = mix(mix(mix(sig, c->id), static_cast<std::uint64_t>(frame)),
                std::bit_cast<std::uint64_t>(c->opacityAt(time)));
    }
    sig = mix(sig, std::bit_cast<std::uint64_t>(shot.progress));
  }
  if (hasLast_ && sig == lastSignature_) {
    return true;
  }
  // Clips que já acabaram: fecha os decodificadores.
  std::erase_if(readers_, [&](const auto& e) {
    for (const auto& track : timeline_.tracks) {
      for (const video::VideoTimeline::Clip& c : track) {
        if (c.id == e.first) {
          return c.end() <= time;
        }
      }
    }
    return true;
  });
  for (const auto& track : timeline_.tracks) {
    for (const video::VideoTimeline::Clip& c : track) {
      if (c.end() <= time && c.processed()) {
        processor_->forget(c.id);
      }
    }
  }
  if (visible == 0) {
    fillBlack();
    lastSignature_ = sig;
    hasLast_ = true;
    return true;
  }
  std::vector<video::Layer> layers;
  for (auto t = timeline_.tracks.rbegin(); t != timeline_.tracks.rend(); ++t) {
    const video::Shot shot = video::shotAt(*t, time);
    if (!shot) {
      continue;
    }
    if (shot.from != nullptr && shot.clip->transition == video::Transition::Ofx) {
      const video::ProcessItem item = video::processItem(timeline_, shot, false);
      Source s;
      if (!processedSource(item, time, item.key, &s, error)) {
        return false;
      }
      layers.push_back(video::composedLayer({s.srv, s.width, s.height}, shot.clip->layout.blend));
      continue;
    }
    Source b;
    Source a;
    if (!clipSource(*shot.clip, time, &b, error) ||
        (shot.from != nullptr && !clipSource(*shot.from, time, &a, error))) {
      return false;
    }
    if (b.srv == nullptr || (shot.from != nullptr && a.srv == nullptr)) {
      continue;  // nada decodificado
    }
    layers.push_back(
        video::shotLayer(shot, time, {b.srv, b.width, b.height}, {a.srv, a.width, a.height}));
  }
  std::shared_ptr<const video::CachedFrame> composite;
  {
    const platform::DeviceLock guard(lock_);
    composite =
        compositor_.compose(ctx_.Get(), width_, height_, timeline_.width, timeline_.height, layers);
  }
  if (composite == nullptr) {
    *error = "composição do quadro";
    return false;
  }
  if (!readBack(composite->srv.Get(), error)) {
    return false;
  }
  lastSignature_ = sig;
  hasLast_ = true;
  return true;
}

bool VideoRenderer::readBack(ID3D11ShaderResourceView* composite, std::string* error) {
  const platform::DeviceLock guard(lock_);
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(nullptr, 0);
  ctx_->RSSetState(raster_.Get());
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(vs_.Get(), nullptr, 0);
  struct Pass {
    ID3D11RenderTargetView* target;
    ID3D11PixelShader* shader;
    int w;
    int h;
  };
  std::vector<Pass> passes;
  if (format_ == PixelInput::Nv12) {
    passes = {{lumaTarget_.Get(), lumaPs_.Get(), width_, height_},
              {chromaTarget_.Get(), chromaPs_.Get(), width_ / 2, height_ / 2}};
  } else {
    passes = {{rgbTarget_.Get(), copyPs_.Get(), width_, height_}};
  }
  for (const Pass& p : passes) {
    ID3D11RenderTargetView* target = p.target;
    ctx_->OMSetRenderTargets(1, &target, nullptr);
    const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(p.w), static_cast<float>(p.h),
                            0.0f, 1.0f};
    ctx_->RSSetViewports(1, &vp);
    ctx_->PSSetShader(p.shader, nullptr, 0);
    ctx_->PSSetShaderResources(0, 1, &composite);
    ctx_->Draw(3, 0);
  }
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(0, 1, &none);
  ctx_->OMSetRenderTargets(0, nullptr, nullptr);
  if (format_ == PixelInput::Nv12) {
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
