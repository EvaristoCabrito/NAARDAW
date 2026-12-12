#pragma once

// Dispositivo de áudio sem hardware: uma thread MMCSS "Pro Audio" chama o
// callback a cada bloco no ritmo do relógio (temporizador de alta resolução),
// como um driver faria, e descarta o som. Para o --bench (seção 12), que mede
// a carga do callback em máquinas sem placa de som (CI) e sem depender do
// mixer do Windows.

#include <memory>

#include "platform/audio_device.h"

namespace naar::platform {

std::unique_ptr<IAudioDevice> createNullAudioDevice();

}  // namespace naar::platform
