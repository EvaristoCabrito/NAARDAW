<#
.SYNOPSIS
  Confere o formato (clang-format) e roda o clang-tidy (seção 13).
  Precisa de build/tidy/compile_commands.json: cmake --preset tidy, dentro do
  ambiente do MSVC (vcvars64).
#>
param([switch] $Fix)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

function Find-Tool([string] $name) {
  $cmd = Get-Command $name -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }
  $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
  if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -property installationPath
    $candidate = Join-Path $vs "VC\Tools\Llvm\x64\bin\$name.exe"
    if (Test-Path $candidate) { return $candidate }
  }
  throw "$name não encontrado"
}

$clangFormat = Find-Tool "clang-format"
$clangTidy = Find-Tool "clang-tidy"
$files = Get-ChildItem (Join-Path $root "src"), (Join-Path $root "tests") -Recurse -Include *.h, *.cpp |
  ForEach-Object FullName
$failed = $false

if ($Fix) {
  & $clangFormat -i $files
} else {
  & $clangFormat --dry-run --Werror $files
  if ($LASTEXITCODE -ne 0) { Write-Host "clang-format: arquivos fora do padrão" -ForegroundColor Red; $failed = $true }
}

$db = Join-Path $root "build\tidy"
if (-not (Test-Path (Join-Path $db "compile_commands.json"))) {
  throw "Falta build/tidy/compile_commands.json (cmake --preset tidy)"
}
$cpp = $files | Where-Object { $_ -like "*.cpp" }
# O clang-tidy escreve o progresso em stderr; não é erro.
$ErrorActionPreference = "Continue"
$out = & $clangTidy -p $db --quiet --warnings-as-errors="*" --extra-arg=-Wno-unused-command-line-argument $cpp 2>&1
$problems = $out | Select-String -Pattern "(warning|error):"
if ($LASTEXITCODE -ne 0 -or $problems) {
  $problems | ForEach-Object { Write-Host $_ }
  Write-Host "clang-tidy: problemas encontrados" -ForegroundColor Red
  $failed = $true
}

if ($failed) { exit 1 }
Write-Host "lint ok"
