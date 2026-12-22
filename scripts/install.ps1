#Requires -RunAsAdministrator
param(
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'
$ServiceName = 'NVGuard'
$InstallDir = 'C:\ProgramData\NVGuard'
$Root = Split-Path -Parent $PSScriptRoot
$Source = Join-Path $Root 'NVGuard\build\NVGuard.exe'
$Target = Join-Path $InstallDir 'NVGuard.exe'

if ($Uninstall) {
    $svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
    if ($svc) {
        if ($svc.Status -ne 'Stopped') {
            Stop-Service -Name $ServiceName -Force
        }
        & sc.exe delete $ServiceName | Out-Null
    }
    if (Test-Path -LiteralPath $Target) {
        Remove-Item -LiteralPath $Target -Force
    }
    Write-Output "NVGuard service removed. Config and logs remain in $InstallDir."
    exit 0
}

if (-not (Test-Path -LiteralPath $Source)) {
    throw "Build artifact not found: $Source. Run make or mingw32-make in the repository root first."
}

$svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
if ($svc -and $svc.Status -ne 'Stopped') {
    Stop-Service -Name $ServiceName -Force
}

New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
& icacls.exe $InstallDir /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' | Out-Null

Copy-Item -LiteralPath $Source -Destination $Target -Force

if ($svc) {
    & sc.exe config $ServiceName binPath= $Target start= auto | Out-Null
} else {
    New-Service -Name $ServiceName -BinaryPathName $Target -DisplayName 'NVGuard GPU Guard' -StartupType Automatic -Description 'Guards NVIDIA GPU clock limits and disables Dynamic Boost, AutoFL and DRS Platform Boost.' | Out-Null
}
& sc.exe failure $ServiceName reset= 86400 actions= restart/5000/restart/15000/restart/60000 | Out-Null

Start-Service -Name $ServiceName
Get-Service -Name $ServiceName | Format-List Name, Status, StartType
