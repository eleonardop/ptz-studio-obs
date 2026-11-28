; Instalador do PTZ Studio para OBS (Windows 10/11, OBS Studio 32 ou mais novo, 64 bits)
#define MyAppName "PTZ Studio para OBS"
#ifndef MyAppVersion
  #define MyAppVersion "1.0.0"
#endif
#define PluginName "ptz-studio-obs"

[Setup]
AppId={{6F0D6C2A-8E3B-4C71-9B7A-2D5E1F4A9C30}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=eleonardop
AppPublisherURL=https://github.com/eleonardop/ptz-studio-obs
DefaultDirName={commonappdata}\obs-studio\plugins\{#PluginName}
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir=..\release
OutputBaseFilename=PTZ-Studio-OBS-Instalador-{#MyAppVersion}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no
UninstallDisplayName={#MyAppName}
LicenseFile=..\LICENSE

[Languages]
Name: "brazilianportuguese"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Messages]
brazilianportuguese.WelcomeLabel2=Este assistente vai instalar o [name/ver] no OBS Studio.%n%nFeche o OBS Studio antes de continuar.

[Files]
; OBS 33+: estrutura nova (a DLL na pasta do plug-in). OBS 32: estrutura antiga (bin\64bit).
; O OBS 33 carrega a nova e ignora a cópia antiga; o OBS 32 só enxerga a antiga.
Source: "..\release\{#PluginName}\bin\64bit\{#PluginName}.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\release\{#PluginName}\bin\64bit\{#PluginName}.dll"; DestDir: "{app}\bin\64bit"; Flags: ignoreversion
Source: "..\release\{#PluginName}\data\*"; DestDir: "{app}\data"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\tools\medir-desempenho.ps1"; DestDir: "{app}\ferramentas"; Flags: ignoreversion
Source: "..\docs\MANUAL.md"; DestDir: "{app}"; DestName: "MANUAL.txt"; Flags: ignoreversion isreadme

[Code]
function OBSRunning(): Boolean;
var
  ResultCode: Integer;
begin
  Result := False;
  if Exec(ExpandConstant('{cmd}'), '/C tasklist /FI "IMAGENAME eq obs64.exe" | find /I "obs64.exe"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
    Result := (ResultCode = 0);
end;

function InitializeSetup(): Boolean;
begin
  Result := True;
  while OBSRunning() do
  begin
    if MsgBox('O OBS Studio está aberto. Feche o OBS e clique em OK para continuar (ou Cancelar para sair).', mbInformation, MB_OKCANCEL) = IDCANCEL then
    begin
      Result := False;
      exit;
    end;
  end;
end;
