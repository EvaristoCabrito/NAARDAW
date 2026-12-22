#pragma once

// ImGui sem janela nem placa de vídeo nos testes: a lógica da interface e as
// listas de desenho, com o mouse e o teclado de verdade.

#include <doctest/doctest.h>
#include <imgui.h>

#include <functional>
#include <string>
#include <utility>

#include "platform/win/paths.h"

namespace naartest {

class HeadlessGui {
 public:
  HeadlessGui() {
    ctx_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    // O ImGui do projeto não traz fonte embutida (seção 10): a do sistema, como o app.
    const std::string font =
        naar::platform::toUtf8((naar::platform::fontsDir() / L"segoeui.ttf").wstring());
    REQUIRE(io.Fonts->AddFontFromFileTTF(font.c_str(), 16.0f) != nullptr);
  }
  ~HeadlessGui() { ImGui::DestroyContext(ctx_); }
  HeadlessGui(const HeadlessGui&) = delete;
  HeadlessGui& operator=(const HeadlessGui&) = delete;

  void setDraw(std::function<void()> draw) { draw_ = std::move(draw); }
  void frame() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(1000.0f, 700.0f));
    draw_();
    ImGui::Render();
  }
  void move(float x, float y) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    frame();
  }
  void button(int b, bool down) {
    ImGui::GetIO().AddMouseButtonEvent(b, down);
    frame();
  }
  void key(ImGuiKey k, bool down) {
    ImGui::GetIO().AddKeyEvent(k, down);
    frame();
  }
  // Aperta em a, arrasta em passos até b e solta.
  void drag(ImVec2 a, ImVec2 b, int b0 = 0) {
    move(a.x, a.y);
    button(b0, true);
    for (int i = 1; i <= 6; ++i) {
      const float f = static_cast<float>(i) / 6.0f;
      move(a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f);
    }
    button(b0, false);
  }

 private:
  ImGuiContext* ctx_ = nullptr;
  std::function<void()> draw_;
};

}  // namespace naartest
