#pragma once

// Operações de edição da seção 10 sobre o modelo. Cada uma recebe uma
// Transaction: quem chama cria a transação, chama uma ou mais operações e
// guarda o comando de finish() na pilha de desfazer.

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "model/project.h"
#include "model/undo.h"

namespace naar::model::edits {

// Menor duração de um clip depois de aparar ou cortar (1 ms).
inline constexpr Flicks kMinClipLength = kFlicksPerSecond / 1000;

// --- Trilhas ------------------------------------------------------------------

Id addTrack(Transaction& tx, TrackKind kind, std::string name, std::size_t index);
// Apaga as trilhas. Quem mandava para um barramento apagado passa a mandar
// para o master; envios para ele somem.
void deleteTracks(Transaction& tx, std::span<const Id> tracks);
// true se ligar `from` -> `to` fecharia um ciclo de roteamento.
bool wouldCreateCycle(const Project& project, Id from, Id to);
bool setOutput(Transaction& tx, Id track, Id output);
// kNoId se o barramento não existir ou se o envio fechar um ciclo.
Id addSend(Transaction& tx, Id track, Id bus);
void removeSend(Transaction& tx, Id track, Id send);

// --- Mídia e clips --------------------------------------------------------------

// Acrescenta a mídia (ou devolve a que já tem o mesmo caminho).
Id addMedia(Transaction& tx, Media media);
// Acrescenta o clip (novo id) mantendo a ordem por início.
Id addClip(Transaction& tx, Id track, Clip clip);

// A seleção mais os clips dos mesmos grupos de vínculo.
std::vector<Id> withLinked(const Project& project, std::span<const Id> clips);

// Move no tempo (delta) e entre trilhas de áudio (trackDelta posições). Os
// vinculados vão junto. O início nunca fica antes de 0.
void moveClips(Transaction& tx, std::span<const Id> clips, Flicks delta, int trackDelta);
// Corta no instante `at` cada clip que o contém. Devolve os novos clips (as
// metades da direita).
std::vector<Id> splitClips(Transaction& tx, std::span<const Id> clips, Flicks at);
// Apara a borda esquerda ou direita em `delta` (positivo encurta à esquerda e
// alonga à direita). Limitado pela mídia e pela duração mínima. Ripple: os
// clips seguintes na mesma trilha acompanham a mudança de duração.
void trimStart(Transaction& tx, std::span<const Id> clips, Flicks delta, bool ripple);
void trimEnd(Transaction& tx, std::span<const Id> clips, Flicks delta, bool ripple);
void setFade(Transaction& tx, Id clip, bool fadeIn, Fade fade);
void setClipGain(Transaction& tx, std::span<const Id> clips, float gainDb);
// Ripple: fecha o buraco deixado em cada trilha.
void deleteClips(Transaction& tx, std::span<const Id> clips, bool ripple);
void linkClips(Transaction& tx, std::span<const Id> clips);
void unlinkClips(Transaction& tx, std::span<const Id> clips);

struct Clipboard {
  struct Item {
    int trackOffset = 0;  // em trilhas de áudio, a partir da primeira copiada
    Clip clip;            // start relativo ao início da cópia
  };
  std::vector<Item> items;
  Flicks length = 0;
  bool empty() const noexcept { return items.empty(); }
};

Clipboard copyClips(const Project& project, std::span<const Id> clips);
// Cola a partir da trilha de áudio `firstTrack` no instante `at`. Ripple: abre
// espaço empurrando os clips a partir de `at` nas trilhas atingidas.
std::vector<Id> pasteClips(Transaction& tx, const Clipboard& clipboard, Id firstTrack, Flicks at,
                           bool ripple);
// Cópia logo depois do fim da seleção, nas mesmas trilhas.
std::vector<Id> duplicateClips(Transaction& tx, std::span<const Id> clips);

// --- Plugins ------------------------------------------------------------------

Id insertPlugin(Transaction& tx, Id track, std::size_t index, PluginSlot slot);
// Também apaga as faixas de automação do slot.
void removePlugin(Transaction& tx, Id track, Id slot);
void movePlugin(Transaction& tx, Id track, Id slot, std::size_t newIndex);
void setPluginBypass(Transaction& tx, Id track, Id slot, bool bypass);
void setPluginSandboxed(Transaction& tx, Id track, Id slot, bool sandboxed);
// Liga um controlador MIDI a um parâmetro do slot. O mesmo controlador no
// mesmo canal passa a mandar só nesse parâmetro do slot (o anterior sai).
void addMidiControl(Transaction& tx, Id track, Id slot, MidiControl control);
void removeMidiControl(Transaction& tx, Id track, Id slot, std::size_t index);

// --- Automação ----------------------------------------------------------------

// Faixa para o alvo (cria se não existir).
Id ensureLane(Transaction& tx, Id track, const AutomationTarget& target);
void setLanePoints(Transaction& tx, Id track, Id lane, std::vector<AutomationPoint> points);
void setLaneMode(Transaction& tx, Id track, Id lane, AutomationMode mode);
void removeLane(Transaction& tx, Id track, Id lane);

// Ordena os clips de uma trilha por início (e id, para empates).
void sortClips(Track& track);

}  // namespace naar::model::edits
