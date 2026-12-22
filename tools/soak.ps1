<#
.SYNOPSIS
  Uso contínuo por horas (etapa 10, critério 3, D-112): plugins.naar e
  video1080.naar do bench, em loop, sem janela, registrando a RAM.

.DESCRIPTION
  Roda o naar.exe --soak-project com os dois projetos, alternando a cada
  -MinutesEach minutos, por -Hours horas, com uma pasta de dados própria. O
  JSON (-Out) é regravado a cada amostra, então dá para acompanhar enquanto
  roda. No fim, confere o critério: nenhuma queda (o processo termina com 0,
  nenhum plugin caiu) e a RAM privada cresce menos de 5%.

.EXAMPLE
  ./tools/soak.ps1 -Exe build/msvc/src/Release/naar.exe -Out docs/medicoes/etapa10-soak.json
#>
param(
  [Parameter(Mandatory = $true)] [string] $Exe,
  [Parameter(Mandatory = $true)] [string] $Out,
  [double] $Hours = 8,
  [double] $MinutesEach = 10,
  [double] $SampleSeconds = 30,
  [string] $BenchDir = ""
)

$ErrorActionPreference = "Stop"
# No Windows PowerShell 5.1, $PSScriptRoot fica vazio nos padrões do param.
if ($BenchDir -eq "") { $BenchDir = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) "..\tests\bench" }
$projects = @("plugins.naar", "video1080.naar") | ForEach-Object { (Resolve-Path (Join-Path $BenchDir $_)).Path }
$outFull = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Out))
$data = Join-Path ([IO.Path]::GetTempPath()) ("naar-soak-" + [Guid]::NewGuid().ToString("N"))
$arguments = @()
foreach ($p in $projects) { $arguments += "--soak-project", "`"$p`"" }
$arguments += "--soak-hours", $Hours, "--soak-minutes", $MinutesEach, "--soak-sample-seconds", $SampleSeconds,
              "--out", "`"$outFull`"", "--data-dir", "`"$data`""
Write-Host "Soak: $Hours h, $MinutesEach min por projeto -> $outFull"
$proc = Start-Process -FilePath (Resolve-Path $Exe).Path -ArgumentList $arguments -PassThru -Wait -WindowStyle Hidden
$report = Get-Content $outFull -Raw -Encoding UTF8 | ConvertFrom-Json
Write-Host ("{0:N2} h, {1} ciclos, {2} quadros ({3} perdidos), quedas de plugin {4}, RAM +{5}% (máx. {6} MB)" -f
  $report.hours_played, $report.cycles, $report.video_presented_frames, $report.video_dropped_frames,
  $report.plugin_crashes, $report.ram_growth_percent, $report.max_private_mb)
# O log fica na pasta de dados temporária (tem caminhos desta máquina).
Write-Host "Log: $(Join-Path $data 'logs\naar.log')"
$ok = $proc.ExitCode -eq 0 -and $report.completed -and $report.plugin_crashes -eq 0 -and $report.ram_growth_percent -lt 5
if (-not $ok) { Write-Host "FALHOU (código $($proc.ExitCode))"; exit 1 }
Write-Host "Passou"
