<#
Etapa 10 (D-109): instala o NAAR em modo silencioso, confere a instalação, abre
um projeto pelo comando da associação do .naar e desinstala, conferindo que
nada ficou para trás. Chamado por installer_test.cmake.

Sai com 0 se passou (ou se pulou: imprime NAAR_SKIP) e 1 na primeira falha.
#>
param(
  [Parameter(Mandatory = $true)] [string] $Setup,
  [Parameter(Mandatory = $true)] [string] $Work,
  [Parameter(Mandatory = $true)] [string] $Project
)

$ErrorActionPreference = "Stop"
$appId = "{BC72DE2B-BA8B-46E0-BEC9-5601D3D24B21}_is1"
$uninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$appId"
$classes = "HKCU:\Software\Classes"
$shortcut = Join-Path ([Environment]::GetFolderPath("Programs")) "NAAR DAW.lnk"
$expectedDir = Join-Path $env:LOCALAPPDATA "Programs\NAAR"

function Fail([string] $message) {
  Write-Host "FALHOU: $message"
  exit 1
}

function Check([bool] $condition, [string] $message) {
  if (-not $condition) { Fail $message }
  Write-Host "ok: $message"
}

# Uma instalação de verdade (ou outro programa com o .naar) fica intocada.
if ((Test-Path $uninstallKey) -or (Test-Path "$classes\.naar") -or (Test-Path "$classes\NAAR.Projeto")) {
  Write-Host "NAAR_SKIP: o NAAR (ou a associação do .naar) já existe neste usuário"
  exit 0
}
if (Test-Path $expectedDir) {
  Write-Host "NAAR_SKIP: $expectedDir já existe"
  exit 0
}

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class NaarShell {
  [DllImport("shlwapi.dll", CharSet = CharSet.Unicode)]
  public static extern int AssocQueryStringW(int flags, int str, string assoc, string extra,
                                             StringBuilder outText, ref uint outLen);
  [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
  public static extern uint ExtractIconExW(string file, int index, IntPtr[] large, IntPtr[] small,
                                           uint count);
  [DllImport("user32.dll")]
  public static extern bool DestroyIcon(IntPtr icon);
  public static string Executable(string ext) {
    uint len = 1024;
    var sb = new StringBuilder((int)len);
    // ASSOCSTR_EXECUTABLE = 2
    int hr = AssocQueryStringW(0, 2, ext, null, sb, ref len);
    return hr == 0 ? sb.ToString() : "";
  }
}
"@

# Nomes das DLLs importadas por um PE (diretório de importação e de carga
# adiada), e a arquitetura dele.
function Get-PeImports([string] $path) {
  $b = [IO.File]::ReadAllBytes($path)
  $pe = [BitConverter]::ToInt32($b, 0x3C)
  $machine = [BitConverter]::ToUInt16($b, $pe + 4)
  $sections = [BitConverter]::ToUInt16($b, $pe + 6)
  $optSize = [BitConverter]::ToUInt16($b, $pe + 20)
  $opt = $pe + 24
  $magic = [BitConverter]::ToUInt16($b, $opt)
  $dirs = if ($magic -eq 0x20B) { $opt + 112 } else { $opt + 96 }
  $secTable = $opt + $optSize
  $toOffset = {
    param([uint32] $rva)
    for ($i = 0; $i -lt $sections; $i++) {
      $s = $secTable + 40 * $i
      $va = [BitConverter]::ToUInt32($b, $s + 12)
      $size = [Math]::Max([BitConverter]::ToUInt32($b, $s + 8), [BitConverter]::ToUInt32($b, $s + 16))
      if ($rva -ge $va -and $rva -lt $va + $size) {
        return [int]($rva - $va + [BitConverter]::ToUInt32($b, $s + 20))
      }
    }
    return -1
  }
  $readName = {
    param([uint32] $rva)
    $o = & $toOffset $rva
    $end = $o
    while ($b[$end] -ne 0) { $end++ }
    return [Text.Encoding]::ASCII.GetString($b, $o, $end - $o)
  }
  $names = @()
  # 1: importação (20 bytes por entrada, nome em +12); 13: carga adiada (32
  # bytes, nome em +4).
  foreach ($d in @(@{ index = 1; size = 20; name = 12 }, @{ index = 13; size = 32; name = 4 })) {
    $rva = [BitConverter]::ToUInt32($b, $dirs + 8 * $d.index)
    if ($rva -eq 0) { continue }
    $o = & $toOffset $rva
    while ($o -ge 0) {
      $nameRva = [BitConverter]::ToUInt32($b, $o + $d.name)
      if ($nameRva -eq 0) { break }
      $names += & $readName $nameRva
      $o += $d.size
    }
  }
  return @{ machine = $machine; imports = $names }
}

# --- Instala ------------------------------------------------------------------
$size = (Get-Item $Setup).Length
Write-Host ("Instalador: {0:N0} bytes" -f $size)
$log = Join-Path $Work "instalacao.log"
$p = Start-Process -FilePath $Setup -ArgumentList "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/LOG=`"$log`"" -PassThru -Wait
Check ($p.ExitCode -eq 0) "instalador terminou com 0 (foi $($p.ExitCode))"

Check (Test-Path $uninstallKey) "registro de desinstalação em HKCU (sem administrador)"
$app = (Get-ItemProperty $uninstallKey).InstallLocation.TrimEnd("\")
Check ($app -ieq $expectedDir) "instalado em %LOCALAPPDATA%\Programs\NAAR ($app)"

foreach ($f in "naar.exe", "naar-scan.exe", "naar-plughost.exe", "naar-ofxhost.exe", "naar-lilv.dll",
                "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll", "MANUAL.md", "unins000.exe",
                "x86\naar-scan32.exe", "x86\naar-plughost32.exe", "x86\msvcp140.dll", "x86\vcruntime140.dll") {
  Check (Test-Path (Join-Path $app $f)) "arquivo $f"
}
$ffmpeg = @(Get-ChildItem $app -Filter "*.dll" | Where-Object Name -match '^(avcodec|avformat|avutil|swresample|swscale)-\d+\.dll$')
Check ($ffmpeg.Count -eq 5) "as 5 DLLs do FFmpeg"
$licenses = @(Get-ChildItem (Join-Path $app "licencas") -Filter "*.txt")
Check ($licenses.Count -ge 5) "licenças das bibliotecas ($($licenses.Count))"
Check ((Test-Path (Join-Path $app "licencas\ffmpeg.txt")) -and (Test-Path (Join-Path $app "licencas\lilv.txt"))) "licenças do FFmpeg e do lilv"

# Atalho no menu Iniciar.
Check (Test-Path $shortcut) "atalho no menu Iniciar"
$lnk = (New-Object -ComObject WScript.Shell).CreateShortcut($shortcut)
Check ($lnk.TargetPath -ieq (Join-Path $app "naar.exe")) "atalho aponta para o naar.exe"

# Associação do .naar.
Check ((Get-ItemProperty "$classes\.naar").'(default)' -eq "NAAR.Projeto") ".naar -> NAAR.Projeto"
$command = (Get-ItemProperty "$classes\NAAR.Projeto\shell\open\command").'(default)'
$exe = Join-Path $app "naar.exe"
Check ($command -eq "`"$exe`" `"%1`"") "comando de abrir: $command"
$icon = (Get-ItemProperty "$classes\NAAR.Projeto\DefaultIcon").'(default)'
Check ($icon -eq "`"$exe`",1") "ícone do projeto: $icon"
Check ([NaarShell]::Executable(".naar") -ieq $exe) "o Windows abre o .naar com o naar.exe instalado"

# Ícones: o do programa (0) e o do projeto (1) dentro do naar.exe.
Check ([NaarShell]::ExtractIconExW($exe, -1, $null, $null, 0) -ge 2) "naar.exe com 2 ícones"
$large = New-Object IntPtr[] 1
$small = New-Object IntPtr[] 1
Check ([NaarShell]::ExtractIconExW($exe, 1, $large, $small, 1) -ge 1 -and $large[0] -ne [IntPtr]::Zero) "ícone do projeto carrega"
[void][NaarShell]::DestroyIcon($large[0])
[void][NaarShell]::DestroyIcon($small[0])

# Dependências: cada DLL importada está na mesma pasta, é do Windows (System32
# ou SysWOW64) ou é um conjunto de API do sistema. A CRT do Visual C++ tem de
# vir da pasta do programa: não pode depender do redistributable instalado.
$crtNames = '^(msvcp140.*|vcruntime140.*|concrt140)\.dll$'
foreach ($dir in @($app, (Join-Path $app "x86"))) {
  $x86 = $dir -like "*\x86"
  $system = if ($x86) { Join-Path $env:windir "SysWOW64" } else { Join-Path $env:windir "System32" }
  foreach ($file in Get-ChildItem $dir -File | Where-Object { $_.Extension -in ".exe", ".dll" }) {
    $pe = Get-PeImports $file.FullName
    $machineOk = if ($x86) { $pe.machine -eq 0x14C } else { $pe.machine -eq 0x8664 }
    if ($file.Name -ne "unins000.exe") {
      Check $machineOk "$($file.Name): arquitetura $(if ($x86) { 'x86' } else { 'x64' })"
    }
    foreach ($dll in $pe.imports) {
      if ($dll -match '^(api|ext)-ms-') { continue }
      $local = Test-Path (Join-Path $dir $dll)
      if (-not $local) {
        if ($dll -match $crtNames) { Fail "$($file.Name) importa $dll, que não está ao lado dele" }
        if (-not (Test-Path (Join-Path $system $dll))) { Fail "$($file.Name) importa $dll, que não existe" }
      }
    }
  }
}
Write-Host "ok: dependências na pasta do programa ou do Windows"

# A ponte de 32 bits carrega a CRT x86 da própria pasta: sem argumentos, o
# naar-scan32.exe termina normalmente (sem DLL faltando: 0xC0000135, ou de
# outra arquitetura: 0xC000007B).
$scan32 = Start-Process -FilePath (Join-Path $app "x86\naar-scan32.exe") -PassThru -Wait -WindowStyle Hidden
$code = $scan32.ExitCode
Check ($code -ne -1073741515 -and $code -ne -1073741701) ("naar-scan32.exe roda (código {0})" -f $code)

# Abre um projeto pelo comando da associação, com a medição de abertura (que
# fecha sozinha no primeiro quadro) e uma pasta de dados do teste.
$data = Join-Path $Work "dados"
$out = Join-Path $Work "abertura.json"
Check ($command -match '^"([^"]+)" "%1"$') "comando no formato `"exe`" `"%1`""
$run = Start-Process -FilePath $Matches[1] -ArgumentList "`"$Project`"", "--measure-startup", "--out", "`"$out`"", "--data-dir", "`"$data`"" -PassThru
if (-not $run.WaitForExit(60000)) { $run.Kill(); Fail "naar.exe instalado não fechou em 60 s" }
Check ($run.ExitCode -eq 0) "naar.exe instalado abriu e fechou com 0 (foi $($run.ExitCode))"
Check (Test-Path $out) "medição de abertura gravada"
$naarLog = Get-Content (Join-Path $data "logs\naar.log") -Raw -Encoding UTF8
$projectName = Split-Path -Leaf $Project
Check ($naarLog.Contains("Projeto aberto:") -and $naarLog.Contains($projectName)) "o projeto do Explorer abriu ($projectName)"

# --- Desinstala ----------------------------------------------------------------
$uninstaller = Join-Path $app "unins000.exe"
$u = Start-Process -FilePath $uninstaller -ArgumentList "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART" -PassThru -Wait
Check ($u.ExitCode -eq 0) "desinstalador terminou com 0"
# O desinstalador se copia para a pasta temporária e termina lá: espera.
$deadline = (Get-Date).AddSeconds(60)
while (((Test-Path $app) -or (Test-Path $uninstallKey)) -and (Get-Date) -lt $deadline) {
  Start-Sleep -Milliseconds 250
}
Check (-not (Test-Path $app)) "pasta do programa removida"
Check (-not (Test-Path $uninstallKey)) "registro de desinstalação removido"
Check (-not (Test-Path $shortcut)) "atalho removido"
Check (-not (Test-Path "$classes\.naar")) "associação .naar removida"
Check (-not (Test-Path "$classes\NAAR.Projeto")) "NAAR.Projeto removido"
# Sem programa, o Windows responde com o "Abrir com" (OpenWith.exe).
$after = [NaarShell]::Executable(".naar")
Check ($after -notlike "*\naar.exe") "o Windows não abre mais o .naar com o NAAR ($after)"
$left = @(Get-ChildItem (Join-Path $env:LOCALAPPDATA "Programs"), $env:APPDATA, ([Environment]::GetFolderPath("Programs")) -ErrorAction SilentlyContinue | Where-Object Name -like "NAAR*")
Check ($left.Count -eq 0) "nada do NAAR fora de %LOCALAPPDATA%\NAAR ($($left.FullName -join ', '))"
exit 0
