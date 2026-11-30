#ifndef AppVersion
  #define AppVersion "1.0.0.0"
#endif

#define AppName "FocusGlass"
#define AppPublisher "Sayon Coder"
#define AppIdValue "{{D2B0C247-EB64-49D4-AE42-F2AC9E4FC1C7}"

[Setup]
AppId={#AppIdValue}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL=https://github.com/sayon-coder
AppSupportURL=https://github.com/sayon-coder/macos-focus-blur/issues
AppUpdatesURL=https://github.com/sayon-coder/macos-focus-blur/releases
DefaultDirName={localappdata}\Programs\FocusGlass
DefaultGroupName=FocusGlass
DisableProgramGroupPage=yes
DisableDirPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
OutputDir=..\artifacts\installer
OutputBaseFilename=FocusGlass-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
Uninstallable=yes
UninstallDisplayName=FocusGlass
UninstallDisplayIcon={app}\FocusGlass.exe
CloseApplications=force
CloseApplicationsFilter=FocusGlass.exe
RestartApplications=no
VersionInfoVersion={#AppVersion}
VersionInfoCompany={#AppPublisher}
VersionInfoProductName=FocusGlass
VersionInfoProductVersion={#AppVersion}
SetupLogging=yes

[Files]
Source: "..\artifacts\x64\Release\FocusGlass.exe"; DestDir: "{app}"; DestName: "FocusGlass.exe"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\FocusGlass"; Filename: "{app}\FocusGlass.exe"; WorkingDir: "{app}"
Name: "{autoprograms}\Uninstall FocusGlass"; Filename: "{uninstallexe}"

[Registry]
Root: HKCU; Subkey: "Software\FocusGlass"; ValueName: "UpdateProvider"; ValueType: string; ValueData: "winget"; Flags: uninsdeletevalue

[Run]
Filename: "{app}\FocusGlass.exe"; Description: "Launch FocusGlass"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  StartupLink: String;
begin
  if CurStep = ssPostInstall then
  begin
    StartupLink := ExpandConstant('{userstartup}\FocusGlass.lnk');
    if FileExists(StartupLink) then
    begin
      DeleteFile(StartupLink);
      CreateShellLink(
        StartupLink,
        'Start FocusGlass when you sign in to Windows',
        ExpandConstant('{app}\FocusGlass.exe'),
        '',
        ExpandConstant('{app}'),
        ExpandConstant('{app}\FocusGlass.exe'),
        0,
        SW_SHOWNORMAL);
    end;
  end;
end;
