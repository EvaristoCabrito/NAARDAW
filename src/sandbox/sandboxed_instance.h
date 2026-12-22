#pragma once

// Plugin isolado em naar-plughost.exe (seção 6, "Isolamento"), atrás da mesma
// IPluginInstance dos plugins no processo.
//
// - process(): copia o bloco para a memória compartilhada, sinaliza "go" e
//   espera "done" por no máximo 2 blocos. Passou disso, o slot toca silêncio
//   sem esperar mais; se o plughost não responder em kHangLimit, o slot é
//   marcado como caído (kCrashHung) e o processo é encerrado em idle().
//   Exportando (ProcessMode::Offline), espera o bloco até kHangLimit.
// - O processo caiu (fechou, exceção não tratada): o slot é marcado com o
//   código de saída. O NAAR não cai.
// - O editor abre como janela própria do plughost, com a janela principal do
//   NAAR como dona (editorInOwnWindow()).

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

#include "plugins/plugin_instance.h"

namespace naar::sandbox {

// Sem resposta do plughost por este tempo, o plugin é dado como travado.
constexpr std::chrono::milliseconds kHangLimit{1000};

// naar-plughost.exe ao lado do executável atual.
std::filesystem::path defaultPlughostExe();

// Ponte de 32 bits (etapa 9): o naar-plughost32.exe da pasta x86 ao lado de um
// naar-plughost.exe (plugins::bridge32Dir, D-111). O protocolo é o mesmo; a memória compartilhada
// tem o mesmo leiaute nas duas arquiteturas (protocol.h).
std::filesystem::path plughost32Beside(const std::filesystem::path& plughostExe);

std::unique_ptr<plugins::IPluginInstance> createSandboxedInstance(
    const plugins::PluginDescription& description, const std::filesystem::path& plughostExe,
    std::string* error);

}  // namespace naar::sandbox
