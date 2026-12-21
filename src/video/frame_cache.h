#pragma once

// Cache de quadros decodificados na VRAM (etapa 6, seção 7): LRU com chave
// fonte + índice do quadro + qualidade, limitado a 25% da VRAM (no máximo
// 2 GB). Cada quadro é uma textura já convertida no tamanho da qualidade:
// BGRA para os quadros decodificados, RGBA de 16 bits float para as camadas
// com efeitos (etapa 8). Texturas que saem do cache e ninguém mais usa
// voltam para um estoque e servem a quadros novos do mesmo tamanho e
// formato, sem alocar.
//
// Thread-safe (as threads de decodificação inserem, a interface procura).

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace naar::video {

using Microsoft::WRL::ComPtr;

enum class Quality : std::uint8_t { Full, Half, Quarter };
int qualityDivisor(Quality q) noexcept;

struct FrameKey {
  std::uint64_t source = 0;  // mídia + fluxo
  std::int64_t frame = 0;
  Quality quality = Quality::Full;
  friend bool operator==(const FrameKey&, const FrameKey&) = default;
};

struct CachedFrame {
  FrameKey key;
  int width = 0;
  int height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11RenderTargetView> rtv;
  std::uint64_t bytes() const noexcept {
    const std::uint64_t pixel = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
    return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * pixel;
  }
};

class FrameCache {
 public:
  explicit FrameCache(std::uint64_t budgetBytes) : budget_(budgetBytes) {}

  // O quadro, se está no cache (fica como o mais recente).
  std::shared_ptr<const CachedFrame> find(const FrameKey& key);
  bool contains(const FrameKey& key) const;

  // Textura para um quadro novo (do estoque ou criada). nullptr se a criação
  // falhou. O quadro só aparece no cache depois de insert().
  // format: B8G8R8A8_UNORM ou R16G16B16A16_FLOAT.
  std::shared_ptr<CachedFrame> acquire(ID3D11Device* device, const FrameKey& key, int width,
                                       int height, DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM);
  void insert(std::shared_ptr<CachedFrame> frame);

  void clear();
  std::uint64_t bytes() const;
  std::uint64_t budget() const { return budget_; }
  std::size_t frames() const;

 private:
  struct KeyHash {
    std::size_t operator()(const FrameKey& k) const noexcept {
      std::uint64_t h = k.source * 0x9E3779B97F4A7C15ull;
      h ^= static_cast<std::uint64_t>(k.frame) + 0x632BE59BD9B4E019ull + (h << 6) + (h >> 2);
      h ^= static_cast<std::uint64_t>(k.quality) << 61;
      return static_cast<std::size_t>(h);
    }
  };
  using Lru = std::list<std::shared_ptr<CachedFrame>>;
  void evictLocked();

  std::uint64_t budget_;
  mutable std::mutex mutex_;
  Lru lru_;  // mais recente na frente
  std::unordered_map<FrameKey, Lru::iterator, KeyHash> index_;
  std::vector<std::shared_ptr<CachedFrame>> spare_;  // fora do cache, reaproveitáveis
  std::uint64_t bytes_ = 0;
};

}  // namespace naar::video
