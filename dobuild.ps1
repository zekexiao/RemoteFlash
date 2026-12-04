<#
.SYNOPSIS
Builds the win-release presets and runs the test suite.

.DESCRIPTION
Closes every remoteflash process and service first, imports the Visual Studio x64
environment, then runs cmake and ctest. Output is written to build_log.txt next to
this script. Exits with the first failing command's exit code.
#>
[CmdletBinding()]
param(
    [string]$VCVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
)

$ErrorActionPreference = 'Stop'
# PowerShell 7.3+ turns native stderr into terminating errors under the stop preference.
$PSNativeCommandUseErrorActionPreference = $false

Push-Location $PSScriptRoot
try {
    $logPath = Join-Path $PSScriptRoot 'build_log.txt'

    & (Join-Path $PSScriptRoot 'tools\stop_remoteflash.ps1')
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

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

    cmake --build --preset win-release *> $logPath
    $code = $LASTEXITCODE
    if ($code -ne 0) {
        exit $code
    }

    ctest --preset win-release *>> $logPath
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
