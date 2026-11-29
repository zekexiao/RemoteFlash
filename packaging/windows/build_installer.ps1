# Builds the RemoteFlash alpha installer locally with Inno Setup.
# Expects build/win-release/bin to be already built (windeployqt has run).
# Usage: powershell -File packaging/windows/build_installer.ps1 [-Hash abc1234]
param(
  [string]$Hash = ""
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

$iscc = "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) {
  throw "Inno Setup 6 not found at '$iscc'. Install from https://jrsoftware.org/isdl.php"
}

& $iscc /DBuildHash=$Hash "$PSScriptRoot\remoteflash.iss"
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }

$setup = Get-Item "$PSScriptRoot\Output\remoteflash-alpha-$Hash-setup.exe"
$sha = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLower()
Set-Content -Path "$($setup.FullName).sha256" -Value "$sha  $($setup.Name)"
Write-Host "installer: $($setup.FullName)"
Write-Host "sha256:    $sha"
