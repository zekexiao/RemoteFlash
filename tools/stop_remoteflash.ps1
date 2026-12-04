<#
.SYNOPSIS
Stops every remoteflash process and service before a build.

.DESCRIPTION
The host service runs as LocalSystem and keeps its binaries open, so a normal user
cannot overwrite them. The service can only be stopped by an administrator, therefore
this script re-launches itself through UAC when elevation is needed.
#>
[CmdletBinding()]
param()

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

$services = Get-RemoteflashServices
$processes = Get-RemoteflashProcesses

if ($services.Count -eq 0 -and $processes.Count -eq 0) {
    exit 0
}

# For a normal user, processes owned by another account (the LocalSystem service and
# its hosts) have no Path, and a service cannot be stopped without elevation.
$needsAdministrator = $services.Count -gt 0 -or
    @($processes | Where-Object { -not $_.Path }).Count -gt 0

if ($needsAdministrator -and -not (Test-Administrator)) {
    Write-Host 'Elevating to stop the remoteflash service...'
    try {
        $child = Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -PassThru -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass',
            '-File', ('"{0}"' -f $PSCommandPath))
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
    Write-Host ('Still running: {0}. Run dobuild.ps1 as administrator.' -f $names)
    exit 1
}

exit 0
