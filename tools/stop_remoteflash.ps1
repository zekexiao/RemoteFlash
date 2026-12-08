<#
.SYNOPSIS
Closes running remoteflash processes, optionally including the installed service.

.DESCRIPTION
Without -IncludeService this only closes processes owned by the current user, which
never needs elevation. The installed service runs as LocalSystem and keeps its own
binary open, so only an administrator can stop it; -IncludeService re-launches this
script through UAC when that is actually necessary.

build.ps1 calls this first without -IncludeService after a build fails on a locked
output, and only escalates with -IncludeService when the service binary is the one
still locked. A build that does not relink anything therefore never prompts for UAC.
#>
[CmdletBinding()]
param(
    [switch]$IncludeService
)

$ErrorActionPreference = 'Stop'
$processNames = 'remoteflash*'
$serviceNames = 'remoteflash*'

function Test-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal $identity
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-RemoteflashServices {
    return @(Get-Service -Name $serviceNames -ErrorAction SilentlyContinue |
        Where-Object { $_.Status -ne 'Stopped' })
}

function Get-RemoteflashProcesses {
    return @(Get-Process -Name $processNames -ErrorAction SilentlyContinue)
}

$services = @(if ($IncludeService) { Get-RemoteflashServices })
$processes = @(Get-RemoteflashProcesses)
if ($services.Count -eq 0 -and $processes.Count -eq 0) {
    exit 0
}

if ($IncludeService -and ($services.Count -gt 0 -or ($processes | Where-Object { -not $_.Path })) -and
    -not (Test-Administrator)) {
    Write-Host 'Elevating to stop the remoteflash service...'
    try {
        $child = Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -PassThru -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass',
            '-File', ('"{0}"' -f $PSCommandPath), '-IncludeService')
    } catch {
        Write-Host 'Failed to elevate. Run build.ps1 as administrator to stop the remoteflash service.'
        exit 1
    }
    if ($child.ExitCode -ne 0) {
        Write-Host 'Failed to stop the remoteflash service. Run build.ps1 as administrator.'
    }
    exit $child.ExitCode
}

foreach ($service in $services) {
    Write-Host ('Stopping service {0}...' -f $service.Name)
    try {
        Stop-Service -Name $service.Name -Force -ErrorAction Stop
    } catch {
        Write-Warning ('Failed to stop service {0}: {1}' -f $service.Name, $_.Exception.Message)
    }
}

$deadline = [DateTime]::UtcNow.AddSeconds(5)
$remaining = @(Get-RemoteflashProcesses)
while ($remaining.Count -gt 0) {
    foreach ($process in $remaining) {
        # Service-owned processes have no Path for a normal user.
        if (-not $process.Path -and -not (Test-Administrator)) {
            continue
        }
        Write-Host ('Closing {0} (pid {1})...' -f $process.ProcessName, $process.Id)
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
    if ([DateTime]::UtcNow -ge $deadline) {
        break
    }
    Start-Sleep -Milliseconds 200
    $remaining = @(Get-RemoteflashProcesses)
}

$leftover = @(Get-RemoteflashProcesses)
if ($leftover.Count -gt 0) {
    $names = ($leftover | ForEach-Object { $_.ProcessName }) -join ', '
    if (-not $IncludeService -and -not ($leftover | Where-Object { $_.Path })) {
        # Only the service-owned host is left. It exits once the last control
        # center disconnects; build.ps1 retries with -IncludeService if its
        # binary is still locked.
        Write-Host ('Still running (owned by the service): {0}' -f $names)
        exit 0
    }
    Write-Host ('Still running: {0}. Run build.ps1 as administrator.' -f $names)
    exit 1
}

exit 0
