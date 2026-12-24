<#
.SYNOPSIS
  Benchmark do NAAR (seção 12 da espec). Mede abertura, CPU parado, RAM,
  tamanho dos binários e os projetos de tests/bench tocando por 30 s
  (naar.exe --bench), compara com um resultado anterior e confere as metas.
  A mídia do audio32.naar (32 pistas estéreo, cerca de 1,8 GB com 5 min) é
  gerada pelo naar-gen-media na primeira vez. O plugins.naar (64 efeitos VST3
  desta máquina, D-057) entra quando existe: gere com
  naar-gen-media plugins tests/bench --vst3 <pasta dos plugins>.
  Os vídeos do video1080.naar e do video4k.naar (etapa 6) também são gerados
  na primeira vez; os dois tocam com o vídeo pedido 60 vezes por segundo num
  dispositivo D3D11 sem janela (o 4K a 1/2 de qualidade). Desde a etapa 8, o
  video1080.naar tem três trilhas sobrepostas, as duas de cima com opacidade
  0,6 (seção 12); sem a terceira cópia do vídeo, os dois são regerados.
  Exportação (etapa 7): o audio32.naar em WAV e o export.naar (2 min de
  1080p60, gerado na primeira vez) em Web H.264, em x tempo real. A meta de
  3x vale com NVENC; sem codificador H.264, o export.naar é pulado.

.EXAMPLE
  ./tools/bench.ps1 -Exe build/msvc/src/Release/naar.exe -Out bench.json
  ./tools/bench.ps1 -Exe ... -Out bench.json -Baseline bench-main.json
#>
param(
  [Parameter(Mandatory = $true)] [string] $Exe,
  [Parameter(Mandatory = $true)] [string] $Out,
  [string] $Baseline = "",
  [int] $StartupRuns = 10,
  [int] $IdleSeconds = 60,
  # Metas: Etapa 0 "janela abre em menos de 0,3 s"; seção 1 "abertura até a
  # janela utilizável menor que 1 s"; Etapa 0 "CPU parado menor que 0,1%".
  [double] $WindowBudgetMs = 300,
  [double] $UsableBudgetMs = 1000,
  [double] $IdleCpuBudgetPercent = 0.1,
  # Projetos de benchmark (seção 12). Sem -GenExe, usa o que já está em BenchDir.
  [string] $GenExe = "",
  [string] $BenchDir = "",
  [int] $BenchSeconds = 30,
  [int] $BenchMinutes = 5,
  # Etapa 2: "audio32.naar toca com carga do callback < 10% em bloco 128".
  [double] $CallbackLoadBudgetPercent = 10,
  # Etapa 6: CPU tocando vídeo pela GPU < 10% numa máquina de 6 núcleos.
  [double] $VideoCpuBudgetPercent6 = 10,
  # Etapa 7: export.naar em Web H.264 a 3x o tempo real ou mais com NVENC.
  [double] $ExportSpeedBudgetX = 3,
  # Seção 12: naar.exe < 8 MB; DLLs do FFmpeg < 25 MB.
  [double] $ExeBudgetMb = 8,
  [double] $FfmpegBudgetMb = 25
)

$ErrorActionPreference = "Stop"
$Exe = (Resolve-Path $Exe).Path
$work = Join-Path ([IO.Path]::GetTempPath()) ("naar-bench-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $work | Out-Null
$dataDir = Join-Path $work "dados"

function Invoke-Naar([string[]] $arguments, [int] $timeoutSeconds) {
  $p = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru
  if (-not $p.WaitForExit($timeoutSeconds * 1000)) {
    try { $p.Kill() } catch { }  # pode já estar terminando
    throw "naar.exe não terminou em $timeoutSeconds s: $($arguments -join ' ')"
  }
  if ($p.ExitCode -ne 0) { throw "naar.exe terminou com $($p.ExitCode): $($arguments -join ' ')" }
}

function Get-Median([double[]] $values) {
  $sorted = $values | Sort-Object
  $n = $sorted.Count
  if ($n % 2 -eq 1) { return [double]$sorted[($n - 1) / 2] }
  return ([double]$sorted[$n / 2 - 1] + [double]$sorted[$n / 2]) / 2
}

# --- Abertura: a primeira execução aquece o cache de disco e é descartada ---
Write-Host "Abertura: $StartupRuns execuções (mais 1 de aquecimento)"
$startup = @()
$shown = @()
$startupRam = @()
$gpu = ""
for ($i = 0; $i -le $StartupRuns; $i++) {
  $json = Join-Path $work "startup-$i.json"
  # A primeira (aquecimento) faz a primeira varredura de plugins, e o NAAR
  # espera ela acabar para fechar: um plugin que trava leva até 15 s.
  Invoke-Naar @("--measure-startup", "--out", "`"$json`"", "--data-dir", "`"$dataDir`"") $(if ($i -eq 0) { 120 } else { 30 })
  $m = Get-Content $json -Raw | ConvertFrom-Json
  if ($i -gt 0) {
    $startup += [double]$m.startup_ms
    $shown += [double]$m.window_shown_ms
    $startupRam += [double]$m.working_set_mb
  }
  $gpu = $m.gpu
}

# --- CPU parado ---
Write-Host "CPU parado: $IdleSeconds s"
$idleJson = Join-Path $work "idle.json"
Invoke-Naar @("--measure-idle", "$IdleSeconds", "--out", "`"$idleJson`"", "--data-dir", "`"$dataDir`"") ($IdleSeconds + 60)
$idle = Get-Content $idleJson -Raw | ConvertFrom-Json

# --- Projetos de benchmark: 30 s tocando com o dispositivo nulo ---
if ($BenchDir -eq "") { $BenchDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\bench" }
if ($GenExe -ne "" -and -not (Test-Path (Join-Path $BenchDir "media\pista32.wav"))) {
  Write-Host "Gerando a mídia do audio32.naar ($BenchMinutes min por pista)"
  & (Resolve-Path $GenExe).Path bench $BenchDir --minutos $BenchMinutes --trilhas 32 | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "naar-gen-media terminou com $LASTEXITCODE" }
}
# video1080_3.mp4: a terceira camada do video1080.naar (etapa 8).
if ($GenExe -ne "" -and -not (Test-Path (Join-Path $BenchDir "media\video1080_3.mp4"))) {
  Write-Host "Gerando os vídeos do video1080.naar e do video4k.naar"
  & (Resolve-Path $GenExe).Path video-bench $BenchDir --segundos ($BenchSeconds + 10) | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "naar-gen-media terminou com $LASTEXITCODE" }
}
$projects = [ordered]@{}
$quality = @{ video4k = 1 }
foreach ($name in "vazio", "audio32", "plugins", "video1080", "video4k") {
  $project = Join-Path $BenchDir "$name.naar"
  if ($name -eq "plugins" -and -not (Test-Path $project)) {
    Write-Host "Sem plugins.naar: pulado (aponta para plugins desta máquina, fora do git)"
    continue
  }
  if (-not (Test-Path $project)) { throw "Falta $project (rode com -GenExe)" }
  Write-Host "Bench $name.naar: $BenchSeconds s, bloco 128"
  $json = Join-Path $work "bench-$name.json"
  $q = if ($quality.ContainsKey($name)) { $quality[$name] } else { 0 }
  Invoke-Naar @("--bench", "`"$project`"", "--seconds", "$BenchSeconds", "--block", "128",
    "--quality", "$q", "--out", "`"$json`"", "--data-dir", "`"$dataDir`"") ($BenchSeconds + 60)
  $projects[$name] = Get-Content $json -Raw | ConvertFrom-Json
}

# --- Exportação (etapa 7) ---
if ($GenExe -ne "" -and -not (Test-Path (Join-Path $BenchDir "export.naar"))) {
  Write-Host "Gerando o export.naar"
  & (Resolve-Path $GenExe).Path exportacao $BenchDir | Out-Null
}
$exports = [ordered]@{}
foreach ($e in @(@{ name = "audio32"; preset = "wav"; ext = "wav" },
                 @{ name = "export"; preset = "web-h264"; ext = "mp4" })) {
  $project = Join-Path $BenchDir "$($e.name).naar"
  if (-not (Test-Path $project)) { throw "Falta $project (rode com -GenExe)" }
  Write-Host "Exportação $($e.name).naar: $($e.preset)"
  $json = Join-Path $work "export-$($e.name).json"
  $exported = Join-Path $work "export-$($e.name).$($e.ext)"
  $p = Start-Process -FilePath $Exe -PassThru -WindowStyle Hidden -ArgumentList @(
    "--export", "`"$project`"", "--preset", $e.preset, "--out", "`"$exported`"",
    "--report", "`"$json`"", "--data-dir", "`"$dataDir`"")
  if (-not $p.WaitForExit(900 * 1000)) { $p.Kill(); throw "naar.exe --export não terminou em 900 s" }
  if ($p.ExitCode -eq 6) {
    Write-Host "Sem codificador para $($e.preset) nesta máquina: pulado"
    continue
  }
  if ($p.ExitCode -ne 0) { throw "naar.exe --export $($e.name) terminou com $($p.ExitCode)" }
  $exports[$e.name] = Get-Content $json -Raw | ConvertFrom-Json
  Remove-Item -Force $exported -ErrorAction SilentlyContinue
}

$exeDir = Split-Path -Parent $Exe
$ffmpegDlls = Get-ChildItem (Join-Path $exeDir "*.dll") -File |
  Where-Object { $_.Name -match '^(avcodec|avformat|avutil|swresample|swscale)-\d+\.dll$' }
if (-not $ffmpegDlls) { throw "DLLs do FFmpeg não encontradas ao lado de $Exe" }
$ffmpegBytes = ($ffmpegDlls | Measure-Object Length -Sum).Sum
# O lilv do host LV2 (etapa 9, D-108), carregado só quando um plugin LV2 é usado.
$lilvDll = Join-Path $exeDir "naar-lilv.dll"
$lilvBytes = if (Test-Path $lilvDll) { (Get-Item $lilvDll).Length } else { 0 }

$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
$os = Get-CimInstance Win32_OperatingSystem
$result = [ordered]@{
  date                      = (Get-Date).ToString("yyyy-MM-ddTHH:mm:ssK")
  machine_cpu               = $cpu.Name.Trim()
  machine_gpu               = $gpu
  machine_os                = "$($os.Caption) $($os.Version)"
  window_shown_ms_median    = [math]::Round((Get-Median $shown), 1)
  window_shown_ms_max       = [math]::Round(($shown | Measure-Object -Maximum).Maximum, 1)
  startup_ms_median         = [math]::Round((Get-Median $startup), 1)
  startup_ms_max            = [math]::Round(($startup | Measure-Object -Maximum).Maximum, 1)
  startup_ms_min            = [math]::Round(($startup | Measure-Object -Minimum).Minimum, 1)
  ram_working_set_mb        = [math]::Round((Get-Median $startupRam), 1)
  idle_seconds              = [math]::Round([double]$idle.idle_seconds, 1)
  idle_cpu_percent_machine  = [math]::Round([double]$idle.idle_cpu_percent_machine, 4)
  idle_cpu_percent_one_core = [math]::Round([double]$idle.idle_cpu_percent_one_core, 4)
  idle_frames_drawn         = [int]$idle.idle_frames_drawn
  idle_ui_wakeups           = [int]$idle.idle_ui_wakeups
  idle_ram_working_set_mb   = [math]::Round([double]$idle.working_set_mb, 1)
  idle_ram_private_mb       = [math]::Round([double]$idle.private_mb, 1)
  naar_exe_bytes            = (Get-Item $Exe).Length
  ffmpeg_dll_bytes          = [long]$ffmpegBytes
  lilv_dll_bytes            = [long]$lilvBytes
}
foreach ($name in $projects.Keys) {
  $b = $projects[$name]
  $result["${name}_load_p50_percent"] = [double]$b.callback_load_p50_percent
  $result["${name}_load_p99_percent"] = [double]$b.callback_load_p99_percent
  $result["${name}_load_max_percent"] = [math]::Round([double]$b.callback_load_max_percent, 1)
  $result["${name}_late_blocks"] = [int]$b.late_blocks
  $result["${name}_disk_underruns"] = [int]$b.disk_underruns
  $result["${name}_cpu_percent_one_core"] = [math]::Round([double]$b.process_cpu_percent_one_core, 2)
  $result["${name}_ram_private_mb"] = [math]::Round([double]$b.private_mb, 1)
  $result["${name}_load_ms"] = [math]::Round([double]$b.project_load_ms, 2)
  if ($null -ne $b.video_presented_frames) {
    $result["${name}_video_presented_frames"] = [int]$b.video_presented_frames
    $result["${name}_video_dropped_frames"] = [int]$b.video_dropped_frames
    $result["${name}_video_skipped_frames"] = [int]$b.video_skipped_frames
    $result["${name}_video_hardware_decoders"] = [int]$b.video_hardware_decoders
    $result["${name}_video_cache_mb"] = [math]::Round([double]$b.video_cache_mb, 1)
    $result["${name}_cpu_percent_6_cores"] = [math]::Round([double]$b.process_cpu_percent_6_cores, 2)
  }
}
foreach ($name in $exports.Keys) {
  $x = $exports[$name]
  $result["${name}_export_seconds"] = [math]::Round([double]$x.export_seconds, 2)
  $result["${name}_export_speed_x"] = [math]::Round([double]$x.speed_x_realtime, 2)
  if ($x.video_encoder -ne "") { $result["${name}_export_encoder"] = $x.video_encoder }
}
$result | ConvertTo-Json | Set-Content -Encoding utf8 $Out
$result.GetEnumerator() | ForEach-Object { "{0,-28} {1}" -f $_.Key, $_.Value } | Write-Host
Remove-Item -Recurse -Force $work

$failed = $false

# --- Metas da etapa ---
if ($result.window_shown_ms_median -ge $WindowBudgetMs) {
  Write-Host "META: janela visível em $($result.window_shown_ms_median) ms >= $WindowBudgetMs ms" -ForegroundColor Red
  $failed = $true
}
if ($result.startup_ms_median -ge $UsableBudgetMs) {
  Write-Host "META: janela utilizável em $($result.startup_ms_median) ms >= $UsableBudgetMs ms" -ForegroundColor Red
  $failed = $true
}
if ($result.idle_cpu_percent_machine -ge $IdleCpuBudgetPercent) {
  Write-Host "META: CPU parado $($result.idle_cpu_percent_machine)% >= $IdleCpuBudgetPercent%" -ForegroundColor Red
  $failed = $true
}
if ($result.audio32_load_p99_percent -ge $CallbackLoadBudgetPercent) {
  Write-Host "META: audio32 com carga p99 $($result.audio32_load_p99_percent)% >= $CallbackLoadBudgetPercent%" -ForegroundColor Red
  $failed = $true
}
foreach ($name in $projects.Keys) {
  if ($result["${name}_late_blocks"] -ne 0 -or $result["${name}_disk_underruns"] -ne 0) {
    Write-Host "META: $name com blocos atrasados ou falta de disco" -ForegroundColor Red
    $failed = $true
  }
}
# Etapa 6: quadros perdidos e CPU só contam com a decodificação pela GPU (o
# runner do CI não tem: WARP e software; D-080).
foreach ($name in "video1080", "video4k") {
  if ($null -eq $result["${name}_video_presented_frames"]) { continue }
  if ($result["${name}_video_hardware_decoders"] -eq 0) {
    Write-Host "$name sem decodificação pela GPU: metas de vídeo não conferidas"
    continue
  }
  if ($result["${name}_video_dropped_frames"] -ne 0) {
    Write-Host "META: $name perdeu $($result["${name}_video_dropped_frames"]) quadro(s)" -ForegroundColor Red
    $failed = $true
  }
  # Pulado: no cache, mas nenhum vsync o mostrou. Um por rodada é o batimento
  # entre o relógio do dispositivo de áudio e o do monitor (D-079).
  if ($result["${name}_video_skipped_frames"] -gt 1) {
    Write-Host "META: $name pulou $($result["${name}_video_skipped_frames"]) quadro(s)" -ForegroundColor Red
    $failed = $true
  }
}
if ($null -ne $result["video1080_cpu_percent_6_cores"] -and $result["video1080_video_hardware_decoders"] -gt 0 -and
    $result["video1080_cpu_percent_6_cores"] -ge $VideoCpuBudgetPercent6) {
  Write-Host "META: video1080 com CPU $($result.video1080_cpu_percent_6_cores)% de 6 núcleos >= $VideoCpuBudgetPercent6%" -ForegroundColor Red
  $failed = $true
}
if ($result.export_export_encoder -eq "h264_nvenc" -and $result.export_export_speed_x -lt $ExportSpeedBudgetX) {
  Write-Host "META: export.naar a $($result.export_export_speed_x)x o tempo real < ${ExportSpeedBudgetX}x" -ForegroundColor Red
  $failed = $true
}
if ($result.naar_exe_bytes -ge $ExeBudgetMb * 1MB) {
  Write-Host "META: naar.exe com $($result.naar_exe_bytes) bytes >= $ExeBudgetMb MB" -ForegroundColor Red
  $failed = $true
}
if ($result.ffmpeg_dll_bytes -ge $FfmpegBudgetMb * 1MB) {
  Write-Host "META: DLLs do FFmpeg com $($result.ffmpeg_dll_bytes) bytes >= $FfmpegBudgetMb MB" -ForegroundColor Red
  $failed = $true
}

# --- Comparação: piora acima de 10% bloqueia (seção 12) ---
# Pisos de ruído: diferenças menores que estas não contam como piora.
# Só os tamanhos se comparam entre processadores diferentes: o resto mede a
# máquina tanto quanto o código (D-114).
$metrics = @(
  @{ name = "window_shown_ms_median"; floor = 10 },
  @{ name = "startup_ms_median"; floor = 10 },
  @{ name = "ram_working_set_mb"; floor = 2 },
  @{ name = "idle_cpu_percent_machine"; floor = 0.01 },
  @{ name = "idle_ram_private_mb"; floor = 2 },
  @{ name = "naar_exe_bytes"; floor = 16384 },
  @{ name = "ffmpeg_dll_bytes"; floor = 16384 },
  @{ name = "lilv_dll_bytes"; floor = 16384 },
  @{ name = "audio32_load_p99_percent"; floor = 1 },
  @{ name = "audio32_cpu_percent_one_core"; floor = 2 },
  @{ name = "audio32_ram_private_mb"; floor = 2 },
  @{ name = "vazio_load_p99_percent"; floor = 1 },
  @{ name = "plugins_load_p99_percent"; floor = 1 },
  @{ name = "video1080_cpu_percent_6_cores"; floor = 1 },
  @{ name = "video4k_cpu_percent_6_cores"; floor = 1 },
  @{ name = "audio32_export_seconds"; floor = 1 },
  @{ name = "export_export_seconds"; floor = 2 }
)
if ($Baseline -ne "" -and (Test-Path $Baseline)) {
  $base = Get-Content $Baseline -Raw | ConvertFrom-Json
  Write-Host "Comparação com $Baseline"
  $sameCpu = $base.machine_cpu -eq $result.machine_cpu
  if (-not $sameCpu) {
    Write-Host "Processador diferente ($($base.machine_cpu) -> $($result.machine_cpu)): só os tamanhos contam."
  }
  foreach ($m in $metrics) {
    if (-not $sameCpu -and $m.name -notlike "*_bytes") { continue }
    if ($null -eq $base.($m.name)) {
      Write-Host ("  --  {0,-28} sem valor anterior" -f $m.name)
      continue
    }
    $old = [double]$base.($m.name)
    $new = [double]$result[$m.name]
    $delta = $new - $old
    $pct = if ($old -ne 0) { 100 * $delta / $old } else { 0 }
    $line = "{0,-28} {1,12} -> {2,12} ({3:+0.0;-0.0}%)" -f $m.name, $old, $new, $pct
    if ($pct -gt 10 -and $delta -gt $m.floor) {
      Write-Host "PIORA $line" -ForegroundColor Red
      $failed = $true
    } else {
      Write-Host "  ok  $line"
    }
  }
} elseif ($Baseline -ne "") {
  Write-Host "Sem resultado anterior em $Baseline; comparação pulada."
}

if ($failed) { exit 1 }
exit 0
