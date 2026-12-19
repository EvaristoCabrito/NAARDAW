#include "video/frame_converter.h"

#include <d3dcompiler.h>

#include <array>
#include <cstring>

#include "core/log.h"

namespace naar::video {
namespace {

constexpr char kVertexShader[] = R"(
struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VOut main(uint id : SV_VertexID) {
  VOut o;
  float2 uv = float2((id << 1) & 2, id & 2);
  o.uv = uv;
  o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  return o;
}
)";

// LAYOUT 0: Y + UV; 1: Y + U + V; 2: RGBA.
constexpr char kPixelShader[] = R"(
cbuffer Params : register(b0) {
  float4 rowR;
  float4 rowG;
  float4 rowB;
  float scale;
  uint transfer;
  float2 pad;
};
SamplerState smp : register(s0);
#if LAYOUT == 0
Texture2D<float> tY : register(t0);
Texture2D<float2> tUV : register(t1);
#elif LAYOUT == 1
Texture2D<float> tY : register(t0);
Texture2D<float> tU : register(t1);
Texture2D<float> tV : register(t2);
#else
Texture2D<float4> tRGBA : register(t0);
#endif

float pqEotf(float v) {
  const float m1 = 0.1593017578125, m2 = 78.84375;
  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
  float p = pow(saturate(v), 1.0 / m2);
  return pow(max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1) * 10000.0;  // cd/m2
}
float hlgInverse(float v) {
  const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
  return v <= 0.5 ? v * v / 3.0 : (exp((v - c) / a) + b) / 12.0;
}
// HDR (BT.2020) para SDR BT.709: luz em cd/m2, branco de referência em 203,
// Reinhard estendido até 1000 cd/m2.
float3 toSdr(float3 rgb) {
  float3 nits;
  if (transfer == 1) {
    nits = float3(pqEotf(rgb.r), pqEotf(rgb.g), pqEotf(rgb.b));
  } else {
    float3 e = float3(hlgInverse(rgb.r), hlgInverse(rgb.g), hlgInverse(rgb.b));
    nits = 1000.0 * pow(max(e, 0.0), 1.2);
  }
  float3 x = nits / 203.0;
  const float w = 1000.0 / 203.0;
  x = x * (1.0 + x / (w * w)) / (1.0 + x);
  float3 lin = float3(dot(float3(1.6605, -0.5876, -0.0728), x),
                      dot(float3(-0.1246, 1.1329, -0.0083), x),
                      dot(float3(-0.0182, -0.1006, 1.1187), x));
  return pow(saturate(lin), 1.0 / 2.2);
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
#if LAYOUT == 2
  return float4(tRGBA.Sample(smp, uv).rgb, 1.0);
#else
  float y = tY.Sample(smp, uv) * scale;
#if LAYOUT == 0
  float2 c = tUV.Sample(smp, uv) * scale;
#else
  float2 c = float2(tU.Sample(smp, uv), tV.Sample(smp, uv)) * scale;
#endif
  float4 v = float4(y, c.x, c.y, 1.0);
  float3 rgb = float3(dot(rowR, v), dot(rowG, v), dot(rowB, v));
  if (transfer != 0) {
    rgb = toSdr(saturate(rgb));
  }
  return float4(saturate(rgb), 1.0);
#endif
}
)";

struct Params {
  float rowR[4];
  float rowG[4];
  float rowB[4];
  float scale;
  std::uint32_t transfer;
  float pad[2];
};
static_assert(sizeof(Params) % 16 == 0);

bool compile(const char* source, std::size_t size, const char* target, const char* layout,
             ComPtr<ID3DBlob>* out) {
  const D3D_SHADER_MACRO macros[] = {{"LAYOUT", layout}, {nullptr, nullptr}};
  ComPtr<ID3DBlob> errors;
  const HRESULT hr =
      D3DCompile(source, size, nullptr, layout != nullptr ? macros : nullptr, nullptr, "main",
                 target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out->GetAddressOf(), &errors);
  if (FAILED(hr)) {
    log::error("Shader de vídeo ({}): {}", target,
               errors ? static_cast<const char*>(errors->GetBufferPointer()) : "erro");
    return false;
  }
  return true;
}

// Linhas da matriz que leva (y, cb, cr, 1), já normalizados para 0..1 na
// profundidade do arquivo, a R'G'B'.
Params paramsFor(const ColorInfo& c) {
  double kr = 0.2126;
  double kb = 0.0722;
  if (c.matrix == Matrix::Bt601) {
    kr = 0.299;
    kb = 0.114;
  } else if (c.matrix == Matrix::Bt2020) {
    kr = 0.2627;
    kb = 0.0593;
  }
  const double kg = 1.0 - kr - kb;
  const int n = c.bitDepth;
  const double max = static_cast<double>((1 << n) - 1);
  const double unit = static_cast<double>(1 << (n - 8));
  double yOff = 0.0;
  double yMul = 1.0;
  double cOff = static_cast<double>(1 << (n - 1)) / max;
  double cMul = 1.0;
  if (!c.fullRange) {
    yOff = 16.0 * unit / max;
    yMul = max / (219.0 * unit);
    cOff = 128.0 * unit / max;
    cMul = max / (224.0 * unit);
  }
  // R = Y' + 2(1-kr) Cr'; G = Y' - 2kb(1-kb)/kg Cb' - 2kr(1-kr)/kg Cr';
  // B = Y' + 2(1-kb) Cb'.
  const double m[3][3] = {{1.0, 0.0, 2.0 * (1.0 - kr)},
                          {1.0, -2.0 * kb * (1.0 - kb) / kg, -2.0 * kr * (1.0 - kr) / kg},
                          {1.0, 2.0 * (1.0 - kb), 0.0}};
  Params p{};
  float* rows[3] = {p.rowR, p.rowG, p.rowB};
  for (int r = 0; r < 3; ++r) {
    rows[r][0] = static_cast<float>(m[r][0] * yMul);
    rows[r][1] = static_cast<float>(m[r][1] * cMul);
    rows[r][2] = static_cast<float>(m[r][2] * cMul);
    rows[r][3] = static_cast<float>(-(m[r][0] * yMul * yOff) - m[r][1] * cMul * cOff -
                                    m[r][2] * cMul * cOff);
  }
  p.scale = 1.0f;
  if (n > 8) {
    const double stored = c.msbAligned ? max * static_cast<double>(1 << (16 - n)) : max;
    p.scale = static_cast<float>(65535.0 / stored);
  }
  p.transfer = static_cast<std::uint32_t>(c.transfer);
  return p;
}

}  // namespace

bool FrameConverter::create(ID3D11Device* device) {
  reset();
  ComPtr<ID3DBlob> blob;
  if (!compile(kVertexShader, sizeof(kVertexShader) - 1, "vs_4_0", nullptr, &blob) ||
      FAILED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                        &vs_))) {
    reset();
    return false;
  }
  const char* layouts[3] = {"0", "1", "2"};
  for (int i = 0; i < 3; ++i) {
    blob.Reset();
    if (!compile(kPixelShader, sizeof(kPixelShader) - 1, "ps_4_0", layouts[i], &blob) ||
        FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                         &ps_[i]))) {
      reset();
      return false;
    }
  }
  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = sizeof(Params);
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  D3D11_SAMPLER_DESC sd{};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  D3D11_RASTERIZER_DESC rd{};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.DepthClipEnable = TRUE;
  D3D11_BLEND_DESC blend{};
  blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  D3D11_DEPTH_STENCIL_DESC dd{};
  dd.DepthEnable = FALSE;
  dd.StencilEnable = FALSE;
  if (FAILED(device->CreateBuffer(&bd, nullptr, &constants_)) ||
      FAILED(device->CreateSamplerState(&sd, &sampler_)) ||
      FAILED(device->CreateRasterizerState(&rd, &raster_)) ||
      FAILED(device->CreateBlendState(&blend, &blend_)) ||
      FAILED(device->CreateDepthStencilState(&dd, &depth_))) {
    log::error("Estados do conversor de vídeo não foram criados");
    reset();
    return false;
  }
  return true;
}

void FrameConverter::reset() {
  vs_.Reset();
  for (auto& ps : ps_) {
    ps.Reset();
  }
  constants_.Reset();
  sampler_.Reset();
  raster_.Reset();
  blend_.Reset();
  depth_.Reset();
}

void FrameConverter::convert(ID3D11DeviceContext* ctx, const ConvertSource& src,
                             ID3D11RenderTargetView* dst, int width, int height) {
  if (!ready()) {
    return;
  }
  const Params params = paramsFor(src.color);
  ctx->UpdateSubresource(constants_.Get(), 0, nullptr, &params, 0, 0);
  D3D11_VIEWPORT vp{};
  vp.Width = static_cast<float>(width);
  vp.Height = static_cast<float>(height);
  vp.MaxDepth = 1.0f;
  ctx->OMSetRenderTargets(1, &dst, nullptr);
  ctx->OMSetBlendState(blend_.Get(), nullptr, 0xFFFFFFFFu);
  ctx->OMSetDepthStencilState(depth_.Get(), 0);
  ctx->RSSetViewports(1, &vp);
  ctx->RSSetState(raster_.Get());
  ctx->IASetInputLayout(nullptr);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->VSSetShader(vs_.Get(), nullptr, 0);
  ctx->GSSetShader(nullptr, nullptr, 0);
  ctx->HSSetShader(nullptr, nullptr, 0);
  ctx->DSSetShader(nullptr, nullptr, 0);
  ctx->PSSetShader(ps_[static_cast<int>(src.layout)].Get(), nullptr, 0);
  ID3D11Buffer* cb = constants_.Get();
  ctx->PSSetConstantBuffers(0, 1, &cb);
  ID3D11SamplerState* smp = sampler_.Get();
  ctx->PSSetSamplers(0, 1, &smp);
  ctx->PSSetShaderResources(0, 3, src.planes);
  ctx->Draw(3, 0);
  // Solta as vistas: a textura de destino vai ser lida pela interface.
  ID3D11ShaderResourceView* none[3] = {};
  ctx->PSSetShaderResources(0, 3, none);
  ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

}  // namespace naar::video
