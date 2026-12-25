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
$InstallMarker = Join-Path $InstallDir 'install.marker'
$InstallMarkerText = 'NVGuard install root'

function Invoke-Native {
    param([string]$Exe, [string[]]$Arguments, [string]$What)
    & $Exe @Arguments | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "$What failed (exit $LASTEXITCODE)" }
}

function Get-NvService {
    Get-CimInstance Win32_Service -Filter "Name = '$ServiceName'" -ErrorAction SilentlyContinue
}

function Assert-ServiceOwned {
    param($Service)
    $path = $Service.PathName
    if (-not $path) { throw "Cannot determine the image path of service $ServiceName" }
    $normalized = [IO.Path]::GetFullPath($path.Trim().Trim('"'))
    $expected = [IO.Path]::GetFullPath($Target)
    if (-not [string]::Equals($normalized, $expected, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Service $ServiceName points elsewhere ($path); refusing to modify it"
    }
}

function Assert-SafeExistingTree {
    if (-not (Test-Path -LiteralPath $InstallDir)) { return }
    $dir = Get-Item -LiteralPath $InstallDir -Force
    if (-not $dir.PSIsContainer -or (($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
        throw "Refusing to install through non-directory or reparse point: $InstallDir"
    }
    foreach ($item in @(Get-ChildItem -LiteralPath $InstallDir -Recurse -Force)) {
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
            throw "Refusing to install over reparse point: $($item.FullName)"
        }
    }
}

function Assert-TrustedInstallDir {
    if (-not (Test-Path -LiteralPath $InstallDir -PathType Container)) {
        throw "Install directory not found: $InstallDir"
    }
    $dir = Get-Item -LiteralPath $InstallDir -Force
    if (($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        throw "Refusing uninstall through reparse point: $InstallDir"
    }
    $ownerSid = (Get-Acl -LiteralPath $InstallDir).GetOwner([Security.Principal.SecurityIdentifier]).Value
    if ($ownerSid -notin @('S-1-5-32-544', 'S-1-5-18')) {
        throw "Refusing uninstall: unexpected owner $ownerSid for $InstallDir"
    }
    if (-not (Test-Path -LiteralPath $InstallMarker -PathType Leaf)) {
        throw "Refusing uninstall: installation marker is missing; install the current version before uninstalling"
    }
    $marker = Get-Item -LiteralPath $InstallMarker -Force
    if (($marker.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0 -or
        [IO.File]::ReadAllText($InstallMarker) -ne $InstallMarkerText) {
        throw "Refusing uninstall: invalid installation marker at $InstallMarker"
    }
    if (Test-Path -LiteralPath $Target) {
        $exe = Get-Item -LiteralPath $Target -Force
        if ($exe.PSIsContainer -or (($exe.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
            throw "Refusing uninstall through invalid executable path: $Target"
        }
    }
}

function Remove-NvService {
    $svc = Get-NvService
    if (-not $svc) { return }
    Assert-ServiceOwned $svc
    if ($svc.State -ne 'Stopped') {
        Stop-Service -Name $ServiceName -Force -ErrorAction Stop
    }
    Invoke-Native 'sc.exe' @('delete', $ServiceName) 'sc delete'
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 100
        if (-not (Get-NvService)) { return }
    }
    throw "Service $ServiceName is still marked for deletion"
}

if ($Uninstall) {
    Assert-TrustedInstallDir
    Remove-NvService
    if (Test-Path -LiteralPath $Target) { Remove-Item -LiteralPath $Target -Force }
    if (Test-Path -LiteralPath $InstallMarker) { Remove-Item -LiteralPath $InstallMarker -Force }
    Write-Output "NVGuard service removed. Config and logs remain in $InstallDir."
    exit 0
}

$src = Get-Item -LiteralPath $Source -Force -ErrorAction SilentlyContinue
if (-not $src -or $src.PSIsContainer -or (($src.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
    throw "Build artifact missing or invalid: $Source. Run make or mingw32-make in the repository root first."
}
Assert-SafeExistingTree
Remove-NvService

if (-not (Test-Path -LiteralPath $InstallDir)) {
    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
}
Invoke-Native 'takeown.exe' @('/F', $InstallDir, '/R', '/D', 'Y') 'takeown'
Invoke-Native 'icacls.exe' @($InstallDir, '/reset', '/T', '/C', '/Q') 'icacls reset'
Invoke-Native 'icacls.exe' @($InstallDir, '/inheritance:r', '/grant:r', '*S-1-5-18:(OI)(CI)F', '*S-1-5-32-544:(OI)(CI)F', '*S-1-5-32-545:(OI)(CI)RX') 'icacls grant'
Invoke-Native 'icacls.exe' @($InstallDir, '/setowner', '*S-1-5-32-544', '/T', '/C', '/Q') 'icacls setowner'

if (Test-Path -LiteralPath $Target) { Remove-Item -LiteralPath $Target -Force }
Copy-Item -LiteralPath $Source -Destination $Target -Force
$copied = Get-Item -LiteralPath $Target -Force
if ($copied.PSIsContainer -or (($copied.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
    throw "Installed executable is not a regular file: $Target"
}
[IO.File]::WriteAllText($InstallMarker, $InstallMarkerText, [Text.UTF8Encoding]::new($false))

New-Service -Name $ServiceName -BinaryPathName ('"' + $Target + '"') -DisplayName 'NVGuard GPU Guard' -StartupType Automatic -Description 'Guards NVIDIA GPU clock limits and disables Dynamic Boost, AutoFL and DRS Platform Boost.' | Out-Null
Invoke-Native 'sc.exe' @('failure', $ServiceName, 'reset=', '86400', 'actions=', 'restart/5000/restart/15000/restart/60000') 'sc failure'
Start-Service -Name $ServiceName -ErrorAction Stop
(Get-Service -Name $ServiceName).WaitForStatus('Running', [TimeSpan]::FromSeconds(8))
Get-Service -Name $ServiceName | Format-List Name, Status, StartType
