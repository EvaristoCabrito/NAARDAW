#include "video_support.h"

#include <windows.h>

#include <format>
#include <mutex>
#include <stdexcept>

#include "gen_media/h264_writer.h"
#include "platform/win/paths.h"

namespace naartest {

using naar::platform::ComPtr;

bool hardwareDecode() {
  char value[8] = {};
  return GetEnvironmentVariableA("NAAR_TESTE_VIDEO_SOFTWARE", value, sizeof(value)) == 0 ||
         value[0] != '1';
}

naar::platform::GraphicsDevice& gpu() {
  static naar::platform::GraphicsDevice device;
  static std::once_flag once;
  std::call_once(once, [] {
    if (!device.create()) {
      throw std::runtime_error("D3D11 indisponível");
    }
  });
  return device;
}

std::filesystem::path testVideo(const std::string& name, const naar::testmedia::VideoSpec& spec) {
  // A versão muda quando o gerador muda: arquivos antigos não são reusados.
  constexpr int kGeneratorVersion = 1;
  wchar_t temp[MAX_PATH] = {};
  GetTempPathW(MAX_PATH, temp);
  const std::filesystem::path dir =
      std::filesystem::path(temp) / std::format(L"naar-video-teste-{}", kGeneratorVersion);
  std::filesystem::create_directories(dir);
  const std::filesystem::path file = dir / naar::platform::fromUtf8Path(name);
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) {
    const std::filesystem::path part =
        file.parent_path() / (file.stem().wstring() + L".parte" + file.extension().wstring());
    std::string error;
    if (!naar::testmedia::writeVideo(part, spec, &error)) {
      throw std::runtime_error(name + ": " + error);
    }
    std::filesystem::rename(part, file);
  }
  return file;
}

FrameCode readFrame(const naar::video::CachedFrame& frame, int videoWidth, int videoHeight) {
  FrameCode out;
  ID3D11Device* device = gpu().device();
  ID3D11DeviceContext* ctx = gpu().context();
  D3D11_TEXTURE2D_DESC td{};
  frame.texture->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&td, nullptr, &staging))) {
    return out;
  }
  const naar::platform::DeviceLock lock(gpu().multithread());
  ctx->CopyResource(staging.Get(), frame.texture.Get());
  D3D11_MAPPED_SUBRESOURCE map{};
  if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
    return out;
  }
  const auto red = [&](int x, int y) {
    x = std::clamp(x, 0, frame.width - 1);
    y = std::clamp(y, 0, frame.height - 1);
    const auto* row = static_cast<const std::uint8_t*>(map.pData) + std::size_t(y) * map.RowPitch;
    return static_cast<int>(row[std::size_t(x) * 4 + 2]);  // BGRA
  };
  const double sx = static_cast<double>(frame.width) / videoWidth;
  const double sy = static_cast<double>(frame.height) / videoHeight;
  const int codeY = 16 * ((videoHeight + 15) / 16 - 1) + 4;
  for (int i = 0; i < naar::testmedia::kCodeBits; ++i) {
    const int x = static_cast<int>((16 * i + 8) * sx);
    if (red(x, static_cast<int>(codeY * sy)) > 128) {
      out.code |= 1u << i;
    }
  }
  out.center = red(frame.width / 2, frame.height / 2);
  ctx->Unmap(staging.Get(), 0);
  out.ok = true;
  return out;
}

}  // namespace naartest
