param(
    [string]$GameRoot = '',
    [string]$DllPath = ''
)

$ErrorActionPreference = 'Stop'

function Test-Admin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-GameRoot {
    param([string]$ExplicitRoot)
    if ($ExplicitRoot) {
        return (Resolve-Path -LiteralPath $ExplicitRoot).Path
    }

    $candidates = New-Object System.Collections.Generic.List[string]
    $candidates.Add((Join-Path $env:ProgramFiles 'SilverPalaceLauncherCN\Silver Palace'))

    $uninstallRoots = @(
        'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*'
    )
    $apps = Get-ItemProperty $uninstallRoots -ErrorAction SilentlyContinue |
        Where-Object { $_.DisplayName -match 'Silver Palace|白银之城' -and $_.InstallLocation }
    foreach ($app in $apps) {
        $candidates.Add((Join-Path $app.InstallLocation 'Silver Palace'))
    }

    foreach ($candidate in $candidates) {
        if (-not (Test-Path -LiteralPath $candidate)) { continue }
        $exe = Join-Path $candidate 'SilverPalace\Binaries\Win64\SilverPalaceClient-Win64-Shipping.exe'
        if (Test-Path -LiteralPath $exe) { return (Resolve-Path -LiteralPath $candidate).Path }
    }
    throw 'Silver Palace installation was not found. Pass -GameRoot "C:\path\to\Silver Palace".'
}

try {
    if (-not (Test-Admin)) { throw 'Please run this script from an elevated PowerShell (Run as Administrator).' }
    if (Get-Process -Name 'SilverPalaceClient-Win64-Shipping','SilverPalaceClient' -ErrorAction SilentlyContinue) {
        throw 'Close Silver Palace before installing or updating the proxy.'
    }

    $repoRoot = Split-Path -Parent $PSScriptRoot
    if (-not $DllPath) {
        $DllPath = Join-Path $repoRoot 'dist\dsound.dll'
    }
    if (-not (Test-Path -LiteralPath $DllPath)) {
        throw "Proxy DLL not found: $DllPath. Download dsound.dll from a GitHub Release and pass -DllPath, or run build.bat first."
    }
    $builtDll = (Resolve-Path -LiteralPath $DllPath).Path

    $root = Find-GameRoot $GameRoot
    $win64 = Join-Path $root 'SilverPalace\Binaries\Win64'
    $configDir = Join-Path $root 'SilverPalace\Saved\Config\WindowsClient'
    $engineIni = Join-Path $configDir 'Engine.ini'
    if (-not (Test-Path -LiteralPath $win64)) { throw "Game Win64 folder not found: $win64" }
    if (-not (Test-Path -LiteralPath $engineIni)) { throw "Engine.ini not found: $engineIni" }

    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $backupDir = Join-Path $env:LOCALAPPDATA "SilverPalaceDualSense\backup-$stamp"
    New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
    foreach ($name in @('dsound.dll', 'dsound_orig.dll')) {
        $source = Join-Path $win64 $name
        if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination (Join-Path $backupDir $name) -Force }
    }
    Copy-Item -LiteralPath $engineIni -Destination (Join-Path $backupDir 'Engine.ini') -Force

    Copy-Item -LiteralPath $builtDll -Destination (Join-Path $win64 'dsound.dll') -Force
    Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\dsound.dll') -Destination (Join-Path $win64 'dsound_orig.dll') -Force

    $text = [IO.File]::ReadAllText($engineIni)
    if ($text -notmatch '(?im)^\s*SP\.KeyIcon\.ForceDeviceSet\s*=\s*2\s*$') {
        $addition = "[ConsoleVariables]`r`nSP.KeyIcon.ForceDeviceSet=2`r`n"
        if ($text.Length -gt 0 -and -not $text.EndsWith("`n")) { $addition = "`r`n" + $addition }
        [IO.File]::AppendAllText($engineIni, $addition, (New-Object Text.UTF8Encoding($false)))
    }

    Write-Output "Installed proxy from: $builtDll"
    Write-Output "Installed proxy into: $win64"
    Write-Output "Backup: $backupDir"
    Write-Output 'Launch Silver Palace from its official shortcut. Log: %TEMP%\SilverPalaceDualSense.log'
    exit 0
}
catch {
    Write-Output "ERROR: $($_.Exception.Message)"
    exit 1
}
