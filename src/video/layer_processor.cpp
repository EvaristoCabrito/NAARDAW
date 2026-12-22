#include "video/layer_processor.h"

#include <immintrin.h>
#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <thread>

#include "core/log.h"
#include "platform/win/d3d11_device.h"

namespace naar::video {

namespace {

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h * 0xBF58476D1CE4E5B9ull;
}
std::uint64_t mixD(std::uint64_t h, double v) {
  return mix(h, std::bit_cast<std::uint64_t>(v));
}
std::uint64_t mixS(std::uint64_t h, const std::string& s) {
  h = mix(h, s.size());
  for (const char c : s) {
    h = mix(h, static_cast<std::uint8_t>(c));
  }
  return h;
}
std::uint64_t mixCurve(std::uint64_t h, const std::vector<CurvePoint>& pts) {
  h = mix(h, pts.size());
  for (const CurvePoint& p : pts) {
    h = mixD(mix(mix(h, static_cast<std::uint64_t>(p.time)), static_cast<std::uint64_t>(p.curve)),
             p.value);
  }
  return h;
}
std::uint64_t mixEffect(std::uint64_t h, const EffectRef& e) {
  h = mixS(mix(mix(h, e.slot), static_cast<std::uint64_t>(e.versionMajor)), e.pluginId);
  h = mixS(h, e.path);
  for (const ParamSetting& p : e.params) {
    h = mixS(mixS(h, p.name), p.text);
    for (const double x : p.numbers) {
      h = mixD(h, x);
    }
  }
  for (const ParamCurve& c : e.curves) {
    h = mixCurve(mix(mixS(h, c.name), static_cast<std::uint64_t>(c.component)), c.points);
  }
  h = mix(mix(h, e.general ? 1 : 0), e.isolated ? 1 : 0);
  for (const EffectInput& i : e.inputs) {
    h = mix(mixS(h, i.clip), static_cast<std::uint64_t>(i.track));
  }
  return h;
}

// O que muda a imagem da camada antes de posicionar: a fonte, a origem (as
// curvas contam dela), o gerador e os efeitos.
std::uint64_t imageHash(const VideoTimeline::Clip& c) {
  std::uint64_t h =
      mix(mix(0x243F6A8885A308D3ull, c.source), static_cast<std::uint64_t>(c.origin()));
  h = mixS(mix(h, static_cast<std::uint64_t>(c.fileStream)), c.path);
  h = mix(mix(h, static_cast<std::uint64_t>(c.frameRate.num)),
          static_cast<std::uint64_t>(c.frameRate.den));
  h = mix(mix(h, static_cast<std::uint64_t>(c.width)), static_cast<std::uint64_t>(c.height));
  h = mix(h, c.generator ? 1 : 0);
  if (c.generator) {
    h = mixEffect(h, c.generatorEffect);
  }
  for (const EffectRef& e : c.effects) {
    h = mixEffect(h, e);
  }
  return h;
}

// As trilhas ligadas às entradas extras dos efeitos do clip: tudo que muda a
// imagem delas muda a da camada.
std::uint64_t inputsHash(std::uint64_t h, const VideoTimeline& timeline,
                         const VideoTimeline::Clip& c) {
  if (timeline.inputTracks == nullptr) {
    return h;
  }
  for (const EffectRef& e : c.effects) {
    for (const EffectInput& i : e.inputs) {
      if (i.track < 0 || static_cast<std::size_t>(i.track) >= timeline.inputTracks->size()) {
        continue;
      }
      for (const VideoTimeline::Clip& t :
           (*timeline.inputTracks)[static_cast<std::size_t>(i.track)]) {
        h = mix(mix(mix(imageHash(t), t.id), static_cast<std::uint64_t>(t.start)),
                static_cast<std::uint64_t>(t.length));
      }
    }
  }
  return h;
}

int divided(int size, int div) {
  return std::max(1, (size + div - 1) / div);
}

// Conversão float <-> half das camadas com efeitos (D-100), pelo F16C (todo
// processador x64 desde 2012): 8 valores por instrução. Sem ele, a camada usa
// float de 32 bits na leitura e BGRA no cache (readFormat, cacheFormat).
#if defined(__clang__)
#define NAAR_F16C __attribute__((target("avx,f16c")))
#else
#define NAAR_F16C
#endif

NAAR_F16C void halfToFloat(const std::uint16_t* src, float* dst, std::size_t n) {
  std::size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    _mm256_storeu_ps(dst + i,
                     _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i))));
  }
  if (i < n) {  // o resto, por um bloco de 8 com zeros
    std::uint16_t in[8] = {};
    float out[8] = {};
    std::memcpy(in, src + i, (n - i) * sizeof(std::uint16_t));
    _mm256_storeu_ps(out, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in))));
    std::memcpy(dst + i, out, (n - i) * sizeof(float));
  }
}

NAAR_F16C void floatToHalf(const float* src, std::uint16_t* dst, std::size_t n) {
  std::size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i),
                     _mm256_cvtps_ph(_mm256_loadu_ps(src + i), _MM_FROUND_TO_NEAREST_INT));
  }
  if (i < n) {
    float in[8] = {};
    std::uint16_t out[8] = {};
    std::memcpy(in, src + i, (n - i) * sizeof(float));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out),
                     _mm256_cvtps_ph(_mm256_loadu_ps(in), _MM_FROUND_TO_NEAREST_INT));
    std::memcpy(dst + i, out, (n - i) * sizeof(std::uint16_t));
  }
}

DXGI_FORMAT readFormat() {
  return LayerProcessor::halfFloat() ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                     : DXGI_FORMAT_R32G32B32A32_FLOAT;
}

// Mapeia sem esperar a GPU com a trava na mão: a interface também desenha.
// A trava fica só no Map; a textura de cópia é só desta pista, então ler e
// escrever nela até o Unmap não precisa da trava (D-100).
bool mapStaging(ID3D11Multithread* lock, ID3D11DeviceContext* ctx, ID3D11Texture2D* texture,
                D3D11_MAP type, D3D11_MAPPED_SUBRESOURCE* m) {
  for (;;) {
    HRESULT hr = S_OK;
    {
      const platform::DeviceLock guard(lock);
      hr = ctx->Map(texture, 0, type, D3D11_MAP_FLAG_DO_NOT_WAIT, m);
    }
    if (hr != DXGI_ERROR_WAS_STILL_DRAWING) {
      return SUCCEEDED(hr);
    }
    std::this_thread::yield();
  }
}

}  // namespace

bool LayerProcessor::halfFloat() {
  static const bool has = [] {
    int r[4] = {};
    __cpuid(r, 1);
    const bool osxsave = (r[2] & (1 << 27)) != 0;
    const bool avx = (r[2] & (1 << 28)) != 0;
    const bool f16c = (r[2] & (1 << 29)) != 0;
    return osxsave && avx && f16c && (_xgetbv(0) & 6) == 6;  // o Windows salva os YMM
  }();
  return has;
}

DXGI_FORMAT LayerProcessor::cacheFormat() {
  return halfFloat() ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
}

// --- FrameReader ------------------------------------------------------------------

bool FrameReader::open(const std::string& path, int fileStream,
                       const VideoDecoder::Options& options, std::string* error) {
  decoded_ = -1;
  return decoder_.open(path, fileStream, options, error);
}

bool FrameReader::advanceTo(std::int64_t frame) {
  frame = std::max<std::int64_t>(frame, 0);
  if (const std::int64_t n = decoder_.frameCount(); n > 0) {
    frame = std::min(frame, n - 1);
  }
  if (decoded_ == frame) {
    return true;
  }
  // Para trás, ou um quadro-chave no caminho de um salto: busca.
  const std::int64_t key = decoder_.keyframeAtOrBefore(frame);
  if (decoded_ < 0 || decoded_ > frame || (frame > decoded_ + 1 && key > decoded_)) {
    decoder_.seek(frame);
    decoded_ = -1;
  }
  while (decoded_ < frame) {
    std::int64_t f = -1;
    if (!decoder_.decodeNext(&f)) {
      break;  // fim do arquivo: fica o último quadro
    }
    decoded_ = f;
    ++count_;
  }
  return decoded_ >= 0;
}

// --- ProcessItem --------------------------------------------------------------------

std::int64_t ProcessItem::frameAt(Flicks time) const {
  return transition ? flicksToFrames(time, projectRate) : clip.sourceFrame(time);
}

Flicks ProcessItem::timeOf(std::int64_t frame) const {
  if (transition) {
    return framesToFlicks(frame, projectRate, Rounding::Up);
  }
  return clip.origin() + framesToFlicks(frame, clip.frameRate, Rounding::Up);
}

std::uint64_t clipHash(const VideoTimeline::Clip& c) {
  std::uint64_t h = mix(imageHash(c), c.id);
  h = mix(mix(mix(h, static_cast<std::uint64_t>(c.start)), static_cast<std::uint64_t>(c.length)),
          static_cast<std::uint64_t>(c.sourceOffset));
  const Layout& l = c.layout;
  for (const double x : {l.opacity, l.x, l.y, l.scale, l.rotation, l.cropLeft, l.cropTop,
                         l.cropRight, l.cropBottom}) {
    h = mixD(h, x);
  }
  h = mix(h, static_cast<std::uint64_t>(l.blend));
  h = mixCurve(h, c.opacityCurve);
  h = mix(mix(h, static_cast<std::uint64_t>(c.fadeIn)), static_cast<std::uint64_t>(c.fadeOut));
  h = mix(mix(h, static_cast<std::uint64_t>(c.fadeInCurve)),
          static_cast<std::uint64_t>(c.fadeOutCurve));
  h = mix(h, static_cast<std::uint64_t>(c.transition));
  if (c.transition == Transition::Ofx) {
    h = mixEffect(h, c.transitionEffect);
  }
  return h;
}

bool needsProcessing(const Shot& shot) {
  if (!shot) {
    return false;
  }
  if (shot.from != nullptr && shot.clip->transition == Transition::Ofx) {
    return true;
  }
  return shot.clip->processed() || (shot.from != nullptr && shot.from->processed());
}

ProcessItem processItem(const VideoTimeline& timeline, const Shot& shot, bool fromSide) {
  ProcessItem item;
  item.projectWidth = timeline.width;
  item.projectHeight = timeline.height;
  item.projectRate = timeline.frameRate;
  item.inputTracks = timeline.inputTracks;
  if (shot.from != nullptr && shot.clip->transition == Transition::Ofx) {
    item.transition = true;
    item.clip = *shot.clip;
    item.from = *shot.from;
    item.key = mix(mix(mix(0x13198A2E03707344ull, clipHash(item.clip)), clipHash(item.from)),
                   static_cast<std::uint64_t>(timeline.width) << 32 |
                       static_cast<std::uint64_t>(timeline.height));
    item.key = inputsHash(inputsHash(item.key, timeline, item.clip), timeline, item.from);
    return item;
  }
  item.clip = fromSide && shot.from != nullptr ? *shot.from : *shot.clip;
  item.key = inputsHash(mix(0xA4093822299F31D0ull, imageHash(item.clip)), timeline, item.clip);
  return item;
}

// --- LayerProcessor -----------------------------------------------------------------

LayerProcessor::LayerProcessor(ID3D11Device* device, ID3D11Multithread* lock, bool hardware,
                               EffectHost* host, bool strict)
    : device_(device), lock_(lock), hardware_(hardware), host_(host), strict_(strict) {
  device_->GetImmediateContext(&ctx_);
  const platform::DeviceLock guard(lock_);
  converter_.create(device_);
  compositor_.setFormat(DXGI_FORMAT_R32G32B32A32_FLOAT);
  compositor_.create(device_);
}

LayerProcessor::~LayerProcessor() {
  chains_.clear();  // as instâncias OFX antes dos decodificadores
  readers_.clear();
}

void LayerProcessor::forget(std::uint64_t clipId) {
  // Antes de destruir, os efeitos largam os caches (PurgeCaches).
  for (auto& [key, c] : chains_) {
    if (key.first == clipId && c != nullptr) {
      c->purge();
    }
  }
  std::erase_if(chains_, [&](const auto& c) { return c.first.first == clipId; });
  if (const auto it = readers_.find(clipId); it != readers_.end()) {
    forgotten_ += it->second->decodedCount();
    readers_.erase(it);
  }
}

std::int64_t LayerProcessor::decodedFrames() const {
  std::int64_t n = forgotten_;
  for (const auto& [id, r] : readers_) {
    n += r->decodedCount();
  }
  return n;
}

LayerProcessor::Surface* LayerProcessor::surface(int width, int height, DXGI_FORMAT format,
                                                 bool staging, int slot) {
  const auto key = std::make_tuple(width, height, static_cast<int>(format), staging, slot);
  if (const auto it = surfaces_.find(key); it != surfaces_.end()) {
    return &it->second;
  }
  Surface s;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  if (staging) {
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
  } else {
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  }
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &s.texture)) ||
      (!staging && (FAILED(device_->CreateRenderTargetView(s.texture.Get(), nullptr, &s.rtv)) ||
                    FAILED(device_->CreateShaderResourceView(s.texture.Get(), nullptr, &s.srv))))) {
    return nullptr;
  }
  return &surfaces_.emplace(key, std::move(s)).first->second;
}

bool LayerProcessor::readBack(ID3D11Texture2D* src, int width, int height, CpuImage* out,
                              std::string* error) {
  return copyBack(src, width, height, 0, error) && fetchBack(width, height, 0, out, error);
}

bool LayerProcessor::copyBack(ID3D11Texture2D* src, int width, int height, int slot,
                              std::string* error) {
  Surface* st = surface(width, height, readFormat(), true, slot);
  if (st == nullptr) {
    *error = std::format("textura de leitura de {}x{}", width, height);
    return false;
  }
  // Flush: sem ele a cópia espera na fila até alguém mais (a tela) mandar
  // os comandos para a GPU (D-100).
  const platform::DeviceLock guard(lock_);
  ctx_->CopyResource(st->texture.Get(), src);
  ctx_->Flush();
  return true;
}

bool LayerProcessor::fetchBack(int width, int height, int slot, CpuImage* out, std::string* error) {
  Surface* st = surface(width, height, readFormat(), true, slot);
  if (st == nullptr) {
    *error = std::format("textura de leitura de {}x{}", width, height);
    return false;
  }
  out->reshape(width, height);
  D3D11_MAPPED_SUBRESOURCE m{};
  if (!mapStaging(lock_, ctx_.Get(), st->texture.Get(), D3D11_MAP_READ, &m)) {
    *error = "leitura da imagem da GPU";
    return false;
  }
  // A textura tem a linha 0 em cima; a imagem, embaixo.
  const bool half = halfFloat();
  for (int y = 0; y < height; ++y) {
    const auto* row =
        static_cast<const std::uint8_t*>(m.pData) + static_cast<std::size_t>(y) * m.RowPitch;
    if (half) {
      halfToFloat(reinterpret_cast<const std::uint16_t*>(row), out->row(height - 1 - y),
                  out->rowFloats());
    } else {
      std::memcpy(out->row(height - 1 - y), row, out->rowFloats() * sizeof(float));
    }
  }
  const platform::DeviceLock guard(lock_);
  ctx_->Unmap(st->texture.Get(), 0);
  return true;
}

bool LayerProcessor::upload(const CpuImage& image, ID3D11Texture2D* dst, std::string* error) {
  D3D11_TEXTURE2D_DESC desc{};
  dst->GetDesc(&desc);
  const int w = image.width;
  const int h = image.height;
  if (static_cast<int>(desc.Width) != w || static_cast<int>(desc.Height) != h ||
      (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
       (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || !halfFloat()) &&
       desc.Format != DXGI_FORMAT_R32G32B32A32_FLOAT)) {
    *error = "textura de destino incompatível";
    return false;
  }
  // Três texturas de envio em rodízio: a GPU ainda pode estar copiando as dos
  // quadros anteriores.
  uploadSlot_ = uploadSlot_ % 3 + 1;
  Surface* st = surface(w, h, desc.Format, true, uploadSlot_);
  if (st == nullptr) {
    *error = std::format("textura de envio de {}x{}", w, h);
    return false;
  }
  const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
  D3D11_MAPPED_SUBRESOURCE m{};
  if (!mapStaging(lock_, ctx_.Get(), st->texture.Get(), D3D11_MAP_WRITE, &m)) {
    *error = "envio da imagem para a GPU";
    return false;
  }
  for (int y = 0; y < h; ++y) {
    const float* src = image.row(h - 1 - y);
    auto* row = static_cast<std::uint8_t*>(m.pData) + static_cast<std::size_t>(y) * m.RowPitch;
    if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      floatToHalf(src, reinterpret_cast<std::uint16_t*>(row), image.rowFloats());
      continue;
    }
    if (!bgra) {
      std::memcpy(row, src, image.rowFloats() * sizeof(float));
      continue;
    }
    for (std::size_t x = 0; x < static_cast<std::size_t>(w); ++x) {
      const float* p = src + x * 4;
      const auto byte = [](float v) {
        return static_cast<std::uint8_t>(std::lrintf(std::clamp(v, 0.0f, 1.0f) * 255.0f));
      };
      row[x * 4 + 0] = byte(p[2]);
      row[x * 4 + 1] = byte(p[1]);
      row[x * 4 + 2] = byte(p[0]);
      row[x * 4 + 3] = byte(p[3]);
    }
  }
  const platform::DeviceLock guard(lock_);
  ctx_->Unmap(st->texture.Get(), 0);
  ctx_->CopyResource(dst, st->texture.Get());
  ctx_->Flush();
  return true;
}

EffectChain* LayerProcessor::chain(const VideoTimeline::Clip& clip, EffectHost::Context context,
                                   const ProcessItem* item, std::string* error) {
  const auto key = std::make_pair(clip.id, static_cast<int>(context));
  if (const auto it = chains_.find(key); it != chains_.end()) {
    if (it->second == nullptr) {
      *error = "efeito indisponível";
    }
    return it->second.get();
  }
  EffectHost::Setup setup;
  setup.context = context;
  if (context == EffectHost::Context::Filter) {
    setup.effects = clip.effects;
  } else {
    const EffectRef* single =
        context == EffectHost::Context::Generator ? &clip.generatorEffect : &clip.transitionEffect;
    setup.effects = std::span<const EffectRef>(single, 1);
  }
  setup.projectWidth = item != nullptr ? item->projectWidth : clip.width;
  setup.projectHeight = item != nullptr ? item->projectHeight : clip.height;
  setup.frameRate = clip.frameRate;
  setup.firstFrame = flicksToFrames(clip.sourceOffset, clip.frameRate);
  setup.frames =
      std::max<std::int64_t>(flicksToFrames(clip.length, clip.frameRate, Rounding::Up), 1);
  setup.sourceWidth = clip.width;
  setup.sourceHeight = clip.height;
  std::unique_ptr<EffectChain> c;
  if (host_ == nullptr) {
    *error = "sem host OFX";
  } else {
    c = host_->create(setup, error);
  }
  if (c == nullptr) {
    log::warn("Efeitos do clip {}: {}", clip.id, *error);
  }
  return chains_.emplace(key, std::move(c)).first->second.get();
}

FrameReader* LayerProcessor::reader(const VideoTimeline::Clip& clip, std::string* error) {
  auto it = readers_.find(clip.id);
  if (it == readers_.end()) {
    auto r = std::make_unique<FrameReader>();
    VideoDecoder::Options o;
    o.device = device_;
    o.lock = lock_;
    o.hardware = hardware_;
    if (!r->open(clip.path, clip.fileStream, o, error)) {
      *error = std::format("{}: {}", clip.path, *error);
      return nullptr;
    }
    it = readers_.emplace(clip.id, std::move(r)).first;
  }
  return it->second.get();
}

void LayerProcessor::prefetch(const ProcessItem& item, std::int64_t frame, int div) {
  const VideoTimeline::Clip& clip = item.clip;
  if (item.transition || clip.generator) {
    return;
  }
  const std::int64_t source = clip.sourceFrame(item.timeOf(frame));
  if (staged_.clip == clip.id && staged_.frame == source && staged_.div == div) {
    return;
  }
  staged_ = {};
  std::string error;
  FrameReader* r = reader(clip, &error);
  if (r == nullptr || !r->advanceTo(source)) {
    return;
  }
  const int w = divided(r->decoder().width(), div);
  const int h = divided(r->decoder().height(), div);
  stageSlot_ = stageSlot_ == 4 ? 5 : 4;
  Surface* rt = surface(w, h, readFormat(), false, 0);
  if (rt == nullptr || !r->decoder().render(converter_, ctx_.Get(), rt->rtv.Get(), w, h) ||
      !copyBack(rt->texture.Get(), w, h, stageSlot_, &error)) {
    return;
  }
  staged_ = {clip.id, source, div, w, h, stageSlot_};
}

bool LayerProcessor::sourceImage(const VideoTimeline::Clip& clip, Flicks time, int div,
                                 CpuImage* out, EffectChain::Frame* f, std::string* error) {
  f->time = static_cast<double>(clip.sourceFrame(time));
  f->curveTime = time - clip.origin();
  if (clip.generator) {
    const int w = divided(clip.width, div);
    const int h = divided(clip.height, div);
    out->resize(w, h);
    f->renderScale = 1.0 / div;
    EffectChain* gen = chain(clip, EffectHost::Context::Generator, nullptr, error);
    if (gen == nullptr) {
      return !strict_;
    }
    return gen->render(*f, nullptr, nullptr, out, error);
  }
  FrameReader* r = reader(clip, error);
  if (r == nullptr) {
    return false;
  }
  const int w = divided(r->decoder().width(), div);
  const int h = divided(r->decoder().height(), div);
  const std::int64_t source = clip.sourceFrame(time);
  f->renderScale = static_cast<double>(w) / std::max(clip.width > 0 ? clip.width : w, 1);
  if (staged_.clip == clip.id && staged_.frame == source && staged_.div == div) {
    // Já decodificado e copiado pelo prefetch: só falta ler.
    const Staged s = staged_;
    staged_ = {};
    if (!fetchBack(s.width, s.height, s.slot, out, error)) {
      return false;
    }
    hardwareFrames_ = hardwareFrames_ || r->decoder().hardwareFrames();
    return true;
  }
  if (staged_.clip == clip.id) {
    staged_ = {};  // outro quadro deste clip: o leitor vai sair do lugar
  }
  if (!r->advanceTo(source)) {
    out->resize(w, h);  // nada decodificado: transparente
    return true;
  }
  Surface* rt = surface(w, h, readFormat(), false, 0);
  if (rt == nullptr || !r->decoder().render(converter_, ctx_.Get(), rt->rtv.Get(), w, h) ||
      !readBack(rt->texture.Get(), w, h, out, error)) {
    if (error->empty()) {
      *error = "conversão do quadro";
    }
    return false;
  }
  hardwareFrames_ = hardwareFrames_ || r->decoder().hardwareFrames();
  return true;
}

bool LayerProcessor::inputImages(const VideoTimeline::Clip& clip, Flicks time, int div,
                                 std::vector<EffectInputImage>* inputs, std::string* error) {
  inputs->clear();
  std::size_t count = 0;
  for (const EffectRef& e : clip.effects) {
    count += e.inputs.size();
  }
  if (count == 0 || inputTracks_ == nullptr) {
    return true;
  }
  inputImages_.resize(count);  // antes dos ponteiros: o vetor não muda mais
  std::size_t next = 0;
  for (const EffectRef& e : clip.effects) {
    for (const EffectInput& i : e.inputs) {
      if (i.track < 0 || static_cast<std::size_t>(i.track) >= inputTracks_->size()) {
        continue;  // não ligada
      }
      const Shot shot = shotAt((*inputTracks_)[static_cast<std::size_t>(i.track)], time);
      if (!shot) {
        continue;  // a trilha não mostra nada agora: o plugin recebe a entrada vazia
      }
      // A imagem do clip da trilha, sem posicionar, com os filtros dele (que
      // não têm entradas extras).
      CpuImage& img = inputImages_[next++];
      EffectChain::Frame f;
      if (!sourceImage(*shot.clip, time, div, &inputBase_, &f, error) ||
          !filterImage(*shot.clip, f, time, div, &inputBase_, &img, error)) {
        return false;
      }
      inputs->push_back({e.slot, i.clip, &img});
    }
  }
  return true;
}

bool LayerProcessor::filterImage(const VideoTimeline::Clip& clip, const EffectChain::Frame& f,
                                 Flicks time, int div, CpuImage* base, CpuImage* out,
                                 std::string* error) {
  if (clip.effects.empty()) {
    std::swap(*out, *base);
    return true;
  }
  EffectChain* filters = chain(clip, EffectHost::Context::Filter, nullptr, error);
  if (filters == nullptr) {
    if (strict_) {
      return false;
    }
    std::swap(*out, *base);
    return true;
  }
  std::vector<EffectInputImage> inputs;
  if (!inputImages(clip, time, div, &inputs, error)) {
    return false;
  }
  EffectChain::Frame frame = f;
  frame.inputs = inputs;
  out->reshape(base->width, base->height);  // o host limpa a saída
  return filters->render(frame, base, nullptr, out, error);
}

bool LayerProcessor::clipImage(const VideoTimeline::Clip& clip, Flicks time, int div, CpuImage* out,
                               std::string* error) {
  CpuImage& base = scratch_[0];
  EffectChain::Frame f;
  return sourceImage(clip, time, div, &base, &f, error) &&
         filterImage(clip, f, time, div, &base, out, error);
}

bool LayerProcessor::placedImage(const ProcessItem& item, const VideoTimeline::Clip& clip,
                                 Flicks time, int div, CpuImage* out, std::string* error) {
  CpuImage img;
  if (!clipImage(clip, time, div, &img, error)) {
    return false;
  }
  Surface* src = surface(img.width, img.height, DXGI_FORMAT_R32G32B32A32_FLOAT, false, 1);
  if (src == nullptr || !upload(img, src->texture.Get(), error)) {
    return false;
  }
  const int w = divided(item.projectWidth, div);
  const int h = divided(item.projectHeight, div);
  Layer layer;
  layer.images[0] =
      placed(src->srv.Get(), clip.width > 0 ? clip.width : img.width,
             clip.height > 0 ? clip.height : img.height, clip.layout, clip.opacityAt(time));
  std::shared_ptr<const CachedFrame> result;
  {
    const platform::DeviceLock guard(lock_);
    result = compositor_.compose(ctx_.Get(), w, h, item.projectWidth, item.projectHeight,
                                 std::span<const Layer>(&layer, 1), true);
  }
  if (result == nullptr) {
    *error = "composição da transição";
    return false;
  }
  if (!readBack(result->texture.Get(), w, h, out, error)) {
    return false;
  }
  // O compositor devolve cor pré-multiplicada; o OFX recebe sem.
  for (std::size_t i = 0; i < out->pixels.size(); i += 4) {
    const float a = out->pixels[i + 3];
    if (a > 0.0f) {
      out->pixels[i] /= a;
      out->pixels[i + 1] /= a;
      out->pixels[i + 2] /= a;
    }
  }
  return true;
}

bool LayerProcessor::render(const ProcessItem& item, std::int64_t frame, int div, CpuImage* out,
                            std::string* error, std::int64_t next) {
  div = std::max(div, 1);
  const Flicks time = item.timeOf(frame);
  inputTracks_ = item.inputTracks.get();
  if (!item.transition) {
    CpuImage& base = scratch_[0];
    EffectChain::Frame f;
    if (!sourceImage(item.clip, time, div, &base, &f, error)) {
      return false;
    }
    if (next >= 0) {
      prefetch(item, next, div);  // a GPU trabalha no próximo durante os efeitos
    }
    return filterImage(item.clip, f, time, div, &base, out, error);
  }
  CpuImage& a = scratch_[1];
  CpuImage& b = scratch_[2];
  if (!placedImage(item, item.from, time, div, &a, error) ||
      !placedImage(item, item.clip, time, div, &b, error)) {
    return false;
  }
  const Flicks s = item.clip.start;
  const Flicks e = std::min(item.from.end(), item.clip.end());
  const double p =
      e > s ? std::clamp(static_cast<double>(time - s) / static_cast<double>(e - s), 0.0, 1.0)
            : 1.0;
  out->reshape(a.width, a.height);  // o host (ou a dissolução abaixo) escreve tudo
  EffectChain* t = chain(item.clip, EffectHost::Context::Transition, &item, error);
  if (t == nullptr) {
    if (strict_) {
      return false;
    }
    // Sem o plugin: dissolve, para a imagem não sumir.
    for (std::size_t i = 0; i < out->pixels.size(); ++i) {
      out->pixels[i] = static_cast<float>(a.pixels[i] * (1.0 - p) + b.pixels[i] * p);
    }
    return true;
  }
  EffectChain::Frame f;
  f.time = static_cast<double>(item.clip.sourceFrame(time));
  f.curveTime = time - item.clip.origin();
  f.renderScale = 1.0 / div;
  f.progress = p;
  return t->render(f, &a, &b, out, error);
}

}  // namespace naar::video
