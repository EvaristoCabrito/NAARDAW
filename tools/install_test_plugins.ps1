<#
.SYNOPSIS
  Instala os plugins gratuitos de terceiros da seção 15 da espec, para os
  testes de terceiros das etapas 1 e 4 (VST3 e CLAP).

.DESCRIPTION
  Sem -Install, só mostra o que faria. Com -Install:
  - Surge XT, Airwindows Consolidated: baixa o .zip oficial da última versão
    no GitHub do projeto e extrai os pacotes .vst3 em -Destination e os .clap
    em -ClapDestination.
  - Odin 2: baixa o instalador oficial do GitHub e o abre.
  - Vital, TDR Nova, Valhalla Supermassive, MeldaProduction MFreeFXBundle: não
    têm link direto estável (o Vital pede conta), então o script abre a página
    oficial de cada um. Instale-os na pasta VST3 padrão.
  -Destination e -ClapDestination são acrescentadas às pastas do NAAR
  (settings.json). Com -ZipsOnly, só os dois .zip (sem instalador nem páginas).

.EXAMPLE
  ./tools/install_test_plugins.ps1             # lista o que seria feito
  ./tools/install_test_plugins.ps1 -Install
  ./tools/install_test_plugins.ps1 -Install -ZipsOnly
#>
param(
  [switch] $Install,
  [switch] $ZipsOnly,
  [string] $Destination = (Join-Path $env:LOCALAPPDATA "NAAR\VST3-teste"),
  [string] $ClapDestination = (Join-Path $env:LOCALAPPDATA "NAAR\CLAP-teste"),
  [string] $Settings = (Join-Path $env:LOCALAPPDATA "NAAR\settings.json")
)

$ErrorActionPreference = "Stop"

# Projetos no GitHub: o asset é escolhido pelo nome, na release indicada
# (vazia = a última release).
$github = @(
  @{ Name = "Surge XT"; Repo = "surge-synthesizer/releases-xt"; Tag = "";
     Asset = '^surge-xt-win64-.*-pluginsonly\.zip$'; Kind = "zip" },
  @{ Name = "Airwindows Consolidated"; Repo = "baconpaul/airwin2rack"; Tag = "DAWPlugin";
     Asset = '^AirwindowsConsolidated-.*-Windows\.zip$'; Kind = "zip" },
  @{ Name = "Odin 2"; Repo = "TheWaveWarden/odin2"; Tag = "";
     Asset = '^Odin2.*WinInstaller\.exe$'; Kind = "installer" }
)

$pages = @(
  @{ Name = "Vital"; Url = "https://vital.audio/" },
  @{ Name = "TDR Nova"; Url = "https://www.tokyodawn.net/tdr-nova/" },
  @{ Name = "Valhalla Supermassive"; Url = "https://valhalladsp.com/shop/reverb/valhalla-supermassive/" },
  @{ Name = "MeldaProduction MFreeFXBundle"; Url = "https://www.meldaproduction.com/MFreeFXBundle" }
)

function Get-ReleaseAsset($p) {
  $uri = if ($p.Tag) { "https://api.github.com/repos/$($p.Repo)/releases/tags/$($p.Tag)" }
         else { "https://api.github.com/repos/$($p.Repo)/releases/latest" }
  $release = Invoke-RestMethod -Uri $uri -Headers @{ "User-Agent" = "naar-install-test-plugins" }
  $asset = $release.assets | Where-Object { $_.name -match $p.Asset } | Select-Object -First 1
  if (-not $asset) { throw "$($p.Name): nenhum arquivo '$($p.Asset)' em $uri" }
  return $asset
}

function Add-PluginFolder([string] $key, [string] $folder) {
  $json = if (Test-Path $Settings) { Get-Content $Settings -Raw | ConvertFrom-Json }
          else { [pscustomobject]@{ format = 1 } }
  $list = @()
  if ($json.PSObject.Properties.Name -contains $key) { $list = @($json.$key) }
  if ($list -contains $folder) { return }
  $list += $folder
  $json | Add-Member -NotePropertyName $key -NotePropertyValue $list -Force
  New-Item -ItemType Directory -Force (Split-Path $Settings) | Out-Null
  # UTF-8 sem BOM, como o NAAR grava.
  [IO.File]::WriteAllText($Settings, ($json | ConvertTo-Json -Depth 5),
                          (New-Object Text.UTF8Encoding($false)))
  Write-Host "Pasta acrescentada ao NAAR: $folder"
}

Write-Host "Destino dos .vst3: $Destination"
Write-Host "Destino dos .clap: $ClapDestination"
foreach ($p in $github) {
  if ($ZipsOnly -and $p.Kind -ne "zip") { continue }
  $asset = Get-ReleaseAsset $p
  $mb = [math]::Round($asset.size / 1MB, 1)
  Write-Host ("{0}: {1} ({2} MB) de https://github.com/{3}" -f $p.Name, $asset.name, $mb, $p.Repo)
  if (-not $Install) { continue }

  # Cada download numa pasta própria e vazia.
  $work = Join-Path ([IO.Path]::GetTempPath()) ("naar-plugin-" + [Guid]::NewGuid().ToString("N"))
  New-Item -ItemType Directory -Force $work | Out-Null
  $file = Join-Path $work $asset.name
  Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $file -UseBasicParsing
  if ($p.Kind -eq "zip") {
    $unzipped = Join-Path $work "conteudo"
    Expand-Archive -Path $file -DestinationPath $unzipped
    New-Item -ItemType Directory -Force $Destination | Out-Null
    # Pacotes .vst3 (pastas) e .vst3 soltos, sem descer para dentro dos pacotes.
    $found = Get-ChildItem $unzipped -Recurse -Filter "*.vst3" |
      Where-Object { $_.FullName -notmatch '\.vst3\\' }
    foreach ($item in $found) {
      Copy-Item $item.FullName -Destination $Destination -Recurse -Force
      Write-Host "  instalado: $($item.Name)"
    }
    New-Item -ItemType Directory -Force $ClapDestination | Out-Null
    $claps = Get-ChildItem $unzipped -Recurse -Filter "*.clap" -File |
      Where-Object { $_.FullName -notmatch '\.vst3\\' }
    foreach ($item in $claps) {
      Copy-Item $item.FullName -Destination $ClapDestination -Force
      Write-Host "  instalado: $($item.Name)"
    }
    Remove-Item -Recurse -Force $work
  } else {
    Write-Host "  abrindo o instalador; escolha a opção VST3"
    Start-Process -FilePath $file -Wait
    Remove-Item -Recurse -Force $work
  }
}
if ($Install) {
  Add-PluginFolder "vst3Folders" $Destination
  Add-PluginFolder "clapFolders" $ClapDestination
}

foreach ($p in $pages) {
  if ($ZipsOnly) { break }
  Write-Host ("{0}: página oficial {1}" -f $p.Name, $p.Url)
  if ($Install) { Start-Process $p.Url }
}
if (-not $Install) {
  Write-Host "`nNada foi baixado. Rode de novo com -Install para instalar."
}
