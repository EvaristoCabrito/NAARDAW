# NAAR

DAW e editor de vídeo leve para Windows. Especificação: [docs/ESPEC.md](docs/ESPEC.md).

## Compilar

Requisitos: Visual Studio 2022 (ou Build Tools) com C++, CMake 3.25+ e vcpkg. O vcpkg que vem com o VS 2022 serve.

```powershell
$env:VCPKG_ROOT = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\vcpkg"
cmake --preset msvc
cmake --build --preset release
ctest --preset release
```

O executável fica em `build/msvc/src/Release/naar.exe`.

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
