# NAAR DAW

NAAR DAW by Unlimited Data Games. DAW e editor de vídeo leve para Windows. Especificação: [docs/ESPEC.md](docs/ESPEC.md).

Versão 1.0.0: as etapas 0 a 10 da especificação. Áudio multipista com plugins VST3, CLAP e LV2 (isolados num processo à parte quando se quer, e os de 32 bits por uma ponte), gravação de áudio e MIDI com a latência compensada, editor de notas, automação e expressão por nota; trilhas de vídeo com decodificação pela GPU, composição, transições, proxies e efeitos OpenFX; exportação para Web (H.264, HEVC), masters (ProRes, DNxHR), WAV, FLAC, MP3 e stems. O uso está no [manual](docs/MANUAL.md).

## Instalar

`naar-1.0.0-instalador.exe` instala só para o usuário, sem administrador, em `%LOCALAPPDATA%\Programs\NAAR`, com o atalho no menu Iniciar e a associação dos arquivos `.naar` (D-109). O instalador publicado está em [Releases](https://github.com/EvaristoCabrito/NAARDAW/releases); o CI o gera e publica a partir da tag `v<versão>`, com o texto de `docs/versoes/<versão>.md`. Para gerar um a partir do build Release, com o [Inno Setup 6](https://jrsoftware.org/isinfo.php) instalado:

```powershell
cmake --build --preset release --target naar_installer
```

Ele fica em `build/msvc/installer`.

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

O build compila também o `naar-plughost32.exe` e o `naar-scan32.exe` (um segundo build x86, chamado pelo principal; D-107) e os põe na subpasta `x86` da pasta do `naar.exe`, com a CRT x86 do Visual C++ (D-111). Um plugin VST3 ou CLAP de 32 bits, em `%CommonProgramFiles(x86)%\VST3` ou `\CLAP`, é lido pelo `naar-scan32.exe` e sempre roda isolado no `naar-plughost32.exe`. Para compilar sem a ponte: `cmake --preset msvc -DNAAR_BRIDGE32=OFF`.

## Plugins LV2

O NAAR lê os pacotes `.lv2` de `%CommonProgramFiles%\LV2` e `%APPDATA%\LV2` (mais as pastas de `lv2Folders` no `settings.json`), pelo lilv, que fica na `naar-lilv.dll` ao lado do `naar.exe` e só carrega quando um plugin LV2 é usado (D-108). A interface própria do plugin abre quando é do tipo Windows (`ui:WindowsUI`). Para os outros, dois cliques no slot do inspetor abrem o editor genérico de parâmetros. Só 64 bits.

## Medir

```powershell
./tools/bench.ps1 -Exe build/msvc/src/Release/naar.exe -Out bench.json
```

Uso contínuo (`plugins.naar` e `video1080.naar` em loop, sem janela, D-112) e a comparação com outros programas instalados (D-113):

```powershell
./tools/soak.ps1 -Exe build/msvc/src/Release/naar.exe -Out soak.json -Hours 8
./tools/comparar.ps1 -Naar build/msvc/src/Release/naar.exe -Out comparacao.json
```

## Conferir o código

Dentro do ambiente do MSVC (Developer PowerShell ou `vcvars64.bat`):

```powershell
cmake --preset tidy
./tools/lint.ps1
```

## Documentos

- [docs/MANUAL.md](docs/MANUAL.md): manual curto de uso
- [docs/DECISOES.md](docs/DECISOES.md): decisões e desvios da especificação
- [docs/MEDICOES.md](docs/MEDICOES.md): medições de desempenho por etapa
- [docs/ROTEIRO_MANUAL.md](docs/ROTEIRO_MANUAL.md): roteiro de teste manual
