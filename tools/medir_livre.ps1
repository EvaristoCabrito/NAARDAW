<#
.SYNOPSIS
  Critério 2 da etapa 3 com a máquina livre (D-060): espera o processador da
  máquina ficar abaixo de -IdleBelow% por -IdleMinutes minutos seguidos e
  então mede o plugins.naar tocando por -Seconds segundos (Kernel Streaming a
  64 amostras, janela minimizada). Se outros programas ocuparem a máquina
  durante a medição (média acima de -MaxLoadDuring%), a rodada não vale e ele
  espera de novo. Para quando tiver uma rodada válida ou no prazo.

  Enquanto mede, o Kernel Streaming segura a saída de som: nenhum outro
  programa toca som nesses minutos. Com algum programa com som aberto, o pino
  fica ocupado e ele tenta de novo depois.

.EXAMPLE
  ./tools/medir_livre.ps1 -Exe build/msvc/src/Release/naar.exe -Out criterio2.json
#>
param(
  [Parameter(Mandatory = $true)] [string] $Exe,
  [Parameter(Mandatory = $true)] [string] $Out,
  [string] $Project = "",
  [string] $Plugin = "",
  [string] $Api = "ks",
  [int] $Block = 64,
  [int] $Seconds = 600,
  [double] $IdleBelow = 15,
  [int] $IdleMinutes = 3,
  [double] $MaxLoadDuring = 25,
  [double] $DeadlineHours = 12
)

$ErrorActionPreference = "Stop"
$Exe = (Resolve-Path $Exe).Path
$root = Split-Path -Parent $PSScriptRoot
if ($Project -eq "") { $Project = Join-Path $root "tests\bench\plugins.naar" }
if (-not (Test-Path $Project)) { throw "Falta $Project (naar-gen-media plugins, D-057)" }
$Project = (Resolve-Path $Project).Path
if ($Plugin -eq "") {
  $Plugin = Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $Exe))) "tests\plugins\vst3\Release\naar-params.vst3"
}

function Get-MachineLoad { [double](Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average }

$work = Join-Path ([IO.Path]::GetTempPath()) ("naar-livre-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $work | Out-Null
$deadline = (Get-Date).AddHours($DeadlineHours)
$attempts = @()
$valid = $null
$window = [Math]::Max(1, [int]($IdleMinutes * 60 / 10))

while ((Get-Date) -lt $deadline -and $null -eq $valid) {
  # Espera a máquina livre: as últimas amostras (uma a cada 10 s) abaixo do limite.
  $samples = New-Object System.Collections.Generic.List[double]
  Write-Host "$(Get-Date -Format HH:mm) esperando a máquina abaixo de $IdleBelow% por $IdleMinutes min"
  while ((Get-Date) -lt $deadline) {
    $samples.Add((Get-MachineLoad))
    if ($samples.Count -gt $window) { $samples.RemoveAt(0) }
    if ($samples.Count -eq $window -and ($samples | Measure-Object -Maximum).Maximum -lt $IdleBelow) { break }
    Start-Sleep -Seconds 10
  }
  if ((Get-Date) -ge $deadline) { break }

  $n = $attempts.Count + 1
  $json = Join-Path $work "medicao-$n.json"
  Write-Host "$(Get-Date -Format HH:mm) rodada ${n}: $Api a $Block amostras por $Seconds s"
  $naarArgs = @("--measure-audio", "$Seconds", "--audio-api", $Api, "--audio-mode", "exclusive",
    "--audio-block", "$Block", "--out", "`"$json`"", "--data-dir", "`"$(Join-Path $work "dados-$n")`"")
  if (Test-Path $Plugin) { $naarArgs += @("--audio-plugin", "`"$Plugin`"") }
  $naarArgs += "`"$Project`""
  $p = Start-Process -FilePath $Exe -ArgumentList $naarArgs -PassThru
  $loads = New-Object System.Collections.Generic.List[double]
  while (-not $p.HasExited) {
    $loads.Add((Get-MachineLoad))
    Start-Sleep -Seconds 10
  }
  $m = if (Test-Path $json) { Get-Content $json -Raw -Encoding UTF8 | ConvertFrom-Json } else { $null }
  $avg = if ($loads.Count) { [math]::Round(($loads | Measure-Object -Average).Average, 1) } else { 0 }
  $max = if ($loads.Count) { ($loads | Measure-Object -Maximum).Maximum } else { 0 }
  $a = [ordered]@{
    start             = (Get-Date).AddSeconds(-$Seconds).ToString("yyyy-MM-ddTHH:mm:ssK")
    exit              = $p.ExitCode
    running           = [bool]($m -and $m.audio_running)
    completed         = [bool]($m -and $m.audio_completed)
    error             = if ($m) { $m.audio_error } else { "sem medição" }
    machine_load_avg  = $avg
    machine_load_max  = $max
    measurement       = $m
  }
  $attempts += [pscustomobject]$a
  if (-not $a.running) {
    Write-Host "  não abriu: $($a.error); tenta de novo mais tarde"
    Start-Sleep -Seconds 300
  } elseif (-not $a.completed) {
    Write-Host "  interrompida (janela fechada?)"
  } elseif ($avg -gt $MaxLoadDuring) {
    Write-Host "  não vale: a máquina ficou em $avg% em média durante a medição"
  } else {
    $valid = $a
    Write-Host "  válida: $($m.audio_callbacks) chamadas, $($m.audio_underruns) falhas, $($m.audio_overloads) sobrecargas; máquina $avg% (pico $max%)"
  }
}

[ordered]@{
  date       = (Get-Date).ToString("yyyy-MM-ddTHH:mm:ssK")
  api        = $Api
  block      = $Block
  seconds    = $Seconds
  valid      = $null -ne $valid
  underruns  = if ($valid) { [int]$valid.measurement.audio_underruns } else { $null }
  attempts   = $attempts
} | ConvertTo-Json -Depth 6 | Set-Content -Encoding utf8 $Out
Remove-Item -Recurse -Force $work
if ($null -eq $valid) {
  Write-Host "Sem rodada válida até o prazo" -ForegroundColor Red
  exit 1
}
if ([int]$valid.measurement.audio_underruns -ne 0) { exit 2 }
exit 0
