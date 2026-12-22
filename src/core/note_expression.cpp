#include "core/note_expression.h"

#include <cstring>

namespace naar {

namespace {

struct Names {
  NoteExpression kind;
  const char* key;
  const char* name;
};

constexpr Names kNames[] = {
    {NoteExpression::Tuning, "tuning", "Afinação"},
    {NoteExpression::Volume, "volume", "Volume"},
    {NoteExpression::Pan, "pan", "Pan"},
    {NoteExpression::Pressure, "pressure", "Pressão"},
    {NoteExpression::Brightness, "brightness", "Brilho"},
};

}  // namespace

const char* noteExpressionName(NoteExpression e) noexcept {
  for (const Names& n : kNames) {
    if (n.kind == e) {
      return n.name;
    }
  }
  return "?";
}

const char* noteExpressionKey(NoteExpression e) noexcept {
  for (const Names& n : kNames) {
    if (n.kind == e) {
      return n.key;
    }
  }
  return "tuning";
}

bool parseNoteExpressionKey(const char* key, NoteExpression* out) noexcept {
  if (key == nullptr) {
    return false;
  }
  for (const Names& n : kNames) {
    if (std::strcmp(n.key, key) == 0) {
      *out = n.kind;
      return true;
    }
  }
  return false;
}

}  // namespace naar
