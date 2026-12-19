#pragma once

// Atalhos de teclado (seção 10): padrões da especificação, gravados em
// atalhos.json na pasta de dados, que o usuário PODE editar. Cada ação aceita
// várias combinações, como "Ctrl+Z" ou "Shift+Equal".

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace naar::ui {

enum class Action : std::uint8_t {
  PlayStop,
  Split,
  Undo,
  Redo,
  Delete,
  Save,
  SaveAs,
  Open,
  New,
  Import,
  Mute,
  Solo,
  Loop,
  ZoomIn,
  ZoomOut,
  Home,
  End,
  Copy,
  Paste,
  Duplicate,
  SelectAll,
  Snap,
  Ripple,
  MusicalKeyboard,
  Export,
  Count
};

struct ActionInfo {
  const char* id;     // chave no atalhos.json
  const char* label;  // texto nos menus
};
const ActionInfo& actionInfo(Action action);

// Combinação: tecla do ImGui (ImGuiKey) mais modificadores (ImGuiMod_*).
using KeyChord = int;

// "Ctrl+Shift+S" -> combinação; 0 se não reconhecer.
KeyChord parseChord(const std::string& text);
std::string chordName(KeyChord chord);

class Shortcuts {
 public:
  Shortcuts();
  // Lê o arquivo; grava os padrões se ele não existir. JSON inválido deixa os
  // padrões; ação ausente fica com o padrão; combinação não reconhecida é
  // ignorada, com aviso no log.
  void load(const std::filesystem::path& file);
  bool save(const std::filesystem::path& file) const;

  const std::vector<KeyChord>& chords(Action a) const {
    return chords_[static_cast<std::size_t>(a)];
  }
  // Texto para o menu ("Ctrl+Z").
  std::string label(Action a) const;
  // Neste quadro. letters=false ignora teclas sem Ctrl/Alt (teclado musical
  // ligado ou campo de texto).
  bool pressed(Action a, bool letters) const;

 private:
  std::array<std::vector<KeyChord>, static_cast<std::size_t>(Action::Count)> chords_;
};

}  // namespace naar::ui
