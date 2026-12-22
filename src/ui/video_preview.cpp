#include "ui/video_preview.h"

#include <windows.h>
#include <dwmapi.h>
#include <imgui.h>

#include <algorithm>
#include <cstdint>

#include "audio/engine.h"

namespace naar::ui {

namespace {

// QueryPerformanceCounter em nanossegundos, na mesma conta do steady_clock
// do MSVC (midiClockNow).
std::int64_t qpcToNs(std::int64_t qpc, std::int64_t freq) {
  return qpc / freq * 1'000'000'000 + qpc % freq * 1'000'000'000 / freq;
}

}  // namespace

std::int64_t VideoPreview::nextVblankNs() const {
  const std::int64_t now = audio::midiClockNow();
  DWM_TIMING_INFO info{};
  info.cbSize = sizeof(info);
  LARGE_INTEGER freq{};
  QueryPerformanceFrequency(&freq);
  if (FAILED(DwmGetCompositionTimingInfo(nullptr, &info)) || info.qpcRefreshPeriod == 0 ||
      freq.QuadPart <= 0) {
    return now + 16'666'667;  // sem DWM: um período de 60 Hz
  }
  const auto vblank = qpcToNs(static_cast<std::int64_t>(info.qpcVBlank), freq.QuadPart);
  const auto period = qpcToNs(static_cast<std::int64_t>(info.qpcRefreshPeriod), freq.QuadPart);
  if (period <= 0) {
    return now + 16'666'667;
  }
  // O primeiro vblank depois de agora.
  const std::int64_t n = now >= vblank ? (now - vblank) / period + 1 : 0;
  return vblank + n * period;
}

void VideoPreview::update(Session& s) {
  if (!s.hasVideo()) {
    picture_ = {};
    return;
  }
  const Flicks t = s.audibleTime(nextVblankNs());
  picture_ = s.video().present(t, s.videoRolling());
}

void VideoPreview::draw(Session& s, bool* open,
                        const std::function<void(float, float, float, float)>& overlay) {
  if (!ImGui::Begin("Vídeo", open)) {
    ImGui::End();
    return;
  }
  video::VideoPlayer& player = s.video();
  const char* qualities[] = {"Cheia", "1/2", "1/4"};
  int q = static_cast<int>(player.quality());
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
  if (ImGui::Combo("Qualidade", &q, qualities, 3)) {
    player.setQuality(static_cast<video::Quality>(q));
  }
  // Proxies (seção 7): só o preview; a exportação lê sempre o original.
  ImGui::SameLine();
  bool proxies = s.useProxies();
  if (ImGui::Checkbox("Proxies", &proxies)) {
    s.setUseProxies(proxies);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Mostra os proxies prontos no lugar dos originais (a exportação usa sempre "
        "os originais)");
  }
  if (s.proxiesBusy()) {
    ImGui::SameLine();
    ImGui::TextDisabled("gerando proxy...");
  }
  const video::VideoPlayer::Stats st = player.stats();
  ImGui::SameLine();
  ImGui::TextDisabled("Perdidos: %llu", static_cast<unsigned long long>(st.dropped));
  if (st.hdr) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "HDR mostrado em SDR");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("O preview converte o HDR (PQ/HLG) para SDR; as cores não são as finais.");
    }
  }

  // Área da imagem: preto com a proporção do projeto, o quadro dentro.
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const model::ProjectSettings& ps = s.project().settings;
  const float aspect =
      ps.height > 0 ? static_cast<float>(ps.width) / static_cast<float>(ps.height) : 16.0f / 9.0f;
  float w = std::max(avail.x, 1.0f);
  float h = w / aspect;
  if (h > avail.y) {
    h = std::max(avail.y, 1.0f);
    w = h * aspect;
  }
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 p0(origin.x + (avail.x - w) * 0.5f, origin.y + std::max(0.0f, (avail.y - h) * 0.5f));
  const ImVec2 p1(p0.x + w, p0.y + h);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 255));
  if (picture_.frame != nullptr) {
    // O quadro ocupa a área mantendo a própria proporção.
    const float fa = static_cast<float>(picture_.frame->width) /
                     static_cast<float>(std::max(picture_.frame->height, 1));
    float fw = w;
    float fh = w / fa;
    if (fh > h) {
      fh = h;
      fw = h * fa;
    }
    const ImVec2 f0(p0.x + (w - fw) * 0.5f, p0.y + (h - fh) * 0.5f);
    const auto id =
        static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(picture_.frame->srv.Get()));
    dl->AddImage(ImTextureRef(id), f0, ImVec2(f0.x + fw, f0.y + fh));
  } else if (!s.hasVideo()) {
    const char* text = "Sem vídeo no projeto";
    const ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText(ImVec2((p0.x + p1.x - ts.x) * 0.5f, (p0.y + p1.y - ts.y) * 0.5f),
                IM_COL32(120, 120, 120, 255), text);
  }
  if (overlay && picture_.frame != nullptr) {
    // Sobre o quadro do projeto; o Dummy depois fecha a área do painel.
    overlay(p0.x, p0.y, w, h);
    ImGui::SetCursorScreenPos(origin);
  }
  ImGui::Dummy(avail);
  ImGui::End();
}

}  // namespace naar::ui
