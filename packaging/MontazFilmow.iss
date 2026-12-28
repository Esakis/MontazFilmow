#ifndef PackageDir
  #error PackageDir is required
#endif
#define ProductName "Montaż Filmów"
#define ProductVersion "1.0.0-rc.1"

[Setup]
SetupIconFile=..\assets\MontazFilmow.ico
AppId={{936E8D75-39EC-4482-BC90-8F932820B38F}
AppName={#ProductName}
AppVersion={#ProductVersion}
VersionInfoVersion=1.0.0.0
VersionInfoProductVersion=1.0.0.0
VersionInfoTextVersion={#ProductVersion}
VersionInfoProductTextVersion={#ProductVersion}
AppPublisher=Projekt Montaż Filmów
DefaultDirName={localappdata}\Programs\Montaz Filmow
DefaultGroupName={#ProductName}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
DisableProgramGroupPage=no
AllowNoIcons=yes
DisableDirPage=no
OutputBaseFilename=MontazFilmow-Setup-{#ProductVersion}
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
UninstallDisplayIcon={app}\MontazFilmow.exe

[Languages]
Name: "polish"; MessagesFile: "compiler:Languages\Polish.isl"

[Files]
Source: "{#PackageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#ProductName}"; Filename: "{app}\MontazFilmow.exe"; WorkingDir: "{app}"
