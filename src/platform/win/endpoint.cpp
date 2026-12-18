#include <windows.h>
#include <initguid.h>  // define as PKEYs abaixo nesta unidade

#include <mmdeviceapi.h>  // traz PROPERTYKEY
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <winioctl.h>  // antes do ks.h
#include <ks.h>        // antes do ksmedia.h
#include <ksmedia.h>

#include "platform/win/endpoint.h"
#include "platform/win/paths.h"

namespace naar::platform {

bool createEnumerator(ComPtr<IMMDeviceEnumerator>& out) {
  return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), out.putVoid()));
}

HRESULT findEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& id, IMMDevice** out) {
  return id.empty() ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, out)
                    : enumerator->GetDevice(id.c_str(), out);
}

HRESULT findCaptureEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& id,
                            IMMDevice** out) {
  return id.empty() ? enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, out)
                    : enumerator->GetDevice(id.c_str(), out);
}

std::string friendlyName(IMMDevice* device) {
  ComPtr<IPropertyStore> props;
  if (FAILED(device->OpenPropertyStore(STGM_READ, props.put()))) {
    return {};
  }
  PROPVARIANT value;
  PropVariantInit(&value);
  std::string name;
  if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR) {
    name = toUtf8(value.pwszVal);
  }
  PropVariantClear(&value);
  return name;
}

std::wstring endpointId(IMMDevice* device) {
  LPWSTR id = nullptr;
  std::wstring result;
  if (SUCCEEDED(device->GetId(&id))) {
    result = id;
    CoTaskMemFree(id);
  }
  return result;
}

bool endpointFormat(IMMDevice* device, EndpointFormat& out) {
  ComPtr<IPropertyStore> props;
  if (FAILED(device->OpenPropertyStore(STGM_READ, props.put()))) {
    return false;
  }
  PROPVARIANT value;
  PropVariantInit(&value);
  bool ok = false;
  if (SUCCEEDED(props->GetValue(PKEY_AudioEngine_DeviceFormat, &value)) && value.vt == VT_BLOB &&
      value.blob.cbSize >= sizeof(WAVEFORMATEX)) {
    const auto* wf = reinterpret_cast<const WAVEFORMATEX*>(value.blob.pBlobData);
    out.sampleRate = wf->nSamplesPerSec;
    out.channels = wf->nChannels;
    out.channelMask = defaultChannelMask(wf->nChannels);
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        value.blob.cbSize >= sizeof(WAVEFORMATEXTENSIBLE)) {
      out.channelMask = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf)->dwChannelMask;
    }
    ok = out.sampleRate > 0 && out.channels > 0;
  }
  PropVariantClear(&value);
  return ok;
}

WAVEFORMATEXTENSIBLE makeFormat(wasapi::SampleFormat f, std::uint32_t rate, std::uint32_t channels,
                                DWORD channelMask) {
  WAVEFORMATEXTENSIBLE wf{};
  wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  wf.Format.nChannels = static_cast<WORD>(channels);
  wf.Format.nSamplesPerSec = rate;
  wf.Format.wBitsPerSample = static_cast<WORD>(wasapi::bytesPerSample(f) * 8);
  wf.Format.nBlockAlign = static_cast<WORD>(channels * wasapi::bytesPerSample(f));
  wf.Format.nAvgBytesPerSec = rate * wf.Format.nBlockAlign;
  wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  wf.Samples.wValidBitsPerSample =
      static_cast<WORD>(f == wasapi::SampleFormat::Int24In32 ? 24 : wf.Format.wBitsPerSample);
  wf.dwChannelMask = channelMask;
  wf.SubFormat = f == wasapi::SampleFormat::Float32 ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
                                                    : KSDATAFORMAT_SUBTYPE_PCM;
  return wf;
}

DWORD defaultChannelMask(std::uint32_t channels) {
  switch (channels) {
    case 1:
      return SPEAKER_FRONT_CENTER;
    case 2:
      return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    default:
      return 0;
  }
}

}  // namespace naar::platform
