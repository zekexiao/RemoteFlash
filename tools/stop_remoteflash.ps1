<#
.SYNOPSIS
Closes running remoteflash processes, optionally including the installed service.

.DESCRIPTION
Without -IncludeService this only closes processes owned by the current user, which
never needs elevation. The installed service runs as LocalSystem and keeps its own
binary open, so only an administrator can stop it; -IncludeService re-launches this
script through UAC when that is actually necessary.

dobuild.ps1 calls this first without -IncludeService after a build fails on a locked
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

# Processes owned by another account (the LocalSystem service and the host it
# starts) have no Path for a normal user, and Stop-Process cannot touch them
# without elevation. The service stops its host itself when the last control
# center disconnects, so they normally disappear on their own.
function Get-SystemProcesses {
    return @(Get-RemoteflashProcesses | Where-Object { -not $_.Path })
}

$services = if ($IncludeService) { Get-RemoteflashServices } else { @() }

if ($services.Count -eq 0 -and (Get-RemoteflashProcesses).Count -eq 0) {
    exit 0
}

if ($IncludeService -and -not (Test-Administrator) -and
    ($services.Count -gt 0 -or (Get-SystemProcesses).Count -gt 0)) {
    Write-Host 'Elevating to stop the remoteflash service...'
    try {
        $child = Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -PassThru -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass',
            '-File', ('"{0}"' -f $PSCommandPath), '-IncludeService')
    } catch {
        Write-Host 'Failed to elevate. Run dobuild.ps1 as administrator to stop the remoteflash service.'
        exit 1
    }
    if ($child.ExitCode -ne 0) {
        Write-Host 'Failed to stop the remoteflash service. Run dobuild.ps1 as administrator.'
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
while ($true) {
    $remaining = Get-RemoteflashProcesses
    if ($remaining.Count -eq 0) {
        break
    }
    foreach ($process in $remaining) {
        if (-not $process.Path -and -not (Test-Administrator)) {
            # Owned by the service; -IncludeService already stopped the service,
            # and without it the service reaps this host. An elevated run can
            # terminate it directly.
            continue
        }
        Write-Host ('Closing {0} (pid {1})...' -f $process.ProcessName, $process.Id)
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
    if ([DateTime]::UtcNow -ge $deadline) {
        break
    }
    Start-Sleep -Milliseconds 200
}

$leftover = Get-RemoteflashProcesses
if ($leftover.Count -gt 0) {
    $names = ($leftover | ForEach-Object { $_.ProcessName }) -join ', '
    if (-not $IncludeService -and (Get-SystemProcesses).Count -eq $leftover.Count) {
        # Only the service-owned host is left. It exits once the last control
        # center disconnects; dobuild.ps1 retries with -IncludeService if its
        # binary is still locked.
        Write-Host ('Still running (owned by the service): {0}' -f $names)
        exit 0
    }
    Write-Host ('Still running: {0}. Run dobuild.ps1 as administrator.' -f $names)
    exit 1
}

exit 0
