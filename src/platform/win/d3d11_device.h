#pragma once

// Dispositivo Direct3D 11 único do programa (seção 7) e a swap chain da
// janela principal.

#include <windows.h>
#include <d3d11.h>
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
  std::string adapterName_;
  bool warp_ = false;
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
