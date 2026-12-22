; Instalador do NAAR DAW (etapa 10, D-109). Inno Setup 6.
;
; Não rode direto: installer/build_installer.cmake (alvo naar_installer e teste
; integration.installer) passa os /D abaixo e junta as licenças.
;   SourceDir   pasta do naar.exe (build Release)
;   CrtDir      DLLs da CRT do Visual C++ (Microsoft.VC143.CRT, x64)
;   LicenseDir  pasta com as licenças das bibliotecas (uma por arquivo)
;   ManualFile  docs/MANUAL.md
;   IconDir     src/app (naar.ico)
;   Version     versão do project() do CMake
;
; Instala só para o usuário, sem pedir administrador, em
; %LOCALAPPDATA%\Programs\NAAR. Os dados do programa (configurações, cache de
; plugins, logs, salvamento automático) ficam em %LOCALAPPDATA%\NAAR, criados
; pelo próprio NAAR; a desinstalação os mantém (são do usuário).

#ifndef Version
  #error "Faltam os /D: use installer/build_installer.cmake"
#endif

[Setup]
AppId={{BC72DE2B-BA8B-46E0-BEC9-5601D3D24B21}
AppName=NAAR DAW
AppVersion={#Version}
AppVerName=NAAR DAW {#Version}
AppPublisher=Unlimited Data Games
AppCopyright=NAAR DAW by Unlimited Data Games
VersionInfoVersion={#Version}
VersionInfoProductName=NAAR DAW
VersionInfoDescription=Instalador do NAAR DAW
PrivilegesRequired=lowest
DefaultDirName={autopf}\NAAR
DisableDirPage=auto
DisableProgramGroupPage=yes
DisableWelcomePage=no
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Windows 10 22H2 (19045) ou mais novo (seção 1).
MinVersion=10.0.19045
Compression=lzma2/ultra64
SolidCompression=yes
LZMAUseSeparateProcess=yes
ChangesAssociations=yes
CloseApplications=yes
SetupIconFile={#IconDir}\naar.ico
UninstallDisplayIcon={app}\naar.exe
UninstallDisplayName=NAAR DAW
WizardStyle=modern
OutputBaseFilename=naar-{#Version}-instalador
SourceDir={#SourceDir}

[Languages]
Name: "ptbr"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
; O programa e os processos auxiliares (varredura, plugins isolados e OFX
; isolado).
Source: "naar.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "naar-scan.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "naar-plughost.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "naar-ofxhost.exe"; DestDir: "{app}"; Flags: ignoreversion
; A ponte de 32 bits na subpasta x86, com a CRT x86 do Visual C++ (D-111).
Source: "x86\naar-scan32.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "x86\naar-plughost32.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "x86\msvcp140.dll"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "x86\msvcp140_atomic_wait.dll"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "x86\vcruntime140.dll"; DestDir: "{app}\x86"; Flags: ignoreversion
; O lilv do host LV2 (D-108) e as DLLs do FFmpeg (lista fechada, D-032).
Source: "naar-lilv.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "avcodec-*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "avformat-*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "avutil-*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "swresample-*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "swscale-*.dll"; DestDir: "{app}"; Flags: ignoreversion
; CRT do Visual C++ ao lado do programa (D-109): sem o redistributable, sem
; administrador.
Source: "{#CrtDir}\msvcp140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#CrtDir}\msvcp140_atomic_wait.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#CrtDir}\vcruntime140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#CrtDir}\vcruntime140_1.dll"; DestDir: "{app}"; Flags: ignoreversion
; Manual curto e licenças das bibliotecas.
Source: "{#ManualFile}"; DestDir: "{app}"; DestName: "MANUAL.md"; Flags: ignoreversion
Source: "{#LicenseDir}\*"; DestDir: "{app}\licencas"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\NAAR DAW"; Filename: "{app}\naar.exe"
Name: "{autodesktop}\NAAR DAW"; Filename: "{app}\naar.exe"; Tasks: desktopicon

[Registry]
; Associação do .naar (D-109), em HKCU\Software\Classes (instalação do
; usuário). O ícone 2 do naar.exe (índice 1) é o do projeto.
Root: HKA; Subkey: "Software\Classes\.naar"; ValueType: string; ValueName: ""; ValueData: "NAAR.Projeto"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKA; Subkey: "Software\Classes\.naar\OpenWithProgids"; ValueType: string; ValueName: "NAAR.Projeto"; ValueData: ""; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKA; Subkey: "Software\Classes\NAAR.Projeto"; ValueType: string; ValueName: ""; ValueData: "Projeto do NAAR DAW"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\NAAR.Projeto\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\naar.exe"",1"
Root: HKA; Subkey: "Software\Classes\NAAR.Projeto\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\naar.exe"" ""%1"""

[Run]
Filename: "{app}\naar.exe"; Description: "{cm:LaunchProgram,NAAR DAW}"; Flags: nowait postinstall skipifsilent
