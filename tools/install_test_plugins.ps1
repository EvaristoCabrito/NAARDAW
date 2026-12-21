<#
.SYNOPSIS
  Instala os plugins gratuitos de terceiros da seção 15 da espec, para os
  testes de terceiros das etapas 1 e 4 (VST3 e CLAP) e 8 (OpenFX).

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
  Com -Ofx, só os plugins OpenFX: os exemplos do SDK (release 1.5.1 da
  AcademySoftwareFoundation/openfx, sem CUDA) e o openfx-misc (pré-release
  natron_testing da NatronGitHub/openfx-misc), com os *.ofx.bundle em
  -OfxDestination. O NAAR acha essa pasta pelo OFX_PLUGIN_PATH e o teste de
  terceiros pelo NAAR_THIRD_PARTY_OFX.

.EXAMPLE
  ./tools/install_test_plugins.ps1             # lista o que seria feito
  ./tools/install_test_plugins.ps1 -Install
  ./tools/install_test_plugins.ps1 -Install -ZipsOnly
  ./tools/install_test_plugins.ps1 -Install -Ofx
#>
param(
  [switch] $Install,
  [switch] $ZipsOnly,
  [switch] $Ofx,
  [string] $OfxDestination = (Join-Path $env:LOCALAPPDATA "NAAR\OFX-teste"),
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

# OpenFX (etapa 8): exemplos do SDK e openfx-misc. Kind "archive": .zip ou
# .tar.gz com pastas *.ofx.bundle dentro.
$ofxProjects = @(
  @{ Name = "OpenFX SDK (exemplos)"; Repo = "AcademySoftwareFoundation/openfx";
     Tag = "OFX_Release_1.5.1"; Asset = '^openfx_plugins-windows-no-cuda-.*\.tar\.gz$' },
  @{ Name = "openfx-misc"; Repo = "NatronGitHub/openfx-misc"; Tag = "natron_testing";
     Asset = '^openfx-misc-master-windows-x86_64-msvc-\d{8}-[0-9a-f]+\.zip$' }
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
  # O mais novo: a pré-release do openfx-misc acumula um .zip por build.
  $asset = $release.assets | Where-Object { $_.name -match $p.Asset } |
    Sort-Object -Property updated_at -Descending | Select-Object -First 1
  if (-not $asset) { throw "$($p.Name): nenhum arquivo '$($p.Asset)' em $uri" }
  $sum = $release.assets | Where-Object { $_.name -eq "$($asset.name).sha256" } |
    Select-Object -First 1
  $asset | Add-Member -NotePropertyName sha256_url -Force `
    -NotePropertyValue $(if ($sum) { $sum.browser_download_url } else { "" })
  return $asset
}

# Confere o arquivo com o .sha256 publicado ao lado dele, se houver.
function Test-Sha256($asset, [string] $file) {
  if (-not $asset.sha256_url) { return }
  $text = (Invoke-WebRequest -Uri $asset.sha256_url -UseBasicParsing).Content
  if ($text -is [byte[]]) { $text = [Text.Encoding]::ASCII.GetString($text) }
  $expected = ($text -split '\s+')[0].ToLowerInvariant()
  $actual = (Get-FileHash -Algorithm SHA256 $file).Hash.ToLowerInvariant()
  if ($expected -ne $actual) { throw "$($asset.name): SHA-256 não confere" }
  Write-Host "  SHA-256 confere"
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

if ($Ofx) {
  Write-Host "Destino dos .ofx.bundle: $OfxDestination"
  foreach ($p in $ofxProjects) {
    $asset = Get-ReleaseAsset $p
    $mb = [math]::Round($asset.size / 1MB, 1)
    Write-Host ("{0}: {1} ({2} MB) de https://github.com/{3}" -f $p.Name, $asset.name, $mb, $p.Repo)
    if (-not $Install) { continue }
    $work = Join-Path ([IO.Path]::GetTempPath()) ("naar-ofx-" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force $work | Out-Null
    $file = Join-Path $work $asset.name
    Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $file -UseBasicParsing
    Test-Sha256 $asset $file
    $unpacked = Join-Path $work "conteudo"
    New-Item -ItemType Directory -Force $unpacked | Out-Null
    if ($asset.name -like "*.zip") {
      Expand-Archive -Path $file -DestinationPath $unpacked
    } else {
      tar -xzf $file -C $unpacked
      if ($LASTEXITCODE -ne 0) { throw "$($p.Name): tar falhou ($LASTEXITCODE)" }
    }
    New-Item -ItemType Directory -Force $OfxDestination | Out-Null
    # Pacotes *.ofx.bundle, sem descer para dentro deles.
    $found = Get-ChildItem $unpacked -Recurse -Directory -Filter "*.ofx.bundle" |
      Where-Object { $_.FullName -notmatch '\.ofx\.bundle\\' }
    if (-not $found) { throw "$($p.Name): nenhum .ofx.bundle em $($asset.name)" }
    foreach ($item in $found) {
      $target = Join-Path $OfxDestination $item.Name
      if (Test-Path $target) { Remove-Item -Recurse -Force $target }
      Copy-Item $item.FullName -Destination $OfxDestination -Recurse -Force
      Write-Host "  instalado: $($item.Name)"
    }
    Remove-Item -Recurse -Force $work
  }
  if (-not $Install) {
    Write-Host "`nNada foi baixado. Rode de novo com -Install para instalar."
  }
  return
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
