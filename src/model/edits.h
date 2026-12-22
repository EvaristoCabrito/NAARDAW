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

// O índice fica dentro do grupo do tipo: as trilhas de vídeo vêm antes das
// outras.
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
    int trackOffset = 0;  // nas trilhas do tipo do clip, a partir da primeira copiada
    Clip clip;            // start relativo ao início da cópia
  };
  std::vector<Item> items;
  Flicks length = 0;
  bool empty() const noexcept { return items.empty(); }
};

Clipboard copyClips(const Project& project, std::span<const Id> clips);
// Cola a partir da trilha `firstTrack` no instante `at` (os clips do outro tipo,
// a partir da primeira trilha desse tipo). Ripple: abre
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
// Modulação polifônica do slot (etapa 9): substitui as rotas. A profundidade
// fica em -1..1.
void setPolyMods(Transaction& tx, Id track, Id slot, std::vector<PolyModulation> mods);

// --- Automação ----------------------------------------------------------------

// Faixa para o alvo (cria se não existir).
Id ensureLane(Transaction& tx, Id track, const AutomationTarget& target);
void setLanePoints(Transaction& tx, Id track, Id lane, std::vector<AutomationPoint> points);
void setLaneMode(Transaction& tx, Id track, Id lane, AutomationMode mode);
void removeLane(Transaction& tx, Id track, Id lane);

// Grava a automação do alvo entre from e to (cria a faixa se preciso; ver
// overwriteAutomation em project.h).
void recordAutomation(Transaction& tx, Id track, const AutomationTarget& target, Flicks from,
                      Flicks to, std::span<const AutomationPoint> recorded, Flicks glide);

// --- MIDI (etapa 5) -------------------------------------------------------------

// Menor duração de uma nota depois de editar.
inline constexpr Flicks kMinNoteLength = kFlicksPerSecond / 1000;

// Clip MIDI vazio numa trilha de áudio. kNoId se a trilha não for de áudio.
Id addMidiClip(Transaction& tx, Id track, Flicks start, Flicks length);
// Nota nova (id novo) no clip MIDI. kNoId se o clip não for MIDI.
Id addNote(Transaction& tx, Id clip, MidiNote note);
// Move no tempo e na altura. Um delta único para todas: nenhuma passa de
// 0..127 nem começa antes da origem do clip.
void moveNotes(Transaction& tx, Id clip, std::span<const Id> notes, Flicks delta, int keyDelta);
// Muda a duração (mínimo kMinNoteLength).
void resizeNotes(Transaction& tx, Id clip, std::span<const Id> notes, Flicks delta);
void deleteNotes(Transaction& tx, Id clip, std::span<const Id> notes);
// Velocidade (1..127) igual para todas, ou somada à de cada uma.
void setNoteVelocity(Transaction& tx, Id clip, std::span<const Id> notes, int velocity);
void changeNoteVelocity(Transaction& tx, Id clip, std::span<const Id> notes, int delta);
// Leva o início de cada nota à grade mais próxima, em semínimas do mapa de
// andamento (a duração fica). Sem notas na lista: todas.
void quantizeNotes(Transaction& tx, Id clip, std::span<const Id> notes, double gridQuarters);
// Substitui as notas (gravação de MIDI). Notas sem id ganham um.
void setNotes(Transaction& tx, Id clip, std::vector<MidiNote> notes);
// Ordena as notas por início, tecla e id.
void sortNotes(Clip& clip);
// Expressão da nota (etapa 9): substitui os pontos. Os valores ficam na faixa
// do tipo e os tempos dentro da nota.
void setNoteExpression(Transaction& tx, Id clip, Id note, std::vector<NoteExpressionPoint> points);
// Desenho na faixa de expressão: os pontos do tipo `kind` entre o primeiro e
// o último de `drawn` dão lugar a `drawn` (os de outros tipos ficam). Sem
// pontos desenhados, apaga todos os do tipo.
void drawNoteExpression(Transaction& tx, Id clip, Id note, NoteExpression kind,
                        std::vector<NoteExpressionPoint> drawn);
// Os pontos dentro da nota (0..length) e em ordem de tempo e tipo.
void sortExpression(MidiNote& note);

// --- Andamento (etapa 5) --------------------------------------------------------

// A mesma faixa que o arquivo aceita.
inline constexpr double kMinBpm = 1.0;
inline constexpr double kMaxBpm = 999.0;

// Troca o mapa. Clips MIDI e notas ficam nas mesmas posições musicais
// (remapTime); clips de áudio e automação ficam no mesmo instante.
void setTempoMap(Transaction& tx, TempoMap map);
// Muda o ponto; os pontos seguintes ficam nas mesmas semínimas.
void setTempoPoint(Transaction& tx, std::size_t index, double bpm, int numerator, int denominator);
// Ponto novo em `time` com o andamento e o compasso que valem lá (nada muda
// de lugar). Devolve o índice do ponto.
std::size_t addTempoPoint(Transaction& tx, Flicks time);
// Apaga o ponto (o primeiro fica). Os seguintes ficam nas mesmas semínimas.
void removeTempoPoint(Transaction& tx, std::size_t index);
// Denominador válido: potência de 2 até 64.
bool validDenominator(int denominator) noexcept;

// --- Gravação (etapa 5) ---------------------------------------------------------

// Só trilhas de áudio têm entrada. Canal negativo vira 0.
void setTrackInput(Transaction& tx, Id track, TrackInput input);
void setArmed(Transaction& tx, Id track, bool armed);
void setMonitor(Transaction& tx, Id track, bool monitor);

// --- Vídeo (etapa 8) -------------------------------------------------------------

inline constexpr double kMinScale = 0.01;
inline constexpr double kMaxScale = 100.0;
inline constexpr double kMaxOffset = 100000.0;  // pixels do projeto
inline constexpr double kMaxCrop = 0.99;

// Valores dentro das faixas (opacidade 0..1, escala positiva, recortes que
// deixam imagem).
void sanitize(VideoProps& props);
// Opacidade, posição, escala, rotação, recorte e mistura de `layout` (o resto
// dos clips fica).
void setVideoLayout(Transaction& tx, std::span<const Id> clips, const VideoProps& layout);
// Efeito novo (id novo) na posição `index` da cadeia do clip de vídeo ou
// gerador. kNoId se o clip não for de vídeo.
Id addOfxEffect(Transaction& tx, Id clip, std::size_t index, OfxSlot slot);
// Também apaga as faixas de automação do efeito.
void removeOfxEffect(Transaction& tx, Id clip, Id slot);
void moveOfxEffect(Transaction& tx, Id clip, Id slot, std::size_t newIndex);
// Vale para efeitos, gerador e transição OFX do clip.
void setOfxBypass(Transaction& tx, Id clip, Id slot, bool bypass);
// Contexto geral do efeito e as trilhas das entradas extras (etapa 9).
void setOfxInputs(Transaction& tx, Id clip, Id slot, bool general, std::vector<OfxInput> inputs);
// O efeito roda num processo à parte (etapa 9).
void setOfxIsolated(Transaction& tx, Id clip, Id slot, bool isolated);
void setOfxParam(Transaction& tx, Id clip, Id slot, OfxParamValue value);
// Volta o parâmetro ao padrão do plugin.
void resetOfxParam(Transaction& tx, Id clip, Id slot, const std::string& name);
// Troca a transição de entrada do clip (a OFX ganha id novo). Devolve o id do
// plugin da transição (kNoId se não for OFX).
Id setTransition(Transaction& tx, Id clip, VideoTransition transition);
// Clip gerador numa trilha de vídeo. kNoId se a trilha não for de vídeo.
Id addGeneratorClip(Transaction& tx, Id track, Flicks start, Flicks length, OfxSlot generator);

// Faixas de automação do clip de vídeo (opacidade e parâmetros OFX). Tempo a
// partir de Clip::origin().
Id ensureClipLane(Transaction& tx, Id clip, const AutomationTarget& target);
void setClipLanePoints(Transaction& tx, Id clip, Id lane, std::vector<AutomationPoint> points);
// Off ou Read (as faixas de clip não gravam).
void setClipLaneMode(Transaction& tx, Id clip, Id lane, AutomationMode mode);
void removeClipLane(Transaction& tx, Id clip, Id lane);

// Ordena os clips de uma trilha por início (e id, para empates).
void sortClips(Track& track);

}  // namespace naar::model::edits
