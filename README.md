# NAAR DAW

NAAR DAW by Unlimited Data Games. DAW e editor de vídeo leve para Windows. Especificação: [docs/ESPEC.md](docs/ESPEC.md).

Versão 0.1.0: etapas 0 a 4 da especificação (fundação; áudio e VST3; timeline de áudio e mixer; dispositivos e MIDI externo; CLAP e isolamento de plugins). Depois dela, a etapa 5: gravação de áudio com a latência compensada, clips MIDI com editor de notas, gravação de MIDI e de automação, andamento editável e metrônomo. E a etapa 6: trilhas de vídeo com decodificação pela GPU (D3D11VA, com software quando não há), cache de quadros, miniaturas, clips de vídeo e áudio vinculados, preview com seletor de qualidade, imagem presa ao som e scrub de áudio opcional. E a etapa 7: exportação offline (Web H.264 e HEVC pelo codificador da GPU, masters ProRes e DNxHR, WAV, FLAC, MP3 e stems), pela janela (Ctrl+E) ou pela linha de comando. E a etapa 8: composição das trilhas de vídeo (posição, escala, rotação, recorte, opacidade e as misturas normal, somar, multiplicar e tela), dissolver e fade para preto, proxies em segundo plano e um host OpenFX (filtros, geradores e transições, com os parâmetros automatizáveis). E a etapa 9: efeitos OFX por OpenGL, no contexto geral (com entradas de outras trilhas), com overlays no preview e isolados no `naar-ofxhost.exe`; expressão por nota (Note Expression do VST3, expressões e modulação polifônica do CLAP, gravação MPE); a ponte para plugins VST3 e CLAP de 32 bits; e plugins LV2, pelo lilv.

## Compilar

Requisitos: Visual Studio 2022 (ou Build Tools) com C++, CMake 3.25+ e vcpkg. O vcpkg que vem com o VS 2022 serve.

```powershell
$env:VCPKG_ROOT = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\vcpkg"
cmake --preset msvc
cmake --build --preset release
ctest --preset release
```

O executável fica em `build/msvc/src/Release/naar.exe`.

## Exportar sem janela

```powershell
build/msvc/src/Release/naar.exe --export projeto.naar --preset web-h264 --out video.mp4
```

Predefinições: `web-h264`, `web-hevc`, `master-prores`, `master-dnxhr`, `wav`, `flac`, `mp3`, `stems`. As opções e os códigos de saída estão no D-090 ([docs/DECISOES.md](docs/DECISOES.md)). Para medir a sincronia de um arquivo exportado com o flash+bip do `naar-gen-media`:

```powershell
python tools/check_sync.py video.mp4
```

## Plugins OpenFX

O NAAR procura bundles `.ofx.bundle` em `%CommonProgramFiles%\OFX\Plugins` e nas pastas de `OFX_PLUGIN_PATH`. Para baixar os exemplos do SDK do OpenFX e o openfx-misc numa pasta de teste (`%LOCALAPPDATA%\NAAR\OFX-teste`), que o teste `ofx` lê pelo `NAAR_THIRD_PARTY_OFX`:

```powershell
./tools/install_test_plugins.ps1 -Install -Ofx
$env:NAAR_THIRD_PARTY_OFX = "$env:LOCALAPPDATA\NAAR\OFX-teste"
```

## Plugins de 32 bits

O build compila também o `naar-plughost32.exe` e o `naar-scan32.exe` (um segundo build x86, chamado pelo principal; D-107) e os põe ao lado do `naar.exe`. Um plugin VST3 ou CLAP de 32 bits, em `%CommonProgramFiles(x86)%\VST3` ou `\CLAP`, é lido pelo `naar-scan32.exe` e sempre roda isolado no `naar-plughost32.exe`. Para compilar sem a ponte: `cmake --preset msvc -DNAAR_BRIDGE32=OFF`.

## Plugins LV2

O NAAR lê os pacotes `.lv2` de `%CommonProgramFiles%\LV2` e `%APPDATA%\LV2` (mais as pastas de `lv2Folders` no `settings.json`), pelo lilv, que fica na `naar-lilv.dll` ao lado do `naar.exe` e só carrega quando um plugin LV2 é usado (D-108). A interface própria do plugin abre quando é do tipo Windows (`ui:WindowsUI`). Para os outros, dois cliques no slot do inspetor abrem o editor genérico de parâmetros. Só 64 bits.

## Medir

```powershell
./tools/bench.ps1 -Exe build/msvc/src/Release/naar.exe -Out bench.json
```

## Conferir o código

Dentro do ambiente do MSVC (Developer PowerShell ou `vcvars64.bat`):

```powershell
cmake --preset tidy
./tools/lint.ps1
```

## Documentos

- [docs/DECISOES.md](docs/DECISOES.md): decisões e desvios da especificação
- [docs/MEDICOES.md](docs/MEDICOES.md): medições de desempenho por etapa
- [docs/ROTEIRO_MANUAL.md](docs/ROTEIRO_MANUAL.md): roteiro de teste manual
