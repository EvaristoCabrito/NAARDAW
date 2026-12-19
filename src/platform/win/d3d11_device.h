#pragma once

// Dispositivo Direct3D 11 único do programa (seção 7) e a swap chain da
// janela principal.

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace naar::platform {

using Microsoft::WRL::ComPtr;

class GraphicsDevice {
 public:
  // Cria o dispositivo no adaptador padrão; sem GPU com D3D11, usa WARP.
  bool create();
  void reset();

  ID3D11Device* device() const { return device_.Get(); }
  ID3D11DeviceContext* context() const { return context_.Get(); }
  IDXGIFactory2* factory() const { return factory_.Get(); }
  const std::string& adapterName() const { return adapterName_; }
  bool isWarp() const { return warp_; }
  // Criado com D3D11_CREATE_DEVICE_VIDEO_SUPPORT (pode decodificar vídeo).
  bool videoSupport() const { return videoSupport_; }
  // Seção crítica do dispositivo (ID3D11Multithread::Enter/Leave): quem usa o
  // contexto imediato por uma sequência de chamadas que depende de estado
  // (desenhar a interface, converter um quadro) segura a trava durante toda
  // a sequência. É recursiva.
  ID3D11Multithread* multithread() const { return multithread_.Get(); }
  std::uint64_t dedicatedVideoMemory() const;

  struct VideoMemory {
    std::uint64_t usageBytes = 0;
    std::uint64_t budgetBytes = 0;
  };
  VideoMemory queryVideoMemory() const;

 private:
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<IDXGIFactory2> factory_;
  ComPtr<IDXGIAdapter3> adapter_;
  ComPtr<ID3D11Multithread> multithread_;
  std::string adapterName_;
  bool warp_ = false;
  bool videoSupport_ = false;
};

// Segura a trava do dispositivo no escopo (sem dispositivo, não faz nada).
class DeviceLock {
 public:
  explicit DeviceLock(ID3D11Multithread* mt) : mt_(mt) {
    if (mt_ != nullptr) {
      mt_->Enter();
    }
  }
  ~DeviceLock() {
    if (mt_ != nullptr) {
      mt_->Leave();
    }
  }
  DeviceLock(const DeviceLock&) = delete;
  DeviceLock& operator=(const DeviceLock&) = delete;

 private:
  ID3D11Multithread* mt_;
};

class SwapChain {
 public:
  bool create(GraphicsDevice& device, HWND hwnd);
  void reset();
  bool resize(UINT width, UINT height);

  // Espera o objeto de latência de quadro (seção 9) antes de desenhar.
  void waitForNextFrame() const;

  enum class PresentResult { Ok, Occluded, DeviceLost };
  PresentResult present();

  ID3D11RenderTargetView* renderTarget() const { return rtv_.Get(); }
  UINT width() const { return width_; }
  UINT height() const { return height_; }

 private:
  bool createRenderTarget();

  GraphicsDevice* device_ = nullptr;
  ComPtr<IDXGISwapChain2> swapChain_;
  ComPtr<ID3D11RenderTargetView> rtv_;
  HANDLE frameLatencyWaitable_ = nullptr;
  UINT width_ = 0;
  UINT height_ = 0;
};

}  // namespace naar::platform
