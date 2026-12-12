// Atalhos da seção 10: texto <-> combinação e o atalhos.json editável.

#include <doctest/doctest.h>
#include <imgui.h>

#include <fstream>

#include "render_support.h"
#include "ui/shortcuts.h"

using namespace naar::ui;

TEST_CASE("atalhos: texto vira combinação e volta igual") {
  CHECK(parseChord("Ctrl+Shift+S") == (ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S));
  CHECK(parseChord("Space") == ImGuiKey_Space);
  CHECK(parseChord("ctrl+z") == (ImGuiMod_Ctrl | ImGuiKey_Z));
  CHECK(parseChord("Ctrl+") == 0);
  CHECK(parseChord("Ctrl+Teclafalsa") == 0);
  CHECK(parseChord("") == 0);

  // Todos os padrões têm nome e voltam à mesma combinação.
  const Shortcuts defaults;
  for (int a = 0; a < static_cast<int>(Action::Count); ++a) {
    for (const KeyChord c : defaults.chords(static_cast<Action>(a))) {
      CAPTURE(actionInfo(static_cast<Action>(a)).id);
      CHECK(parseChord(chordName(c)) == c);
    }
  }
  CHECK(defaults.label(Action::Undo) == "Ctrl+Z");
  CHECK(defaults.label(Action::PlayStop) == "Space");
}

TEST_CASE("atalhos: arquivo ausente recebe os padrões; o editado vale") {
  const naartest::TempFolder dir("atalhos");
  const auto file = dir.path() / "atalhos.json";

  Shortcuts s;
  s.load(file);
  REQUIRE(std::filesystem::exists(file));
  Shortcuts reread;
  reread.load(file);
  for (int a = 0; a < static_cast<int>(Action::Count); ++a) {
    CHECK(reread.chords(static_cast<Action>(a)) == s.chords(static_cast<Action>(a)));
  }

  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << R"({"desfazer": ["Ctrl+Alt+Z", "nada disso"], "cortar": [], "salvar": "F2"})";
  }
  Shortcuts edited;
  edited.load(file);
  CHECK(edited.chords(Action::Undo) ==
        std::vector<KeyChord>{ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Z});  // o inválido sai
  CHECK(edited.chords(Action::Split).empty());                              // sem atalho
  CHECK(edited.chords(Action::Save) == std::vector<KeyChord>{ImGuiKey_F2});
  CHECK(edited.chords(Action::Redo) == Shortcuts().chords(Action::Redo));  // ausente: padrão

  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << "isto não é json";
  }
  Shortcuts broken;
  broken.load(file);
  CHECK(broken.chords(Action::Undo) == Shortcuts().chords(Action::Undo));
}
