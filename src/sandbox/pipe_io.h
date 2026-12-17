#pragma once

// Mensagens do protocolo de controle num pipe aberto com FILE_FLAG_OVERLAPPED.
// As esperas atendem mensagens do Windows da thread: sem isso, uma janela do
// plughost com dona no NAAR (filas de entrada ligadas) travaria as duas pontas.

#include <windows.h>

#include <cstdint>
#include <vector>

namespace naar::sandbox {

enum class Pump : std::uint8_t {
  SentOnly,  // só mensagens enviadas por outras threads (SendMessage): sem reentrar no laço
  All,       // todas: a thread principal do plughost, que não tem outro laço
};

// Lê ou escreve exatamente `size` bytes. INFINITE: sem limite de tempo.
// Falha se o tempo acabar ou o pipe quebrar (o outro processo fechou).
bool pipeTransfer(HANDLE pipe, bool write, void* data, std::size_t size, DWORD timeoutMs,
                  Pump pump);

bool sendMessage(HANDLE pipe, std::uint32_t code, const std::vector<std::uint8_t>& body,
                 DWORD timeoutMs, Pump pump);

// Espera `timeoutMs` pelo cabeçalho; o corpo vem logo atrás.
bool receiveMessage(HANDLE pipe, std::uint32_t& code, std::vector<std::uint8_t>& body,
                    DWORD timeoutMs, Pump pump);

}  // namespace naar::sandbox
