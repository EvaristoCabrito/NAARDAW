#include "video/frame_cache.h"

#include <algorithm>

namespace naar::video {

int qualityDivisor(Quality q) noexcept {
  switch (q) {
    case Quality::Full:
      return 1;
    case Quality::Half:
      return 2;
    case Quality::Quarter:
      return 4;
  }
  return 1;
}

std::shared_ptr<const CachedFrame> FrameCache::find(const FrameKey& key) {
  const std::lock_guard lock(mutex_);
  const auto it = index_.find(key);
  if (it == index_.end()) {
    return nullptr;
  }
  lru_.splice(lru_.begin(), lru_, it->second);
  return *it->second;
}

bool FrameCache::contains(const FrameKey& key) const {
  const std::lock_guard lock(mutex_);
  return index_.contains(key);
}

std::shared_ptr<CachedFrame> FrameCache::acquire(ID3D11Device* device, const FrameKey& key,
                                                 int width, int height) {
  {
    const std::lock_guard lock(mutex_);
    // Estoque: uma textura do mesmo tamanho que ninguém mais segura.
    for (auto it = spare_.begin(); it != spare_.end(); ++it) {
      if ((*it)->width == width && (*it)->height == height && it->use_count() == 1) {
        std::shared_ptr<CachedFrame> f = std::move(*it);
        spare_.erase(it);
        f->key = key;
        return f;
      }
    }
    // As que ninguém usa e não servem saem de vez.
    std::erase_if(spare_, [](const std::shared_ptr<CachedFrame>& f) { return f.use_count() == 1; });
  }
  auto f = std::make_shared<CachedFrame>();
  f->key = key;
  f->width = width;
  f->height = height;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = static_cast<UINT>(width);
  td.Height = static_cast<UINT>(height);
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  if (FAILED(device->CreateTexture2D(&td, nullptr, &f->texture)) ||
      FAILED(device->CreateShaderResourceView(f->texture.Get(), nullptr, &f->srv)) ||
      FAILED(device->CreateRenderTargetView(f->texture.Get(), nullptr, &f->rtv))) {
    return nullptr;
  }
  return f;
}

void FrameCache::insert(std::shared_ptr<CachedFrame> frame) {
  const std::lock_guard lock(mutex_);
  if (const auto it = index_.find(frame->key); it != index_.end()) {
    bytes_ -= (*it->second)->bytes();
    spare_.push_back(std::move(*it->second));
    lru_.erase(it->second);
    index_.erase(it);
  }
  bytes_ += frame->bytes();
  const FrameKey key = frame->key;
  lru_.push_front(std::move(frame));
  index_[key] = lru_.begin();
  evictLocked();
}

void FrameCache::evictLocked() {
  while (bytes_ > budget_ && lru_.size() > 1) {
    std::shared_ptr<CachedFrame>& old = lru_.back();
    bytes_ -= old->bytes();
    index_.erase(old->key);
    spare_.push_back(std::move(old));
    lru_.pop_back();
  }
  // O estoque não passa de alguns quadros.
  constexpr std::size_t kMaxSpare = 8;
  while (spare_.size() > kMaxSpare) {
    spare_.erase(spare_.begin());
  }
}

void FrameCache::clear() {
  const std::lock_guard lock(mutex_);
  lru_.clear();
  index_.clear();
  spare_.clear();
  bytes_ = 0;
}

std::uint64_t FrameCache::bytes() const {
  const std::lock_guard lock(mutex_);
  return bytes_;
}

std::size_t FrameCache::frames() const {
  const std::lock_guard lock(mutex_);
  return lru_.size();
}

}  // namespace naar::video
