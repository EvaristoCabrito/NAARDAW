#pragma once

// Ações de edição usadas pelos menus, atalhos e menus de contexto. Cada uma é
// uma transação (um passo de desfazer).

#include <filesystem>
#include <string>
#include <vector>

#include "model/project.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui::actions {

// Corta no cursor os clips selecionados que o contêm; sem seleção, os da
// trilha selecionada; sem trilha, todos sob o cursor.
void splitAtCursor(Session& s, EditorState& e);
void deleteSelection(Session& s, EditorState& e);
void copySelection(Session& s, EditorState& e);
// Na trilha selecionada (ou na primeira de áudio), no cursor.
void paste(Session& s, EditorState& e);
void duplicateSelection(Session& s, EditorState& e);
void selectAll(Session& s, EditorState& e);
// Com o editor de notas em foco, apagar e selecionar tudo valem para as notas.
void deleteNotes(Session& s, EditorState& e);
void quantizeNotes(Session& s, EditorState& e, double gridQuarters);
// Clip MIDI vazio de `bars` compassos na trilha (de áudio), a partir do
// compasso que contém `at`. Abre no editor de notas.
model::Id addMidiClip(Session& s, EditorState& e, model::Id track, Flicks at, int bars);
// Ponto de andamento no compasso que contém `at` (ou o ponto que já está lá).
void setTempoAt(Session& s, Flicks at, double bpm, int numerator, int denominator);
void linkSelection(Session& s, EditorState& e);
void unlinkSelection(Session& s, EditorState& e);

model::Id addTrack(Session& s, EditorState& e, model::TrackKind kind);
void deleteSelectedTrack(Session& s, EditorState& e);
void toggleMute(Session& s, model::Id track);
void toggleSolo(Session& s, model::Id track);
// Armar para gravar e monitorar a entrada (trilhas de áudio). Armar uma
// trilha sem entrada escolhe a entrada 1-2.
void toggleArm(Session& s, model::Id track);
void toggleMonitor(Session& s, model::Id track);

// Importa os arquivos um depois do outro na trilha `track` (kNoId: uma trilha
// de áudio nova) a partir de `at`. Devolve os clips novos; erros em *errors.
std::vector<model::Id> importFiles(Session& s, EditorState& e,
                                   const std::vector<std::filesystem::path>& files, model::Id track,
                                   Flicks at, std::string* errors);
// Põe a mídia do projeto na trilha (kNoId: nova) em `at`.
model::Id placeMedia(Session& s, EditorState& e, model::Id media, model::Id track, Flicks at);

// Extensões que a importação aceita (minúsculas, com ponto).
bool isImportable(const std::filesystem::path& file);

}  // namespace naar::ui::actions
