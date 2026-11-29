; RemoteFlash Inno Setup installer script.
; Packages the portable layout produced in build/win-release/bin (post windeployqt).
;
; Usage:
;   ISCC.exe /DBuildHash=<shortsha> [/DAppVersion=0.1.0] [/O<outdir>] remoteflash.iss
;
; The output is remoteflash-alpha-<hash>-setup.exe. Pre-release builds are all
; labelled "alpha"; once the project is released this becomes the version channel.

#define AppName "RemoteFlash"
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef BuildHash
  #define BuildHash "local"
#endif
#ifndef BinDir
  #define BinDir SourcePath + "..\..\build\win-release\bin"
#endif
#define Channel "alpha"

[Setup]
; Random but fixed AppId - never change it or upgrades stop detecting prior installs.
AppId={{91A6EDD5-3585-435F-A51C-D76504FC63FD}
AppName={#AppName}
AppVersion={#AppVersion}.{#BuildHash}
AppVerName={#AppName} {#Channel} {#AppVersion} ({#BuildHash})
VersionInfoVersion=0.1.0.0
VersionInfoDescription={#AppName} {#channel} build {#BuildHash}
AppPublisher=RemoteFlash
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
OutputBaseFilename=remoteflash-alpha-{#BuildHash}-setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
UninstallDisplayIcon={app}\remoteflash.exe
SetupIconFile=..\..\control\appicon.ico
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
; The whole portable layout: Qt DLLs, plugins, qml/ module tree, ffmpeg/sodium DLLs.
; Test binaries and relay servers are Linux/Docker concerns and never ship on Windows.
Source: "{#BinDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion; \
  Excludes: "*.txt,*.log,*.err,*.out,remoteflash_tests.exe,remoteflash_master.exe,remoteflash_forwarder.exe,vc_redist.x64.exe,*.ilk,*.pdb"
#if FileExists(BinDir + "\vc_redist.x64.exe")
Source: "{#BinDir}\vc_redist.x64.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall
#endif

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\remoteflash.exe"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\remoteflash.exe"; Tasks: desktopicon

[Run]
#if FileExists(BinDir + "\vc_redist.x64.exe")
; MSVC runtime is not bundled as loose DLLs (windeployqt --no-compiler-runtime).
; vc_redist is idempotent: /install on a present runtime is a fast no-op repair.
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing Visual C++ runtime..."; Flags: waituntilterminated
#endif
Filename: "{app}\remoteflash.exe"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent
