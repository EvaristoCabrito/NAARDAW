#pragma once

// Códigos numéricos gravados pela thread de áudio com log::code() (seção 13).
// Os dois inteiros de cada registro têm o significado anotado abaixo.

#include <cstdint>

namespace naar::log {

// O driver ficou 2 s sem pedir dados. a, b: não usados.
inline constexpr std::uint32_t kCodeAudioTimeout = 1001;
// Exceção estruturada dentro de um plugin. a: código da exceção; b: 0.
inline constexpr std::uint32_t kCodePluginCrashed = 1002;
// Plugin devolveu NaN ou infinito; a saída do bloco foi zerada. a: canal.
inline constexpr std::uint32_t kCodePluginNonFinite = 1003;
// Fila de parâmetros ou eventos cheia; o item foi descartado. a: id. b: a
// fila (0 parâmetros dentro do plugin, 1 eventos dentro do plugin, 2
// parâmetros da interface, 3 eventos ao vivo, 4 automação, 5 e 6
// controladores MIDI, 7 grafos aposentados, 8 eventos do instrumento de uma
// trilha, 9 comandos da interface, 10 eventos com a modulação polifônica de
// um insert, a = o slot).
inline constexpr std::uint32_t kCodeQueueFull = 1004;

}  // namespace naar::log
