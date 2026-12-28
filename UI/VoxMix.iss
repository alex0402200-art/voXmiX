; Installer VoxMix (Inno Setup 6). Dibuild otomatis oleh GitHub Actions.
#define MyAppName "VoxMix"
#define MyAppVersion "1.0.1"

[Setup]
; AppId jangan diubah: ID tetap = install ulang menimpa versi lama (update), bukan dobel
AppId={{B7E4C1D2-5A3F-4E8B-9C61-2F0D7A1E4B53}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=VoxMix
DefaultDirName={autopf}\VoxMix
DefaultGroupName=VoxMix
UninstallDisplayIcon={app}\VoxMix.exe
OutputDir=..\installer_out
OutputBaseFilename=VoxMix-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
CloseApplications=yes
RestartApplications=no
WizardStyle=modern
SetupIconFile=VoxMix.ico
DisableProgramGroupPage=yes

[Files]
Source: "..\build\VoxMix_artefacts\Release\VoxMix.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\VoxMix"; Filename: "{app}\VoxMix.exe"
Name: "{autodesktop}\VoxMix"; Filename: "{app}\VoxMix.exe"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Buat ikon di Desktop"

[Run]
Filename: "{app}\VoxMix.exe"; Description: "Jalankan VoxMix"; Flags: nowait postinstall skipifsilent

[Code]
function HasWebView2: Boolean;
var v: String;
begin
  Result := False;
  if RegQueryStringValue(HKLM32, 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', v) then
    if (v <> '') and (v <> '0.0.0.0') then Result := True;
  if (not Result) and RegQueryStringValue(HKCU, 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', v) then
    if (v <> '') and (v <> '0.0.0.0') then Result := True;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and (not HasWebView2) then
    MsgBox('WebView2 Runtime belum terpasang di komputer ini. VoxMix membutuhkannya untuk menampilkan antarmuka. Unduh "Evergreen Runtime" dari microsoft.com/edge/webview2, pasang, lalu jalankan VoxMix.', mbInformation, MB_OK);
end;
