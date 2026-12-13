#pragma once

// Entradas MIDI externas (etapa 3) pelo WinMM (D-053).
//
// - O driver chama o callback numa thread dele, para cada mensagem curta,
//   com o instante da chegada no relógio std::chrono::steady_clock (o mesmo
//   do motor). O callback não aloca, não trava e não chama a API do Windows
//   além do permitido nos callbacks do WinMM.
// - Sysex e mensagens de tempo real (relógio, ativo) ficam de fora.
// - O índice do WinMM muda quando um dispositivo entra ou sai; a entrada é
//   identificada pelo nome (com " (2)", " (3)"... quando o nome se repete).

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace naar::platform {

struct MidiInputInfo {
  std::string id;    // estável entre sessões enquanto o nome não mudar
  std::string name;  // nome do dispositivo, UTF-8
};

std::vector<MidiInputInfo> listMidiInputs();

// message: status | data1 << 8 | data2 << 16. timeNs: steady_clock, em ns.
using MidiCallback = void (*)(void* context, std::int64_t timeNs, std::uint32_t message) noexcept;

class MidiInputs {
 public:
  MidiInputs();
  ~MidiInputs();
  MidiInputs(const MidiInputs&) = delete;
  MidiInputs& operator=(const MidiInputs&) = delete;

  // Fecha as abertas e abre as pedidas que existirem agora. Thread da
  // interface. Devolve as que não abriram, com o motivo.
  std::vector<std::string> open(const std::vector<std::string>& ids, MidiCallback callback,
                                void* context);
  void close();

  struct PortState {
    std::string id;
    std::uint64_t messages = 0;  // mensagens recebidas desde a abertura
  };
  std::vector<PortState> ports() const;

  struct Port;  // definida na implementação (o callback do driver usa)

 private:
  std::vector<std::unique_ptr<Port>> ports_;
};

}  // namespace naar::platform
