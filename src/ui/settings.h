#pragma once

// Configurações do programa em %LOCALAPPDATA%\NAAR\settings.json.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "platform/audio_device.h"

namespace naar::ui {

struct Settings {
  static constexpr int kFormatVersion = 1;
  platform::AudioDeviceConfig audio;
  // Pastas extras de VST3, além de %CommonProgramFiles%\VST3.
  std::vector<std::string> extraVst3Folders;
  // Pastas extras de CLAP, além de %CommonProgramFiles%\CLAP e
  // %LOCALAPPDATA%\Programs\Common\CLAP.
  std::vector<std::string> extraClapFolders;
  std::vector<std::string> extraLv2Folders;
  // Entradas MIDI desligadas (ids de platform::listMidiInputs()). As outras
  // abrem com o áudio, inclusive as que forem ligadas depois.
  std::vector<std::string> disabledMidiInputs;
  // Calibração da entrada (D-069): a latência que o relógio não vê, por
  // combinação de saída, entrada, modo e taxa (calibrationKey).
  struct InputCalibration {
    std::string key;
    std::int64_t samples = 0;
  };
  std::vector<InputCalibration> inputCalibrations;
  // Scrub de áudio (seção 10, etapa 6): arrastar o cursor parado toca
  // trechos curtos repetidos.
  bool audioScrub = false;

  const InputCalibration* findCalibration(const std::string& key) const;
  void setCalibration(const std::string& key, std::int64_t samples);
};

// A chave da calibração para esta configuração e taxa.
std::string calibrationKey(const platform::AudioDeviceConfig& config, std::uint32_t sampleRate);

std::string serializeSettings(const Settings& settings);
// Campos ausentes ou inválidos ficam com o valor padrão.
bool parseSettings(std::string_view json, Settings& out);

bool loadSettings(const std::filesystem::path& file, Settings& out);
bool saveSettings(const std::filesystem::path& file, const Settings& settings);

}  // namespace naar::ui
