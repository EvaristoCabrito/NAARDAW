#pragma once

// Peças comuns aos dois caminhos de áudio (WASAPI e Kernel Streaming): o
// ponteiro COM, os endpoints do Windows e o formato de onda.

#include <windows.h>

#include <mmdeviceapi.h>
#include <mmreg.h>

#include <cstdint>
#include <string>

#include "platform/win/wasapi/sample_convert.h"

namespace naar::platform {

// Ponteiro COM mínimo (sem ATL/WRL).
template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ~ComPtr() { reset(); }
  T* get() const { return p_; }
  T* operator->() const { return p_; }
  T** put() {
    reset();
    return &p_;
  }
  void** putVoid() { return reinterpret_cast<void**>(put()); }
  void reset() {
    if (p_ != nullptr) {
      p_->Release();
      p_ = nullptr;
    }
  }
  explicit operator bool() const { return p_ != nullptr; }

 private:
  T* p_ = nullptr;
};

bool createEnumerator(ComPtr<IMMDeviceEnumerator>& out);
// id vazio = o endpoint de saída padrão do sistema.
HRESULT findEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& id, IMMDevice** out);
// id vazio = o endpoint de captura padrão do sistema.
HRESULT findCaptureEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& id,
                            IMMDevice** out);
std::string friendlyName(IMMDevice* device);
std::wstring endpointId(IMMDevice* device);

// Formato do mixer do Windows para o endpoint (taxa, canais, máscara), sem
// ativar um cliente de áudio. false se o driver não publicou.
struct EndpointFormat {
  std::uint32_t sampleRate = 0;
  std::uint32_t channels = 0;
  DWORD channelMask = 0;
};
bool endpointFormat(IMMDevice* device, EndpointFormat& out);

WAVEFORMATEXTENSIBLE makeFormat(wasapi::SampleFormat f, std::uint32_t rate, std::uint32_t channels,
                                DWORD channelMask);
DWORD defaultChannelMask(std::uint32_t channels);

}  // namespace naar::platform
