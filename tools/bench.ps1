<#
.SYNOPSIS
  Benchmark do NAAR (seção 12 da espec). Mede abertura, CPU parado, RAM e
  tamanho do binário, compara com um resultado anterior e confere as metas.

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
  [double] $IdleCpuBudgetPercent = 0.1
)

$ErrorActionPreference = "Stop"
$Exe = (Resolve-Path $Exe).Path
$work = Join-Path ([IO.Path]::GetTempPath()) ("naar-bench-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $work | Out-Null
$dataDir = Join-Path $work "dados"

function Invoke-Naar([string[]] $arguments, [int] $timeoutSeconds) {
  $p = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru
  if (-not $p.WaitForExit($timeoutSeconds * 1000)) {
    $p.Kill()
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
  Invoke-Naar @("--measure-startup", "--out", "`"$json`"", "--data-dir", "`"$dataDir`"") 30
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

# --- Comparação: piora acima de 10% bloqueia (seção 12) ---
# Pisos de ruído: diferenças menores que estas não contam como piora.
$metrics = @(
  @{ name = "window_shown_ms_median"; floor = 10 },
  @{ name = "startup_ms_median"; floor = 10 },
  @{ name = "ram_working_set_mb"; floor = 2 },
  @{ name = "idle_cpu_percent_machine"; floor = 0.01 },
  @{ name = "idle_ram_private_mb"; floor = 2 },
  @{ name = "naar_exe_bytes"; floor = 16384 }
)
if ($Baseline -ne "" -and (Test-Path $Baseline)) {
  $base = Get-Content $Baseline -Raw | ConvertFrom-Json
  Write-Host "Comparação com $Baseline"
  foreach ($m in $metrics) {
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
