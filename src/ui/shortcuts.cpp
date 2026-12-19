#include "ui/shortcuts.h"

#include <imgui.h>
#include <yyjson.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "platform/win/files.h"

namespace naar::ui {

namespace {

constexpr ActionInfo kActions[] = {
    {"tocar_parar", "Tocar / parar"},
    {"cortar", "Cortar no cursor"},
    {"desfazer", "Desfazer"},
    {"refazer", "Refazer"},
    {"apagar", "Apagar"},
    {"salvar", "Salvar"},
    {"salvar_como", "Salvar como..."},
    {"abrir", "Abrir..."},
    {"novo", "Novo"},
    {"importar", "Importar áudio..."},
    {"mudo", "Mudo da trilha"},
    {"solo", "Solo da trilha"},
    {"loop", "Loop"},
    {"zoom_mais", "Aproximar"},
    {"zoom_menos", "Afastar"},
    {"inicio", "Início"},
    {"fim", "Fim"},
    {"copiar", "Copiar"},
    {"colar", "Colar"},
    {"duplicar", "Duplicar"},
    {"selecionar_tudo", "Selecionar tudo"},
    {"grade", "Ajustar à grade"},
    {"ripple", "Edição ripple"},
    {"teclado_musical", "Teclado musical"},
    {"exportar", "Exportar..."},
};
static_assert(std::size(kActions) == static_cast<std::size_t>(Action::Count));

// Padrões da seção 10 mais os de uso comum.
const char* const kDefaults[][3] = {
    {"Space", nullptr, nullptr},            // tocar_parar
    {"S", nullptr, nullptr},                // cortar
    {"Ctrl+Z", nullptr, nullptr},           // desfazer
    {"Ctrl+Y", "Ctrl+Shift+Z", nullptr},    // refazer
    {"Delete", "Backspace", nullptr},       // apagar
    {"Ctrl+S", nullptr, nullptr},           // salvar
    {"Ctrl+Shift+S", nullptr, nullptr},     // salvar_como
    {"Ctrl+O", nullptr, nullptr},           // abrir
    {"Ctrl+N", nullptr, nullptr},           // novo
    {"Ctrl+I", nullptr, nullptr},           // importar
    {"M", nullptr, nullptr},                // mudo
    {"Shift+S", nullptr, nullptr},          // solo
    {"L", nullptr, nullptr},                // loop
    {"Equal", "Shift+Equal", "KeypadAdd"},  // zoom_mais
    {"Minus", "KeypadSubtract", nullptr},   // zoom_menos
    {"Home", nullptr, nullptr},             // inicio
    {"End", nullptr, nullptr},              // fim
    {"Ctrl+C", nullptr, nullptr},           // copiar
    {"Ctrl+V", nullptr, nullptr},           // colar
    {"Ctrl+D", nullptr, nullptr},           // duplicar
    {"Ctrl+A", nullptr, nullptr},           // selecionar_tudo
    {"G", nullptr, nullptr},                // grade
    {"R", nullptr, nullptr},                // ripple
    {"Ctrl+K", nullptr, nullptr},           // teclado_musical
    {"Ctrl+E", nullptr, nullptr},           // exportar
};

struct KeyName {
  ImGuiKey key;
  const char* name;
};

// Nomes estáveis (os do ImGui são só para depuração).
const KeyName kKeyNames[] = {
    {ImGuiKey_Space, "Space"},
    {ImGuiKey_Enter, "Enter"},
    {ImGuiKey_Escape, "Escape"},
    {ImGuiKey_Delete, "Delete"},
    {ImGuiKey_Backspace, "Backspace"},
    {ImGuiKey_Tab, "Tab"},
    {ImGuiKey_Insert, "Insert"},
    {ImGuiKey_Home, "Home"},
    {ImGuiKey_End, "End"},
    {ImGuiKey_PageUp, "PageUp"},
    {ImGuiKey_PageDown, "PageDown"},
    {ImGuiKey_LeftArrow, "Left"},
    {ImGuiKey_RightArrow, "Right"},
    {ImGuiKey_UpArrow, "Up"},
    {ImGuiKey_DownArrow, "Down"},
    {ImGuiKey_Equal, "Equal"},
    {ImGuiKey_Minus, "Minus"},
    {ImGuiKey_Comma, "Comma"},
    {ImGuiKey_Period, "Period"},
    {ImGuiKey_Slash, "Slash"},
    {ImGuiKey_KeypadAdd, "KeypadAdd"},
    {ImGuiKey_KeypadSubtract, "KeypadSubtract"},
};

ImGuiKey keyFromName(const std::string& name) {
  if (name.size() == 1) {
    const char c = name[0];
    if (c >= 'A' && c <= 'Z') {
      return static_cast<ImGuiKey>(ImGuiKey_A + (c - 'A'));
    }
    if (c >= 'a' && c <= 'z') {
      return static_cast<ImGuiKey>(ImGuiKey_A + (c - 'a'));
    }
    if (c >= '0' && c <= '9') {
      return static_cast<ImGuiKey>(ImGuiKey_0 + (c - '0'));
    }
  }
  if (name.size() >= 2 && name[0] == 'F') {
    const int n = std::atoi(name.c_str() + 1);
    if (n >= 1 && n <= 12) {
      return static_cast<ImGuiKey>(ImGuiKey_F1 + (n - 1));
    }
  }
  for (const KeyName& k : kKeyNames) {
    if (name == k.name) {
      return k.key;
    }
  }
  return ImGuiKey_None;
}

std::string keyName(ImGuiKey key) {
  if (key >= ImGuiKey_A && key <= ImGuiKey_Z) {
    return std::string(1, static_cast<char>('A' + (key - ImGuiKey_A)));
  }
  if (key >= ImGuiKey_0 && key <= ImGuiKey_9) {
    return std::string(1, static_cast<char>('0' + (key - ImGuiKey_0)));
  }
  if (key >= ImGuiKey_F1 && key <= ImGuiKey_F12) {
    return "F" + std::to_string(1 + (key - ImGuiKey_F1));
  }
  for (const KeyName& k : kKeyNames) {
    if (k.key == key) {
      return k.name;
    }
  }
  return "?";
}

}  // namespace

const ActionInfo& actionInfo(Action action) {
  return kActions[static_cast<std::size_t>(action)];
}

KeyChord parseChord(const std::string& text) {
  KeyChord mods = 0;
  std::size_t start = 0;
  for (;;) {
    const std::size_t plus = text.find('+', start);
    if (plus == std::string::npos || plus == start) {
      break;
    }
    std::string part = text.substr(start, plus - start);
    // Modificadores sem diferença de maiúsculas: o arquivo é editado à mão.
    std::transform(part.begin(), part.end(), part.begin(), [](char ch) {
      return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    });
    if (part == "ctrl") {
      mods |= ImGuiMod_Ctrl;
    } else if (part == "shift") {
      mods |= ImGuiMod_Shift;
    } else if (part == "alt") {
      mods |= ImGuiMod_Alt;
    } else {
      return 0;
    }
    start = plus + 1;
  }
  const ImGuiKey key = keyFromName(text.substr(start));
  return key == ImGuiKey_None ? 0 : (mods | key);
}

std::string chordName(KeyChord chord) {
  std::string out;
  if ((chord & ImGuiMod_Ctrl) != 0) {
    out += "Ctrl+";
  }
  if ((chord & ImGuiMod_Shift) != 0) {
    out += "Shift+";
  }
  if ((chord & ImGuiMod_Alt) != 0) {
    out += "Alt+";
  }
  return out + keyName(static_cast<ImGuiKey>(chord & ~ImGuiMod_Mask_));
}

Shortcuts::Shortcuts() {
  for (std::size_t i = 0; i < chords_.size(); ++i) {
    for (const char* d : kDefaults[i]) {
      if (d != nullptr) {
        chords_[i].push_back(parseChord(d));
      }
    }
  }
}

void Shortcuts::load(const std::filesystem::path& file) {
  const auto text = platform::readFile(file);
  if (!text) {
    save(file);
    return;
  }
  yyjson_doc* doc = yyjson_read(text->data(), text->size(), 0);
  yyjson_val* root = yyjson_doc_get_root(doc);
  if (!yyjson_is_obj(root)) {
    log::warn("atalhos.json inválido; usando os padrões");
    yyjson_doc_free(doc);
    return;
  }
  for (std::size_t i = 0; i < chords_.size(); ++i) {
    yyjson_val* v = yyjson_obj_get(root, kActions[i].id);
    if (v == nullptr) {
      continue;
    }
    std::vector<KeyChord> list;
    const auto add = [&](yyjson_val* s) {
      const char* str = yyjson_get_str(s);
      const KeyChord c = str != nullptr ? parseChord(str) : 0;
      if (c == 0) {
        log::warn("atalhos.json: \"{}\" em {} não reconhecido", str != nullptr ? str : "?",
                  kActions[i].id);
      } else {
        list.push_back(c);
      }
    };
    if (yyjson_is_arr(v)) {
      std::size_t idx = 0;
      std::size_t max = 0;
      yyjson_val* s = nullptr;
      yyjson_arr_foreach(v, idx, max, s) {
        add(s);
      }
    } else {
      add(v);
    }
    chords_[i] = std::move(list);  // lista vazia = ação sem atalho
  }
  yyjson_doc_free(doc);
}

bool Shortcuts::save(const std::filesystem::path& file) const {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  for (std::size_t i = 0; i < chords_.size(); ++i) {
    yyjson_mut_val* arr = yyjson_mut_arr(doc);
    for (const KeyChord c : chords_[i]) {
      const std::string name = chordName(c);
      yyjson_mut_arr_add_strncpy(doc, arr, name.data(), name.size());
    }
    yyjson_mut_obj_add_val(doc, root, kActions[i].id, arr);
  }
  std::size_t len = 0;
  char* out = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  bool ok = false;
  if (out != nullptr) {
    ok = platform::writeFileAtomic(file, std::string_view(out, len));
    std::free(out);
  }
  yyjson_mut_doc_free(doc);
  return ok;
}

std::string Shortcuts::label(Action a) const {
  const auto& list = chords(a);
  return list.empty() ? std::string() : chordName(list.front());
}

bool Shortcuts::pressed(Action a, bool letters) const {
  for (const KeyChord c : chords(a)) {
    const bool plain = (c & (ImGuiMod_Ctrl | ImGuiMod_Alt)) == 0;
    const auto key = static_cast<ImGuiKey>(c & ~ImGuiMod_Mask_);
    const bool printable =
        (key >= ImGuiKey_A && key <= ImGuiKey_Z) || (key >= ImGuiKey_0 && key <= ImGuiKey_9);
    if (!letters && plain && printable) {
      continue;
    }
    if (ImGui::IsKeyChordPressed(c)) {
      return true;
    }
  }
  return false;
}

}  // namespace naar::ui
