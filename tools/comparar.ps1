<#
.SYNOPSIS
  Relatório comparativo de desempenho (seção 12, etapa 10, D-113): o NAAR e
  programas concorrentes medidos do mesmo jeito, na mesma máquina.

.DESCRIPTION
  Para cada programa: abre, mede o tempo até a primeira janela visível e até
  ele assentar (CPU da árvore de processos abaixo de 2% de um núcleo por 2 s
  seguidos, em até 90 s; um programa que nunca fica abaixo disso parado não
  assenta), depois a RAM (conjunto de trabalho e memória privada da árvore) e
  a CPU parada por -IdleSeconds, e fecha pela janela (WM_CLOSE). Só os
  processos que o script abriu (e os filhos deles) são encerrados à força, se
  não fecharem em 20 s. A primeira abertura de cada programa aquece o cache
  de disco e é descartada; o resultado é a mediana das -Runs seguintes. Uma
  rodada sem janela em 180 s, ou em que o programa fechou antes do fim da
  medição, é descartada e contada (runs_discarded).
  Também soma o tamanho da pasta instalada.

  Sem projeto aberto em nenhum: o NAAR e o Audacity abrem com o projeto vazio;
  o DaVinci Resolve, no Gerenciador de Projetos (o equivalente dele).

.EXAMPLE
  ./tools/comparar.ps1 -Naar build/msvc/src/Release/naar.exe -Out docs/medicoes/comparacao.json
#>
param(
  [Parameter(Mandatory = $true)] [string] $Naar,
  [string] $Out = "",
  [int] $Runs = 3,
  [int] $IdleSeconds = 30,
  [string] $Audacity = "$env:ProgramFiles\Audacity\Audacity.exe",
  [string] $Resolve = "$env:ProgramFiles\Blackmagic Design\DaVinci Resolve\Resolve.exe"
)

$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class NaarWindows {
  delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc proc, IntPtr lParam);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)]
  static extern int GetWindowTextW(IntPtr hwnd, StringBuilder text, int max);
  [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
  // Janelas visíveis com título dos processos dados.
  public static List<IntPtr> Visible(HashSet<uint> pids) {
    var found = new List<IntPtr>();
    EnumWindows((h, l) => {
      uint pid;
      GetWindowThreadProcessId(h, out pid);
      if (pids.Contains(pid) && IsWindowVisible(h)) {
        var sb = new StringBuilder(256);
        if (GetWindowTextW(h, sb, 256) > 0) found.Add(h);
      }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  public static void Close(IntPtr hwnd) { PostMessageW(hwnd, 0x0010, IntPtr.Zero, IntPtr.Zero); }
}
"@

function Get-Tree([int] $root) {
  $all = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId
  $ids = New-Object 'System.Collections.Generic.HashSet[uint32]'
  [void]$ids.Add([uint32]$root)
  do {
    $added = $false
    foreach ($p in $all) {
      if ($ids.Contains([uint32]$p.ParentProcessId) -and $ids.Add([uint32]$p.ProcessId)) { $added = $true }
    }
  } while ($added)
  return $ids
}

function Get-TreeStats($ids) {
  $cpu = 0.0; $ws = 0L; $priv = 0L
  foreach ($id in $ids) {
    $p = Get-Process -Id $id -ErrorAction SilentlyContinue
    if ($null -eq $p) { continue }
    try { $cpu += $p.TotalProcessorTime.TotalSeconds } catch {}
    $ws += $p.WorkingSet64
    $priv += $p.PrivateMemorySize64
  }
  return @{ cpu = $cpu; ws = $ws; priv = $priv }
}

function Get-Median([double[]] $values) {
  $s = $values | Sort-Object
  $n = $s.Count
  if ($n % 2 -eq 1) { return [double]$s[($n - 1) / 2] }
  return ([double]$s[$n / 2 - 1] + [double]$s[$n / 2]) / 2
}

function Test-Alive($ids) {
  return @($ids | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue }).Count -gt 0
}

# Fecha pela janela; à força só o que este script abriu (a árvore do processo
# que ele iniciou). Devolve se precisou forçar.
function Close-Tree($ids) {
  foreach ($h in [NaarWindows]::Visible($ids)) { [NaarWindows]::Close($h) }
  $deadline = (Get-Date).AddSeconds(20)
  while ((Get-Date) -lt $deadline -and (Test-Alive $ids)) { Start-Sleep -Milliseconds 250 }
  $forced = $false
  foreach ($id in $ids) {
    if (Get-Process -Id $id -ErrorAction SilentlyContinue) { Stop-Process -Id $id -Force -ErrorAction SilentlyContinue; $forced = $true }
  }
  return $forced
}

# Uma abertura. ok=$false quando não houve janela em 180 s ou quando o
# programa fechou antes do fim da medição (a rodada é descartada).
function Measure-Once([string] $exe, [string[]] $arguments) {
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $p = if ($arguments.Count -gt 0) { Start-Process -FilePath $exe -ArgumentList $arguments -PassThru }
       else { Start-Process -FilePath $exe -PassThru }
  $ids = Get-Tree $p.Id
  $treeAt = $sw.Elapsed.TotalSeconds
  $firstWindow = $null
  while ($null -eq $firstWindow -and $sw.Elapsed.TotalSeconds -lt 180) {
    if ($sw.Elapsed.TotalSeconds - $treeAt -gt 0.5) { $ids = Get-Tree $p.Id; $treeAt = $sw.Elapsed.TotalSeconds }
    if ([NaarWindows]::Visible($ids).Count -gt 0) { $firstWindow = $sw.Elapsed.TotalMilliseconds }
    else { Start-Sleep -Milliseconds 15 }
  }
  if ($null -eq $firstWindow) {
    [void](Close-Tree (Get-Tree $p.Id))
    return @{ ok = $false; reason = "sem janela em 180 s" }
  }
  # Assentar: 2 s seguidos com a árvore abaixo de 2% de um núcleo, em até
  # 90 s depois da janela; sem isso, settled_ms fica nulo.
  $settled = $null
  $quiet = 0
  $last = Get-TreeStats $ids
  $lastAt = $sw.Elapsed.TotalSeconds
  $settleLimit = $firstWindow / 1000 + 90
  while ($null -eq $settled -and $sw.Elapsed.TotalSeconds -lt $settleLimit -and (Test-Alive $ids)) {
    Start-Sleep -Milliseconds 500
    $ids = Get-Tree $p.Id
    $now = Get-TreeStats $ids
    $at = $sw.Elapsed.TotalSeconds
    $percent = 100 * ($now.cpu - $last.cpu) / ($at - $lastAt)
    $quiet = if ($percent -lt 2) { $quiet + 1 } else { 0 }
    if ($quiet -ge 4) { $settled = ($at - 2) * 1000 }
    $last = $now; $lastAt = $at
  }
  # Parado: RAM e CPU da árvore.
  $ids = Get-Tree $p.Id
  $before = Get-TreeStats $ids
  $t0 = $sw.Elapsed.TotalSeconds
  Start-Sleep -Seconds $IdleSeconds
  $ids = Get-Tree $p.Id
  $alive = Test-Alive $ids
  $after = Get-TreeStats $ids
  $idleCpu = 100 * ($after.cpu - $before.cpu) / ($sw.Elapsed.TotalSeconds - $t0)
  $forced = Close-Tree $ids
  if (-not $alive) { return @{ ok = $false; reason = "fechou antes do fim da medição" } }
  return @{
    ok = $true
    first_window_ms = [math]::Round($firstWindow, 0)
    settled_ms = if ($null -eq $settled) { $null } else { [math]::Round($settled, 0) }
    working_set_mb = [math]::Round($after.ws / 1MB, 1)
    private_mb = [math]::Round($after.priv / 1MB, 1)
    idle_cpu_percent_one_core = [math]::Round($idleCpu, 3)
    processes = $ids.Count
    forced_close = $forced
  }
}

$logical = [Environment]::ProcessorCount
$naarExe = (Resolve-Path $Naar).Path
$naarData = Join-Path ([IO.Path]::GetTempPath()) ("naar-comparar-" + [Guid]::NewGuid().ToString("N"))
$programs = @(
  @{ name = "NAAR DAW"; exe = $naarExe; args = @("--data-dir", "`"$naarData`""); dir = Split-Path -Parent $naarExe },
  @{ name = "Audacity"; exe = $Audacity; args = @(); dir = Split-Path -Parent $Audacity },
  @{ name = "DaVinci Resolve"; exe = $Resolve; args = @(); dir = Split-Path -Parent $Resolve }
)
$results = [ordered]@{}
foreach ($prog in $programs) {
  if (-not (Test-Path $prog.exe)) { Write-Host "$($prog.name): não instalado ($($prog.exe)), pulado"; continue }
  $version = (Get-Item $prog.exe).VersionInfo.ProductVersion
  Write-Host "$($prog.name) $version"
  $runsDone = @()
  $discarded = 0
  $warm = Measure-Once $prog.exe $prog.args
  Write-Host ("  aquecimento: " + $(if ($warm.ok) { "janela $($warm.first_window_ms) ms" } else { $warm.reason }))
  # Até -Runs rodadas válidas, em no máximo -Runs + 3 tentativas.
  for ($i = 1; $runsDone.Count -lt $Runs -and $i -le $Runs + 3; $i++) {
    $r = Measure-Once $prog.exe $prog.args
    if (-not $r.ok) { $discarded++; Write-Host "  rodada ${i}: descartada ($($r.reason))"; continue }
    $settledText = if ($null -eq $r.settled_ms) { "não assentou em 90 s" } else { "assentado $($r.settled_ms) ms" }
    Write-Host ("  rodada {0}: janela {1} ms, {2}, RAM {3} MB (privada {4}), CPU parado {5}% de um núcleo" -f $i, $r.first_window_ms, $settledText, $r.working_set_mb, $r.private_mb, $r.idle_cpu_percent_one_core)
    $runsDone += $r
  }
  if ($runsDone.Count -eq 0) { Write-Host "  nenhuma rodada válida"; continue }
  $settledRuns = @($runsDone | Where-Object { $null -ne $_.settled_ms })
  # Tamanho da instalação: no NAAR, só os arquivos que o instalador leva.
  $files = if ($prog.name -eq "NAAR DAW") {
    Get-ChildItem $prog.dir -Recurse -File | Where-Object { $_.Extension -in ".exe", ".dll" -and $_.Name -notmatch '^naar-.*test' }
  } else { Get-ChildItem $prog.dir -Recurse -File -ErrorAction SilentlyContinue }
  $results[$prog.name] = [ordered]@{
    version = $version
    first_window_ms = Get-Median ($runsDone | ForEach-Object { $_.first_window_ms })
    settled_ms = if ($settledRuns.Count -gt 0) { Get-Median ($settledRuns | ForEach-Object { $_.settled_ms }) } else { $null }
    settled_runs = $settledRuns.Count
    working_set_mb = Get-Median ($runsDone | ForEach-Object { $_.working_set_mb })
    private_mb = Get-Median ($runsDone | ForEach-Object { $_.private_mb })
    idle_cpu_percent_one_core = Get-Median ($runsDone | ForEach-Object { $_.idle_cpu_percent_one_core })
    idle_cpu_percent_machine = [math]::Round((Get-Median ($runsDone | ForEach-Object { $_.idle_cpu_percent_one_core })) / $logical, 4)
    processes = ($runsDone | ForEach-Object { $_.processes } | Measure-Object -Maximum).Maximum
    install_mb = [math]::Round((($files | Measure-Object Length -Sum).Sum) / 1MB, 1)
    forced_close = @($runsDone | Where-Object { $_.forced_close }).Count -gt 0
    runs_valid = $runsDone.Count
    runs_discarded = $discarded
  }
}
Remove-Item -Recurse -Force $naarData -ErrorAction SilentlyContinue

$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
$report = [ordered]@{
  date = (Get-Date).ToString("yyyy-MM-ddTHH:mm:ssK")
  machine_cpu = $cpu.Name.Trim()
  logical_processors = $logical
  runs = $Runs
  idle_seconds = $IdleSeconds
  programs = $results
}
$json = $report | ConvertTo-Json -Depth 5
if ($Out -ne "") {
  $full = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Out))
  [IO.File]::WriteAllText($full, $json + "`n")
}
$json
