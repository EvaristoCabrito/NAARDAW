#include "platform/win/d3d11_device.h"

#include "core/log.h"
#include "platform/win/paths.h"

namespace naar::platform {
namespace {

constexpr UINT kSwapChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

}  // namespace

bool GraphicsDevice::create() {
  reset();
  const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  // Com suporte a vídeo, o mesmo dispositivo decodifica (D3D11VA, etapa 6).
  HRESULT hr = D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels,
      static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device_, nullptr, &context_);
  videoSupport_ = SUCCEEDED(hr);
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                           static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device_,
                           nullptr, &context_);
  }
  if (FAILED(hr)) {
    log::warn("D3D11 por hardware indisponível (0x{:08X}); usando WARP", static_cast<unsigned>(hr));
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                           static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device_,
                           nullptr, &context_);
    warp_ = SUCCEEDED(hr);
  }
  if (FAILED(hr)) {
    log::error("Falha ao criar o dispositivo D3D11 (0x{:08X})", static_cast<unsigned>(hr));
    return false;
  }

  // Um único dispositivo compartilhado entre interface, decodificação e
  // composição (seção 7).
  if (SUCCEEDED(device_.As(&multithread_))) {
    multithread_->SetMultithreadProtected(TRUE);
  }

  ComPtr<IDXGIDevice> dxgiDevice;
  ComPtr<IDXGIAdapter> adapter;
  if (FAILED(device_.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
      FAILED(adapter->GetParent(IID_PPV_ARGS(&factory_)))) {
    log::error("Falha ao obter o adaptador DXGI");
    return false;
  }
  adapter.As(&adapter_);
  DXGI_ADAPTER_DESC desc{};
  if (SUCCEEDED(adapter->GetDesc(&desc))) {
    adapterName_ = toUtf8(desc.Description);
  }
  log::info("D3D11: {}{}{}", adapterName_, warp_ ? " (WARP)" : "",
            videoSupport_ ? "" : " (sem decodificação de vídeo)");
  return true;
}

std::uint64_t GraphicsDevice::dedicatedVideoMemory() const {
  DXGI_ADAPTER_DESC desc{};
  if (!adapter_ || FAILED(adapter_->GetDesc(&desc))) {
    return 0;
  }
  return desc.DedicatedVideoMemory;
}

void GraphicsDevice::reset() {
  if (context_) {
    context_->ClearState();
    context_->Flush();
  }
  adapter_.Reset();
  factory_.Reset();
  multithread_.Reset();
  context_.Reset();
  device_.Reset();
  adapterName_.clear();
  warp_ = false;
  videoSupport_ = false;
}

GraphicsDevice::VideoMemory GraphicsDevice::queryVideoMemory() const {
  VideoMemory vm;
  if (!adapter_) {
    return vm;
  }
  DXGI_QUERY_VIDEO_MEMORY_INFO info{};
  if (SUCCEEDED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
    vm.usageBytes = info.CurrentUsage;
    vm.budgetBytes = info.Budget;
  }
  return vm;
}

bool SwapChain::create(GraphicsDevice& device, HWND hwnd) {
  reset();
  device_ = &device;
  RECT rc{};
  GetClientRect(hwnd, &rc);
  width_ = static_cast<UINT>(rc.right - rc.left);
  height_ = static_cast<UINT>(rc.bottom - rc.top);

  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = width_;
  desc.Height = height_;
  desc.Format = kBackBufferFormat;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  desc.Scaling = DXGI_SCALING_NONE;
  desc.Flags = kSwapChainFlags;

  ComPtr<IDXGISwapChain1> swapChain1;
  HRESULT hr = device.factory()->CreateSwapChainForHwnd(device.device(), hwnd, &desc, nullptr,
                                                        nullptr, &swapChain1);
  if (FAILED(hr)) {
    // DXGI_SCALING_NONE não é aceito em alguns adaptadores (ex.: WARP antigo).
    desc.Scaling = DXGI_SCALING_STRETCH;
    hr = device.factory()->CreateSwapChainForHwnd(device.device(), hwnd, &desc, nullptr, nullptr,
                                                  &swapChain1);
  }
  if (FAILED(hr) || FAILED(swapChain1.As(&swapChain_))) {
    log::error("Falha ao criar a swap chain (0x{:08X})", static_cast<unsigned>(hr));
    return false;
  }
  device.factory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
  swapChain_->SetMaximumFrameLatency(1);
  frameLatencyWaitable_ = swapChain_->GetFrameLatencyWaitableObject();
  return createRenderTarget();
}

void SwapChain::reset() {
  rtv_.Reset();
  swapChain_.Reset();
  if (frameLatencyWaitable_ != nullptr) {
    CloseHandle(frameLatencyWaitable_);
    frameLatencyWaitable_ = nullptr;
  }
}

bool SwapChain::createRenderTarget() {
  ComPtr<ID3D11Texture2D> backBuffer;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) {
    return false;
  }
  return SUCCEEDED(device_->device()->CreateRenderTargetView(backBuffer.Get(), nullptr, &rtv_));
}

bool SwapChain::resize(UINT width, UINT height) {
  if (!swapChain_ || width == 0 || height == 0 || (width == width_ && height == height_)) {
    return true;
  }
  rtv_.Reset();
  device_->context()->OMSetRenderTargets(0, nullptr, nullptr);
  device_->context()->Flush();
  if (FAILED(swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, kSwapChainFlags))) {
    return false;
  }
  width_ = width;
  height_ = height;
  return createRenderTarget();
}

void SwapChain::waitForNextFrame() const {
  if (frameLatencyWaitable_ != nullptr) {
    WaitForSingleObjectEx(frameLatencyWaitable_, 1000, TRUE);
  }
}

SwapChain::PresentResult SwapChain::present() {
  const HRESULT hr = swapChain_->Present(1, 0);
  if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
    return PresentResult::DeviceLost;
  }
  if (hr == DXGI_STATUS_OCCLUDED) {
    return PresentResult::Occluded;
  }
  return PresentResult::Ok;
}

}  // namespace naar::platform
