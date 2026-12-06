#Requires -Version 5.1
<#
.SYNOPSIS
    Builds, tests and publishes RemoteFlash for Windows x64.

.DESCRIPTION
    Runs the win-release CMake preset inside the MSVC x64 environment, runs
    CTest and publishes the Avalonia desktop client to build\win-release\app.
    Every step is echoed to the console and written to build_log.txt.

    A running remoteflash process keeps its executable mapped, so a failed
    link (LNK1104/LNK1168) or publish (MSB3021/MSB3026/MSB3027) is retried
    after closing the processes of the current user. The installed service
    runs as LocalSystem and is only stopped when -Elevate is passed; otherwise
    the build fails and asks you to stop the service first.

.PARAMETER VCVars
    Path to vcvars64.bat. Auto-detected through vswhere when omitted.

.PARAMETER Configure
    Re-run "cmake --preset win-release" even when a CMake cache exists.

.PARAMETER SkipTests
    Do not run CTest.

.PARAMETER SkipAvalonia
    Build only the C++ targets and skip the Avalonia publish.

.PARAMETER NoAot
    Publish the Avalonia client as a normal JIT build instead of NativeAOT.
    Slower startup and ~200 managed DLLs, but no C++ linker or AOT compile
    step; useful when diagnosing an AOT-only failure.

.PARAMETER Installer
    Build the Inno Setup installer after publishing. Requires the publish.

.PARAMETER Elevate
    Allow a UAC prompt to stop the installed service when it holds a binary.

.PARAMETER Channel
    Installer channel: alpha (commit-keyed) or release (version-keyed).

.PARAMETER Version
    Installer version. Defaults to the version in CMakeLists.txt.

.EXAMPLE
    .\build.ps1 -Configure -Installer

.EXAMPLE
    .\build.ps1 -SkipAvalonia -SkipTests
#>
[CmdletBinding()]
param(
    [string]$VCVars = '',
    [switch]$Configure,
    [switch]$SkipTests,
    [switch]$SkipAvalonia,
    [switch]$NoAot,
    [switch]$Installer,
    [switch]$Elevate,
    [ValidateSet('alpha', 'release')]
    [string]$Channel = 'alpha',
    [string]$Version = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# PowerShell 7.3+ turns native stderr into a terminating error under 'Stop'.
# Exit codes are checked explicitly below, so keep native errors non-fatal.
if (Test-Path Variable:\PSNativeCommandUseErrorActionPreference) {
    $PSNativeCommandUseErrorActionPreference = $false
}

$script:Root            = $PSScriptRoot
$script:BuildDir        = Join-Path $script:Root 'build\win-release'
$script:CachePath       = Join-Path $script:BuildDir 'CMakeCache.txt'
$script:PublishDir      = Join-Path $script:BuildDir 'app'
$script:LogPath         = Join-Path $script:Root 'build_log.txt'
$script:StopScript      = Join-Path $script:Root 'tools\stop_remoteflash.ps1'
$script:InstallerScript = Join-Path $script:Root 'tools\installer\build_installer.ps1'
$script:LogWriter       = $null
$script:Utf8NoBom       = [System.Text.UTF8Encoding]::new($false)
$script:StartedAt       = Get-Date

function Initialize-Log {
    $script:LogWriter = [System.IO.StreamWriter]::new(
        $script:LogPath,
        $false,
        $script:Utf8NoBom)
    $script:LogWriter.AutoFlush = $true
}

function Write-Log {
    param(
        [AllowEmptyString()]
        [string]$Message,
        [ConsoleColor]$Color
    )
    if ($PSBoundParameters.ContainsKey('Color')) {
        Write-Host -Object $Message -ForegroundColor $Color
    } else {
        Write-Host -Object $Message
    }
    if ($null -ne $script:LogWriter) {
        $script:LogWriter.WriteLine($Message)
    }
}

function Write-Step {
    param([Parameter(Mandatory)][string]$Text)
    Write-Log ''
    Write-Log ('==> {0}' -f $Text) -Color Cyan
}

# Failures carry the failing command's exit code so the script can exit with
# it instead of collapsing everything to 1.
function New-BuildException {
    param(
        [Parameter(Mandatory)][string]$Message,
        [int]$ExitCode = 1
    )
    $exception = [System.Exception]::new($Message)
    $exception.Data['ExitCode'] = $ExitCode
    return $exception
}

function Assert-Success {
    param(
        [Parameter(Mandatory)]$Result,
        [Parameter(Mandatory)][string]$What
    )
    if ($Result.ExitCode -ne 0) {
        throw (New-BuildException ('{0} failed with exit code {1}. See {2}.' -f $What, $Result.ExitCode, $script:LogPath) $Result.ExitCode)
    }
}

function Assert-CommandAvailable {
    param([Parameter(Mandatory)][string]$Name)
    if (-not (Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue)) {
        throw (New-BuildException ("{0} was not found on PATH." -f $Name))
    }
}

# Runs an executable with inherited console output, teeing every line to the
# log. The captured lines let the callers decide whether a failure was caused
# by a locked binary. Native stderr is kept non-terminating on purpose: the
# compiler writes warnings there and the exit code is the source of truth.
#
# PowerShell decodes redirected native output with [Console]::OutputEncoding,
# which is the ANSI code page (cp936 on a Chinese Windows). dotnet and MSBuild
# always write UTF-8 when redirected, so their Chinese messages would come out
# as mojibake; pass -Utf8Output for those and keep the system code page for
# CMake, CTest and the MSVC tools, which write that code page.
function Invoke-Native {
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [string[]]$Arguments = @(),
        [switch]$Utf8Output
    )
    Write-Step ($FilePath + ' ' + ($Arguments -join ' '))

    $lines = New-Object 'System.Collections.Generic.List[string]'
    $exitCode = 0
    # StrictMode treats $LASTEXITCODE as unset until a native command ran;
    # default it so a PowerShell-based $FilePath cannot trip the read below.
    $LASTEXITCODE = 0
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    # Hosts without a console (CI) throw from the setter; the inherited
    # decoding is the best available there, so just build on.
    $previousEncoding = $null
    if ($Utf8Output) {
        try {
            $previousEncoding = [Console]::OutputEncoding
            [Console]::OutputEncoding = $script:Utf8NoBom
        } catch {
            $previousEncoding = $null
        }
    }
    try {
        & $FilePath @Arguments 2>&1 | ForEach-Object {
            $line = [string]$_
            [void]$lines.Add($line)
            Write-Log $line
        }
        $exitCode = $LASTEXITCODE
    } finally {
        if ($null -ne $previousEncoding) {
            try {
                [Console]::OutputEncoding = $previousEncoding
            } catch {
                # The console went away mid-build; nothing left to restore.
            }
        }
        $ErrorActionPreference = $previous
    }

    return [pscustomobject]@{
        ExitCode = $exitCode
        Lines    = $lines
    }
}

function Get-OutputText {
    param($Lines)
    if ($null -eq $Lines) {
        return ''
    }
    return ($Lines -join "`n")
}

# link.exe reports LNK1104/LNK1168 when it cannot replace an executable that is
# still loaded. Match the remoteflash output names so an unrelated missing file
# is not mistaken for a lock.
function Test-LockedBuild {
    param($Lines)
    return (Get-OutputText $Lines) -match 'LNK(?:1104|1168)[^\r\n]*remoteflash_[^\r\n]*\.exe'
}

function Test-LockedPublish {
    param($Lines)
    return (Get-OutputText $Lines) -match 'being used by another process|The process cannot access the file|MSB30(?:21|26|27)'
}

function Resolve-VCVars {
    param([string]$Path)
    if ($Path) {
        if (-not (Test-Path -LiteralPath $Path)) {
            throw (New-BuildException ("vcvars64.bat was not found: {0}" -f $Path))
        }
        return (Resolve-Path -LiteralPath $Path).Path
    }

    # vcvars64.bat moves between Visual Studio editions and versions; let
    # vswhere pick the newest installation that has the C++ x64 tools.
    $vswhereRoot = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
    if ($vswhereRoot) {
        $vswhere = Join-Path $vswhereRoot 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (Test-Path -LiteralPath $vswhere) {
            # Run vswhere to completion before picking a line: piping into
            # Select-Object -First 1 stops the pipeline early, and under
            # Set-StrictMode reading $LASTEXITCODE before it is assigned throws.
            $installs = @(& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)
            if ($LASTEXITCODE -eq 0 -and $installs.Count -gt 0) {
                $candidate = Join-Path $installs[0].Trim() 'VC\Auxiliary\Build\vcvars64.bat'
                if (Test-Path -LiteralPath $candidate) {
                    return $candidate
                }
            }
        }
    }

    $fallback = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $fallback) {
        return $fallback
    }

    throw (New-BuildException 'No MSVC x64 environment was found. Install the Visual Studio C++ workload or pass -VCVars.')
}

function Import-MsvcEnvironment {
    param([string]$Path)
    $vcvars = Resolve-VCVars -Path $Path
    Write-Step ('Importing the MSVC x64 environment from {0}' -f $vcvars)

    # vcvars64.bat exports through `set`; run it in cmd and import the result.
    $environment = & cmd.exe /d /c ('call "{0}" >nul 2>&1 && set' -f $vcvars)
    if ($LASTEXITCODE -ne 0 -or -not $environment) {
        throw (New-BuildException ('Failed to import the MSVC environment from {0}.' -f $vcvars))
    }
    foreach ($entry in $environment) {
        if ($entry -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2])
        }
    }

    if (-not (Get-Command cl.exe -CommandType Application -ErrorAction SilentlyContinue)) {
        throw (New-BuildException ('The MSVC environment from {0} does not contain cl.exe.' -f $vcvars))
    }
}

# The preset's toolchain file is "$env{VCPKG_ROOT}/scripts/...", so a missing
# variable only shows up as an obscure CMake error. Resolve it up front and try
# the usual locations before giving up.
function Resolve-VcpkgRoot {
    $root = [Environment]::GetEnvironmentVariable('VCPKG_ROOT')
    if ($root -and (Test-Path -LiteralPath (Join-Path $root 'scripts\buildsystems\vcpkg.cmake'))) {
        return
    }

    $candidates = New-Object 'System.Collections.Generic.List[string]'
    $vcpkg = Get-Command vcpkg.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($vcpkg) {
        [void]$candidates.Add((Split-Path -Parent $vcpkg.Source))
    }
    [void]$candidates.Add('C:\vcpkg')

    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'scripts\buildsystems\vcpkg.cmake')) {
            [Environment]::SetEnvironmentVariable('VCPKG_ROOT', $candidate)
            Write-Log ("VCPKG_ROOT was not set; using {0}." -f $candidate) -Color Yellow
            return
        }
    }

    throw (New-BuildException 'VCPKG_ROOT is not set and no vcpkg checkout was found. Point $env:VCPKG_ROOT at a vcpkg checkout.')
}

function Invoke-Configure {
    Resolve-VcpkgRoot
    $result = Invoke-Native -FilePath 'cmake' -Arguments @('--preset', 'win-release')
    Assert-Success -Result $result -What 'CMake configure'
}

function Invoke-StopProcesses {
    param([switch]$IncludeService)
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script:StopScript)
    if ($IncludeService) {
        $arguments += '-IncludeService'
    }
    $result = Invoke-Native -FilePath 'powershell.exe' -Arguments $arguments
    if ($result.ExitCode -ne 0) {
        throw (New-BuildException ('Stopping remoteflash processes failed with exit code {0}.' -f $result.ExitCode) $result.ExitCode)
    }
}

function Invoke-Build {
    $arguments = @('--build', '--preset', 'win-release')
    $result = Invoke-Native -FilePath 'cmake' -Arguments $arguments
    if ($result.ExitCode -eq 0) {
        return
    }

    if (Test-LockedBuild $result.Lines) {
        Write-Log 'A remoteflash binary is locked; closing the current user''s processes...' -Color Yellow
        Invoke-StopProcesses
        $result = Invoke-Native -FilePath 'cmake' -Arguments $arguments
        if ($result.ExitCode -eq 0) {
            return
        }
    }

    if (Test-LockedBuild $result.Lines) {
        if (-not $Elevate) {
            throw (New-BuildException ('A remoteflash binary is still locked by the installed service. Stop the remoteflash service and run again, or pass -Elevate to stop it through UAC.') $result.ExitCode)
        }
        Write-Log 'The installed service still holds the binary; stopping it through UAC...' -Color Yellow
        Invoke-StopProcesses -IncludeService
        $result = Invoke-Native -FilePath 'cmake' -Arguments $arguments
        if ($result.ExitCode -eq 0) {
            return
        }
    }

    Assert-Success -Result $result -What 'Build'
}

function Invoke-Tests {
    Assert-CommandAvailable 'ctest'
    $result = Invoke-Native -FilePath 'ctest' -Arguments @('--preset', 'win-release', '--output-on-failure')
    Assert-Success -Result $result -What 'CTest'
}

function Resolve-Dotnet {
    $command = Get-Command dotnet -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) {
        return $command.Source
    }

    # `dotnet` on PATH wins; DOTNET_ROOT and the per-user install are fallbacks.
    $candidates = New-Object 'System.Collections.Generic.List[string]'
    $dotnetRoot = [Environment]::GetEnvironmentVariable('DOTNET_ROOT')
    if ($dotnetRoot) {
        [void]$candidates.Add((Join-Path $dotnetRoot 'dotnet.exe'))
    }
    $profile = [Environment]::GetEnvironmentVariable('USERPROFILE')
    if ($profile) {
        [void]$candidates.Add((Join-Path $profile '.dotnet\dotnet.exe'))
    }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate) {
            return $candidate
        }
    }
    return $null
}

# dotnet publish does not delete files the project no longer produces, so the
# publish directory is cleared first. A running client locks it; close the
# current user's processes once and retry.
function Clear-PublishDir {
    if (-not (Test-Path -LiteralPath $script:PublishDir)) {
        return
    }
    try {
        Remove-Item -LiteralPath $script:PublishDir -Recurse -Force -ErrorAction Stop
    } catch {
        Write-Log 'The publish directory is locked; closing running processes...' -Color Yellow
        Invoke-StopProcesses
        Remove-Item -LiteralPath $script:PublishDir -Recurse -Force -ErrorAction Stop
    }
}

function Invoke-AvaloniaPublish {
    $dotnet = Resolve-Dotnet
    if (-not $dotnet) {
        throw (New-BuildException 'dotnet was not found. Install the .NET 11 SDK or pass -SkipAvalonia.')
    }

    $project = Join-Path $script:Root 'avalonia\src\RemoteFlash.Desktop\RemoteFlash.Desktop.csproj'
    $arguments = @(
        'publish', $project,
        '-c', 'Release',
        '-r', 'win-x64',
        '--self-contained', 'true',
        '-o', $script:PublishDir
    )
    if ($NoAot) {
        Write-Log 'Publishing without NativeAOT (-NoAot).' -Color Yellow
        $arguments += '-p:PublishAot=false'
    }

    Clear-PublishDir
    $result = Invoke-Native -FilePath $dotnet -Arguments $arguments -Utf8Output
    if ($result.ExitCode -ne 0 -and (Test-LockedPublish $result.Lines)) {
        Write-Log 'The publish output is locked; closing running processes...' -Color Yellow
        Invoke-StopProcesses
        Clear-PublishDir
        $result = Invoke-Native -FilePath $dotnet -Arguments $arguments -Utf8Output
    }
    Assert-Success -Result $result -What 'Avalonia publish'

    $exe = Join-Path $script:PublishDir 'remoteflash.exe'
    if (-not (Test-Path -LiteralPath $exe)) {
        throw (New-BuildException ("The publish finished but {0} is missing." -f $exe))
    }
}

function Invoke-InstallerBuild {
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script:InstallerScript, '-Channel', $Channel)
    if ($Version) {
        $arguments += @('-Version', $Version)
    }

    $result = Invoke-Native -FilePath 'powershell.exe' -Arguments $arguments
    if ($result.ExitCode -ne 0) {
        throw (New-BuildException ('The installer build failed with exit code {0}. See {1}.' -f $result.ExitCode, $script:LogPath) $result.ExitCode)
    }

    # build_installer.ps1 prints the setup path as its last pipeline object.
    $setup = $null
    foreach ($line in $result.Lines) {
        if ($line -match '\.exe$' -and (Test-Path -LiteralPath $line -PathType Leaf)) {
            $setup = $line
        }
    }
    if (-not $setup) {
        throw (New-BuildException 'The installer script did not report a setup path.')
    }
    Write-Log ("installer: {0}" -f $setup) -Color Green
}

Push-Location -LiteralPath $script:Root
try {
    Initialize-Log
    Write-Log ('RemoteFlash build started {0}' -f $script:StartedAt.ToString('yyyy-MM-dd HH:mm:ss'))
    Write-Log ("root: {0}" -f $script:Root)

    if ($Installer -and $SkipAvalonia) {
        throw (New-BuildException '-Installer needs the Avalonia publish; drop -SkipAvalonia or -Installer.')
    }

    # A pinned MSBuildSDKsPath that points at a different SDK than the dotnet
    # host would use makes MSBuild load one SDK's targets with another SDK's
    # task assemblies (MSB4062) after an SDK update. A pin that does point at
    # the host's own SDK has to stay: some installs (the Scoop SDK here) only
    # resolve Microsoft.NET.Sdk through it, and dropping it makes every dotnet
    # call fail with MSB4236.
    $pinnedSdk = [Environment]::GetEnvironmentVariable('MSBuildSDKsPath')
    if ($pinnedSdk) {
        $ownSdk = $null
        if ($dotnetHost = Resolve-Dotnet) {
            $ownSdk = Join-Path (Split-Path -Parent $dotnetHost) 'sdk'
        }
        $keepPin = $false
        if ($ownSdk -and (Test-Path -LiteralPath $pinnedSdk)) {
            $pinRoot = Split-Path -Parent (Split-Path -Parent $pinnedSdk)
            $keepPin = [IO.Path]::GetFullPath($pinRoot) -eq [IO.Path]::GetFullPath($ownSdk)
        }
        if (-not $keepPin) {
            Write-Log ("Ignoring the pinned MSBuildSDKsPath ({0}); dotnet resolves its own SDK." -f $pinnedSdk) -Color Yellow
            [Environment]::SetEnvironmentVariable('MSBuildSDKsPath', $null)
        }
    }

    Import-MsvcEnvironment -Path $VCVars
    Assert-CommandAvailable 'cmake'

    if ($Configure -or -not (Test-Path -LiteralPath $script:CachePath)) {
        Invoke-Configure
    } else {
        Write-Log 'CMake cache found; skipping configure (-Configure forces it).' -Color DarkGray
    }

    Invoke-Build

    if ($SkipTests) {
        Write-Log 'Skipping tests (-SkipTests).' -Color DarkGray
    } else {
        Invoke-Tests
    }

    if ($SkipAvalonia) {
        Write-Log 'Skipping the Avalonia publish (-SkipAvalonia).' -Color DarkGray
    } else {
        Invoke-AvaloniaPublish
        if ($Installer) {
            Invoke-InstallerBuild
        }
    }

    $elapsed = (Get-Date) - $script:StartedAt
    Write-Log ''
    Write-Log ('Build succeeded in {0:n1}s.' -f $elapsed.TotalSeconds) -Color Green
    if (-not $SkipAvalonia) {
        Write-Log ("client: {0}" -f (Join-Path $script:PublishDir 'remoteflash.exe'))
    }
    exit 0
} catch {
    $exitCode = 1
    if ($_.Exception.Data.Contains('ExitCode')) {
        $exitCode = [int]$_.Exception.Data['ExitCode']
    }
    Write-Log ''
    Write-Log ('ERROR: {0}' -f $_.Exception.Message) -Color Red
    Write-Log ("Full log: {0}" -f $script:LogPath)
    exit $exitCode
} finally {
    if ($null -ne $script:LogWriter) {
        $script:LogWriter.Dispose()
        $script:LogWriter = $null
    }
    Pop-Location
}
