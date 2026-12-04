<#
.SYNOPSIS
Builds the win-release presets and runs the test suite.

.DESCRIPTION
Imports the Visual Studio x64 environment, then runs cmake and ctest. A running
remoteflash binary is locked by the loader, so a build that fails with LNK1104 or
LNK1168 is retried after closing the processes; the installed service is stopped
through UAC only when its own binary is still locked. Output is written to build_log.txt next
to this script. Exits with the first failing command's exit code.
#>
[CmdletBinding()]
param(
    [string]$VCVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
)

$ErrorActionPreference = 'Stop'
# PowerShell 7.3+ turns native stderr into terminating errors under the stop preference.
$PSNativeCommandUseErrorActionPreference = $false

function Invoke-Build([string]$logPath) {
    cmake --build --preset win-release *> $logPath
    return $LASTEXITCODE
}

# link.exe reports LNK1104 (or LNK1168) when it cannot rewrite an executable
# that a running process still has loaded. Match the remoteflash output name so
# a genuinely missing library is not retried.
function Test-LockedBinary([string]$logPath) {
    if (-not (Test-Path -LiteralPath $logPath)) {
        return $false
    }
    $log = Get-Content -LiteralPath $logPath -Raw -ErrorAction SilentlyContinue
    return $log -match "LNK(?:1104|1168)[^\r\n]*remoteflash_[^\r\n]*\.exe"
}

Push-Location $PSScriptRoot
try {
    $logPath = Join-Path $PSScriptRoot 'build_log.txt'
    $stopScript = Join-Path $PSScriptRoot 'tools\stop_remoteflash.ps1'

    if (-not (Test-Path -LiteralPath $VCVars)) {
        throw "Visual Studio environment script not found: $VCVars"
    }
    # vcvars64.bat exports the toolchain through `set`; import it into this session.
    $environment = & cmd.exe /d /c "`"$VCVars`" >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0 -or -not $environment) {
        throw "Failed to import the Visual Studio environment from $VCVars"
    }
    foreach ($line in $environment) {
        if ($line -match '^([^=]+)=(.*)$') {
            Set-Item -Path ('env:' + $Matches[1]) -Value $Matches[2]
        }
    }

    $code = Invoke-Build $logPath
    if ($code -ne 0 -and (Test-LockedBinary $logPath)) {
        Write-Host 'A remoteflash binary is locked; closing running processes...'
        & $stopScript
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        $code = Invoke-Build $logPath
    }
    if ($code -ne 0 -and (Test-LockedBinary $logPath)) {
        Write-Host 'The service binary is still locked; stopping the service...'
        & $stopScript -IncludeService
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        $code = Invoke-Build $logPath
    }
    if ($code -ne 0) {
        exit $code
    }

    ctest --preset win-release *>> $logPath
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
