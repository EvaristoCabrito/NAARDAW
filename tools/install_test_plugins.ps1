<#
.SYNOPSIS
  Instala os plugins gratuitos de terceiros da seção 15 da espec, para o
  roteiro manual da etapa 1 (docs/ROTEIRO_MANUAL.md).

.DESCRIPTION
  Sem -Install, só mostra o que faria. Com -Install:
  - Surge XT, Airwindows Consolidated: baixa o .zip oficial da última versão
    no GitHub do projeto e extrai só os pacotes .vst3 em -Destination.
  - Odin 2: baixa o instalador oficial do GitHub e o abre.
  - Vital, TDR Nova, Valhalla Supermassive, MeldaProduction MFreeFXBundle: não
    têm link direto estável (o Vital pede conta), então o script abre a página
    oficial de cada um. Instale-os na pasta VST3 padrão.
  -Destination é acrescentada às pastas de VST3 do NAAR (settings.json).

.EXAMPLE
  ./tools/install_test_plugins.ps1             # lista o que seria feito
  ./tools/install_test_plugins.ps1 -Install
#>
param(
  [switch] $Install,
  [string] $Destination = (Join-Path $env:LOCALAPPDATA "NAAR\VST3-teste"),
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

function Add-Vst3Folder([string] $folder) {
  $json = if (Test-Path $Settings) { Get-Content $Settings -Raw | ConvertFrom-Json }
          else { [pscustomobject]@{ format = 1 } }
  $list = @()
  if ($json.PSObject.Properties.Name -contains "vst3Folders") { $list = @($json.vst3Folders) }
  if ($list -contains $folder) { return }
  $list += $folder
  $json | Add-Member -NotePropertyName vst3Folders -NotePropertyValue $list -Force
  New-Item -ItemType Directory -Force (Split-Path $Settings) | Out-Null
  # UTF-8 sem BOM, como o NAAR grava.
  [IO.File]::WriteAllText($Settings, ($json | ConvertTo-Json -Depth 5),
                          (New-Object Text.UTF8Encoding($false)))
  Write-Host "Pasta acrescentada ao NAAR: $folder"
}

Write-Host "Destino dos .vst3: $Destination"
foreach ($p in $github) {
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
    Remove-Item -Recurse -Force $work
  } else {
    Write-Host "  abrindo o instalador; escolha a opção VST3"
    Start-Process -FilePath $file -Wait
    Remove-Item -Recurse -Force $work
  }
}
if ($Install) {
  Add-Vst3Folder $Destination
}

foreach ($p in $pages) {
  Write-Host ("{0}: página oficial {1}" -f $p.Name, $p.Url)
  if ($Install) { Start-Process $p.Url }
}
if (-not $Install) {
  Write-Host "`nNada foi baixado. Rode de novo com -Install para instalar."
}
