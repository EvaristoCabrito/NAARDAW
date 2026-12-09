#pragma once

namespace naar::platform {

// Liga as peças do verificador da thread de áudio que dependem do Windows
// (só em Debug, NAAR_RT_CHECK=1):
// - gancho de alocação da CRT de depuração (_CrtSetAllocHook), que pega
//   malloc/realloc/free vindos de código C, além do operator new;
// - manipulador de violação que escreve no depurador e gera uma exceção SEH,
//   para o minidump mostrar a pilha de quem violou a regra.
void installRealtimeChecks();

}  // namespace naar::platform
