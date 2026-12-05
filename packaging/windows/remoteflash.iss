; RemoteFlash Inno Setup installer script.
; Packages the portable layout produced in build/win-release/bin (CMake native
; binaries plus the published Avalonia client).
;
; Usage:
;   ISCC.exe /DBuildHash=<shortsha> [/DAppVersion=0.1.0] [/DChannel=alpha|release] [/DOutputBase=...] [/O<outdir>] remoteflash.iss
;
; CI drives these defines through packaging/windows/build_installer.ps1. Alpha
; builds are named remoteflash-alpha-<hash>-setup.exe; release builds are named
; remoteflash-<version>-setup.exe.

#define AppName "RemoteFlash"
#ifndef AppVersion
  #define AppVersion "0.1.1"
#endif
#ifndef BuildHash
  #define BuildHash "local"
#endif
#ifndef Channel
  #define Channel "alpha"
#endif
#ifndef BinDir
  #define BinDir SourcePath + "..\..\build\win-release\bin"
#endif
#ifndef OutputBase
  #define OutputBase "remoteflash-" + Channel + "-" + BuildHash + "-setup"
#endif

[Setup]
; Random but fixed AppId - never change it or upgrades stop detecting prior installs.
AppId={{91A6EDD5-3585-435F-A51C-D76504FC63FD}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#Channel} {#AppVersion} ({#BuildHash})
VersionInfoVersion={#AppVersion}.0
VersionInfoDescription={#AppName} {#Channel} build {#BuildHash}
AppPublisher=RemoteFlash
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
OutputBaseFilename={#OutputBase}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
UninstallDisplayIcon={app}\remoteflash.exe
SetupIconFile=..\..\avalonia\src\RemoteFlash.App\Assets\appicon.ico
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
; The service is what makes pre-login, lock-screen and UAC control work. It
; needs a machine-wide (elevated) install, so it is only offered there.
Name: "installservice"; Description: "Install the background service (remote control at logon, lock screen and UAC prompts)"; Flags: unchecked; Check: IsAdminInstallMode

[Files]
; The whole portable layout: Avalonia app, C ABI DLL, host/service, ffmpeg/sodium DLLs.
; Test binaries and relay servers are Linux/Docker concerns and never ship on Windows.
Source: "{#BinDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion; \
  Excludes: "*.txt,*.log,*.err,*.out,remoteflash_tests.exe,remoteflash_session_probe.exe,remoteflash_video_sim.exe,remoteflash_client.exe,remoteflash_master.exe,remoteflash_master.dll,remoteflash_master.deps.json,remoteflash_master.runtimeconfig.json,remoteflash_master.staticwebassets.endpoints.json,Microsoft.Data.Sqlite.dll,SQLitePCLRaw.*.dll,BouncyCastle.Cryptography.dll,web.config,runtimes\*,remoteflash_forwarder.exe,vc_redist.x64.exe,Qt6*.dll,qml\*,plugins\*,opengl32sw.dll,*.ilk,*.pdb,*.old"
#if FileExists(BinDir + "\vc_redist.x64.exe")
Source: "{#BinDir}\vc_redist.x64.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall
#endif

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\remoteflash.exe"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\remoteflash.exe"; Tasks: desktopicon

[Run]
#if FileExists(BinDir + "\vc_redist.x64.exe")
; MSVC runtime is not bundled as loose DLLs; the native host/ffi still need it.
; vc_redist is idempotent: /install on a present runtime is a fast no-op repair.
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing Visual C++ runtime..."; Flags: waituntilterminated
#endif
; Must run before the service is started: the service launches the host as
; SYSTEM with state in %ProgramData%, and preserves the installing user's
; device id / identity key / temporary password if they exist.
Filename: "{app}\remoteflash_service.exe"; Parameters: "--install"; StatusMsg: "Installing RemoteFlash service..."; Flags: runhidden waituntilterminated; Tasks: installservice
Filename: "{app}\remoteflash.exe"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
; Removes the service before the files disappear. The state directory stays:
; it holds the device identity and the password across reinstalls.
Filename: "{app}\remoteflash_service.exe"; Parameters: "--uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveRemoteFlashService"

[Code]
procedure StopServiceBeforeInstall();
var
  ResultCode: Integer;
begin
  // An upgrade must be able to replace the service binary and its running host;
  // the installer re-registers and restarts the service afterwards.
  if FileExists(ExpandConstant('{app}\remoteflash_service.exe')) then
    Exec(ExpandConstant('{app}\remoteflash_service.exe'), '--uninstall', '', SW_HIDE,
         ewWaitUntilTerminated, ResultCode);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
    StopServiceBeforeInstall();
end;
