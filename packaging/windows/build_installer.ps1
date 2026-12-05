# Builds a RemoteFlash installer with Inno Setup.
# Expects build/win-release/bin to be already built (CMake binaries plus the
# published Avalonia client).
# Usage: powershell -File packaging/windows/build_installer.ps1 [-Hash abc1234] [-Version 0.1.0] [-Channel alpha|release]
# Prints the installer path on success so CI can attach it as an artifact.
param(
  [string]$Hash = "",
  [string]$Version = "",
  [string]$Channel = "alpha"
)

$ErrorActionPreference = "Stop"
$root = Resolve-Path "$PSScriptRoot\..\.."

if (-not (Test-Path "$root\build\win-release\bin\remoteflash.exe")) {
  throw "build/win-release/bin/remoteflash.exe not found - build the project first."
}

if (-not $Hash) {
  $Hash = git -C $root rev-parse --short HEAD 2>$null
  if (-not $Hash) { $Hash = "local" }
}

# The root CMakeLists.txt is the single source of truth for the version.
if (-not $Version) {
  $match = Select-String -Path "$root\CMakeLists.txt" -Pattern '^project\(remoteflash VERSION (\d+\.\d+\.\d+)' | Select-Object -First 1
  if (-not $match) { throw "cannot read the project version from CMakeLists.txt" }
  $Version = $match.Matches[0].Groups[1].Value
}

# Alpha builds are keyed by commit so every main build is distinct; releases
# are keyed by version so the download name matches the tag.
if ($Channel -eq "alpha") {
  $outputBase = "remoteflash-alpha-$Hash-setup"
} else {
  $outputBase = "remoteflash-$Version-setup"
}

$iscc = "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) {
  throw "Inno Setup 6 not found at '$iscc'. Install from https://jrsoftware.org/isdl.php"
}

& $iscc /DBuildHash=$Hash /DAppVersion=$Version /DChannel=$Channel /DOutputBase=$outputBase "$PSScriptRoot\remoteflash.iss" | Out-Host
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }

$setup = Get-Item "$PSScriptRoot\Output\$outputBase.exe"
$sha = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLower()
Set-Content -Path "$($setup.FullName).sha256" -Value "$sha  $($setup.Name)"
Write-Host "channel:   $Channel"
Write-Host "version:   $Version"
Write-Host "installer: $($setup.FullName)"
Write-Host "sha256:    $sha"

# Only the path goes to the pipeline; the log lines above stay on the host.
Write-Output $setup.FullName
