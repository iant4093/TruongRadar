; This is a per-user install. Keep settings outside {app} so updates and
; removing the program leave profiles alone.
[Setup]
AppId=IanTruong.TruongRadar
AppName=TruongRadar
AppMutex={code:InstalledAppMutex}
AppVersion={#ProductVersion}
VersionInfoVersion={#AppVersion}.0
VersionInfoProductTextVersion={#ProductVersion}
VersionInfoDescription=TruongRadar for Windows
AppPublisher=Ian Truong
AppPublisherURL=https://github.com/iant4093/TruongRadar
AppSupportURL=https://github.com/iant4093/TruongRadar/issues
AppUpdatesURL=https://github.com/iant4093/TruongRadar/releases
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19045
DefaultDirName={localappdata}\Programs\TruongRadar
DisableProgramGroupPage=yes
DisableDirPage=auto
UsePreviousAppDir=not Unregistered
CreateUninstallRegKey=not Unregistered
UninstallDisplayIcon={app}\TruongRadar.exe
UninstallDisplayName=TruongRadar
SetupIconFile=..\assets\app.ico
WizardSmallImageFile=..\assets\icon.png
WizardStyle=modern dynamic
OutputDir=..\dist
OutputBaseFilename=TruongRadar-Windows-Setup
Compression=lzma2
SolidCompression=yes
RestartApplications=no

[Messages]
SetupAppRunningError=%1 is still running.%n%nChoose Quit from its system tray menu, then select OK to continue installing.
UninstallAppRunningError=%1 is still running.%n%nChoose Quit from its system tray menu, then select OK to continue uninstalling.

[Tasks]
Name: desktopicon; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked; Check: not Unregistered

[Files]
Source: "..\dist\TruongRadar.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\TruongRadar"; Filename: "{app}\TruongRadar.exe"; Check: not Unregistered
Name: "{userdesktop}\TruongRadar"; Filename: "{app}\TruongRadar.exe"; Tasks: desktopicon; Check: not Unregistered

[Run]
Filename: "{app}\TruongRadar.exe"; Description: "Open TruongRadar"; Flags: nowait postinstall skipifsilent

[Code]
// /UNREGISTERED=1 with /DIR= installs a self-contained test copy. This
// exercises the real installer and uninstaller without changing shortcuts
// or the installed app's entry in Windows Settings.
function Unregistered: Boolean;
begin
  Result := ExpandConstant('{param:UNREGISTERED|0}') = '1';
end;

// Inno Setup saves this expanded value for the uninstaller as well.
// A separate, unregistered test copy never needs the running app to quit.
function InstalledAppMutex(Param: String): String;
begin
  if Unregistered then
    Result := ''
  else
    Result := 'Local\TruongRadar.App';
end;

function InitializeSetup: Boolean;
begin
  Result := not Unregistered or (ExpandConstant('{param:DIR|}') <> '');
end;

const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Command, AppPath: String;
begin
  if (Step = usPostUninstall) and RegQueryStringValue(HKCU, RunKey, 'TruongRadar', Command) then
  begin
    AppPath := ExpandConstant('{app}\TruongRadar.exe');
    Command := Trim(Command) + ' ';
    if (Pos('"' + Lowercase(AppPath) + '" ', Lowercase(Command)) = 1) or
       (Pos(Lowercase(AppPath) + ' ', Lowercase(Command)) = 1) then
      RegDeleteValue(HKCU, RunKey, 'TruongRadar');
  end;
end;
