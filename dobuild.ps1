<#
.SYNOPSIS
Configures/builds the win-release presets, publishes the Avalonia client and
optionally builds the Windows installer.

.DESCRIPTION
Imports the Visual Studio x64 environment (auto-detecting the installation
when the default path is absent), then runs cmake, ctest and the Avalonia
desktop publish. A running remoteflash binary is locked by the loader, so a
build that fails with LNK1104 or LNK1168 is retried after closing the
processes owned by the current user; that never needs elevation. The installed
service runs as LocalSystem and can only be stopped by an administrator, so it
is left alone unless -Elevate is passed. A locked publish output
(MSB3021/MSB3027) is handled the same way. Output is written to build_log.txt
next to this script. Exits with the first failing command's exit code.
#>
[CmdletBinding()]
param(
    [string]$VCVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat',
    # Skip the Avalonia publish when only the C++ targets are being changed.
    [switch]$SkipAvalonia,
    # Re-run cmake --preset (also automatic when there is no CMake cache yet).
    [switch]$Configure,
    # Build the Inno Setup installer after publishing.
    [switch]$Installer,
    # Allow a UAC prompt to stop the installed service when its binary is
    # locked. Off by default: stop the service yourself instead.
    [switch]$Elevate,
    [string]$Channel = 'alpha',
    [string]$Version = ''
)

$ErrorActionPreference = 'Stop'
# PowerShell 7.3+ turns native stderr into terminating errors under the stop preference.
$PSNativeCommandUseErrorActionPreference = $false

# A pinned MSBuildSDKsPath makes MSBuild load one SDK's targets with another
# SDK's task assemblies (MSB4062), and it breaks again as soon as the SDK is
# updated. dotnet resolves its own SDK, so drop the variable for this build.
if (Test-Path env:MSBuildSDKsPath) {
    Write-Host "Ignoring the pinned MSBuildSDKsPath ($env:MSBuildSDKsPath); dotnet resolves its own SDK."
    $env:MSBuildSDKsPath = $null
}

# vcvars64.bat lives under different Visual Studio editions/versions. Fall
# back to vswhere so the script also works on CI images and newer VS installs.
function Find-VCVars([string]$candidate) {
    if (Test-Path -LiteralPath $candidate) {
        return $candidate
    }
    $vswhereRoot = ${env:ProgramFiles(x86)}
    if ($vswhereRoot) {
        $vswhere = Join-Path $vswhereRoot 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (Test-Path -LiteralPath $vswhere) {
            $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            if ($install) {
                $found = Join-Path $install.Trim() 'VC\Auxiliary\Build\vcvars64.bat'
                if (Test-Path -LiteralPath $found) {
                    return $found
                }
            }
        }
    }
    return $candidate
}

function Invoke-Configure([string]$logPath) {
    cmake --preset win-release *> $logPath
    return $LASTEXITCODE
}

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

# A clean publish directory is required: dotnet publish does not delete files
# that the current project no longer produces. A running client locks the
# directory, so close processes and try once more.
function Reset-PublishDir {
    if (-not (Test-Path -LiteralPath $script:publishDir)) {
        return
    }
    try {
        Remove-Item -LiteralPath $script:publishDir -Recurse -Force
    } catch {
        Write-Host 'The Avalonia publish directory is locked; closing running processes...'
        & $script:stopScript
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        Remove-Item -LiteralPath $script:publishDir -Recurse -Force
    }
}

# dotnet publish rewrites remoteflash.exe and the runtime DLLs in place, so a
# running client fails the copy with MSB3021/MSB3027. The output is appended to
# the same log; only the last call's text is inspected for the retry decision.
function Invoke-AvaloniaPublish([string]$logPath) {
    Reset-PublishDir
    $script:publishOutput = & $script:dotnet publish avalonia/src/RemoteFlash.Desktop/RemoteFlash.Desktop.csproj `
        -c Release -r win-x64 --self-contained true -o $script:publishDir 2>&1
    $code = $LASTEXITCODE
    $script:publishOutput | Out-File -LiteralPath $logPath -Append -Encoding utf8
    return $code
}

function Test-LockedPublish {
    return ($script:publishOutput -join "`n") -match 'being used by another process|MSB30(?:21|27)'
}

Push-Location $PSScriptRoot
try {
    $logPath = Join-Path $PSScriptRoot 'build_log.txt'
    $script:stopScript = Join-Path $PSScriptRoot 'tools\stop_remoteflash.ps1'
    $script:publishDir = Join-Path $PSScriptRoot 'build\win-release\app'

    $vcvars = Find-VCVars $VCVars
    if (-not (Test-Path -LiteralPath $vcvars)) {
        throw "Visual Studio environment script not found: $VCVars (and vswhere could not locate one)"
    }
    # vcvars64.bat exports the toolchain through `set`; import it into this session.
    $environment = & cmd.exe /d /c "`"$vcvars`" >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0 -or -not $environment) {
        throw "Failed to import the Visual Studio environment from $vcvars"
    }
    foreach ($line in $environment) {
        if ($line -match '^([^=]+)=(.*)$') {
            Set-Item -Path ('env:' + $Matches[1]) -Value $Matches[2]
        }
    }

    $cache = Join-Path $PSScriptRoot 'build\win-release\CMakeCache.txt'
    if ($Configure -or -not (Test-Path -LiteralPath $cache)) {
        Write-Host 'Configuring the win-release preset...'
        $code = Invoke-Configure $logPath
        if ($code -ne 0) {
            exit $code
        }
    }

    $code = Invoke-Build $logPath
    if ($code -ne 0 -and (Test-LockedBinary $logPath)) {
        Write-Host 'A remoteflash binary is locked; closing running processes...'
        & $script:stopScript
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        $code = Invoke-Build $logPath
    }
    if ($code -ne 0 -and (Test-LockedBinary $logPath)) {
        if (-not $Elevate) {
            Write-Host 'A remoteflash binary owned by the installed service is still locked. Stop the remoteflash service and run again, or pass -Elevate to stop it through UAC.'
            exit $code
        }
        Write-Host 'The service binary is still locked; stopping the service...'
        & $script:stopScript -IncludeService
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        $code = Invoke-Build $logPath
    }
    if ($code -ne 0) {
        exit $code
    }

    # Locate the SDK for the Avalonia publish. `dotnet` on PATH wins (scoop, the
    # .NET installer and CI all put it there); DOTNET_ROOT and an older per-user
    # install under %USERPROFILE%\.dotnet are only fallbacks.
    $dotnetCommand = Get-Command dotnet -ErrorAction SilentlyContinue
    if ($dotnetCommand) {
        $script:dotnet = $dotnetCommand.Source
    }
    if (-not $script:dotnet -and $env:DOTNET_ROOT) {
        $candidate = Join-Path $env:DOTNET_ROOT 'dotnet.exe'
        if (Test-Path -LiteralPath $candidate) {
            $script:dotnet = $candidate
        }
    }
    if (-not $script:dotnet) {
        $candidate = Join-Path $env:USERPROFILE '.dotnet\dotnet.exe'
        if (Test-Path -LiteralPath $candidate) {
            $script:dotnet = $candidate
        }
    }

    ctest --preset win-release *>> $logPath
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    if ($SkipAvalonia) {
        if ($Installer) {
            Write-Host 'Skipping the installer because -SkipAvalonia leaves the publish directory stale.'
        }
        exit 0
    }
    if (-not $script:dotnet) {
        throw 'dotnet not found; install the .NET 11 SDK or pass -SkipAvalonia'
    }

    Write-Host 'Publishing the Avalonia desktop client...'
    $code = Invoke-AvaloniaPublish $logPath
    if ($code -ne 0 -and (Test-LockedPublish)) {
        Write-Host 'The Avalonia output is locked; closing running processes...'
        & $script:stopScript
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        $code = Invoke-AvaloniaPublish $logPath
    }
    if ($code -ne 0) {
        exit $code
    }

    if ($Installer) {
        Write-Host 'Building the Windows installer...'
        $setup = & (Join-Path $PSScriptRoot 'tools\installer\build_installer.ps1') -Channel $Channel -Version $Version
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
        Write-Host "installer: $setup"
    }

    exit 0
} finally {
    Pop-Location
}
