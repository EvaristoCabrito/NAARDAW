#include "sandbox/pipe_io.h"

#include <algorithm>

#include "sandbox/protocol.h"

namespace naar::sandbox {

namespace {

// Um evento por thread, reaproveitado em todas as operações.
HANDLE ioEvent() {
  thread_local HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  return event;
}

void pumpMessages(Pump pump) {
  MSG msg;
  if (pump == Pump::SentOnly) {
    // PeekMessage entrega as mensagens enviadas; as postadas ficam na fila.
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    return;
  }
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

}  // namespace

bool pipeTransfer(HANDLE pipe, bool write, void* data, std::size_t size, DWORD timeoutMs,
                  Pump pump) {
  HANDLE event = ioEvent();
  if (event == nullptr) {
    return false;
  }
  auto* p = static_cast<std::uint8_t*>(data);
  const ULONGLONG deadline = timeoutMs == INFINITE ? 0 : GetTickCount64() + timeoutMs;
  const DWORD wake = pump == Pump::All ? QS_ALLINPUT : QS_SENDMESSAGE;
  while (size > 0) {
    OVERLAPPED ov{};
    ov.hEvent = event;
    ResetEvent(event);
    const auto chunk = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 20));
    const BOOL started =
        write ? WriteFile(pipe, p, chunk, nullptr, &ov) : ReadFile(pipe, p, chunk, nullptr, &ov);
    if (started == FALSE && GetLastError() != ERROR_IO_PENDING) {
      return false;
    }
    for (;;) {
      DWORD wait = INFINITE;
      if (timeoutMs != INFINITE) {
        const ULONGLONG now = GetTickCount64();
        wait = now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
      }
      const DWORD r = MsgWaitForMultipleObjectsEx(1, &event, wait, wake, MWMO_INPUTAVAILABLE);
      if (r == WAIT_OBJECT_0) {
        break;
      }
      if (r == WAIT_OBJECT_0 + 1) {
        pumpMessages(pump);
        continue;
      }
      // Tempo esgotado ou erro: cancela e espera o cancelamento terminar,
      // porque o buffer e o OVERLAPPED são desta pilha.
      CancelIoEx(pipe, &ov);
      DWORD ignored = 0;
      GetOverlappedResult(pipe, &ov, &ignored, TRUE);
      return false;
    }
    DWORD done = 0;
    if (GetOverlappedResult(pipe, &ov, &done, FALSE) == FALSE || done == 0) {
      return false;
    }
    p += done;
    size -= done;
  }
  return true;
}

bool sendMessage(HANDLE pipe, std::uint32_t code, const std::vector<std::uint8_t>& body,
                 DWORD timeoutMs, Pump pump) {
  // Cabeçalho e corpo numa escrita só: o outro lado lê o cabeçalho e já tem o resto.
  std::vector<std::uint8_t> buffer(sizeof(MessageHeader) + body.size());
  const MessageHeader header{code, static_cast<std::uint32_t>(body.size())};
  std::memcpy(buffer.data(), &header, sizeof(header));
  if (!body.empty()) {
    std::memcpy(buffer.data() + sizeof(header), body.data(), body.size());
  }
  return pipeTransfer(pipe, true, buffer.data(), buffer.size(), timeoutMs, pump);
}

bool receiveMessage(HANDLE pipe, std::uint32_t& code, std::vector<std::uint8_t>& body,
                    DWORD timeoutMs, Pump pump) {
  MessageHeader header{};
  if (!pipeTransfer(pipe, false, &header, sizeof(header), timeoutMs, pump)) {
    return false;
  }
  if (header.size > kMaxMessage) {
    return false;
  }
  code = header.code;
  body.resize(header.size);
  // O corpo já foi escrito junto com o cabeçalho: um limite curto basta.
  return header.size == 0 || pipeTransfer(pipe, false, body.data(), body.size(),
                                          timeoutMs == INFINITE ? 30000 : timeoutMs, pump);
}

}  // namespace naar::sandbox
