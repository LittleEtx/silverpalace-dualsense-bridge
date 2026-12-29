param(
    [string]$GameRoot = ''
)

$ErrorActionPreference = 'Stop'

function Test-Admin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-GameRoot {
    param([string]$ExplicitRoot)
    if ($ExplicitRoot) { return (Resolve-Path -LiteralPath $ExplicitRoot).Path }
    $default = Join-Path $env:ProgramFiles 'SilverPalaceLauncherCN\Silver Palace'
    if (Test-Path -LiteralPath (Join-Path $default 'SilverPalace\Binaries\Win64')) { return $default }
    throw 'Game installation not found. Pass -GameRoot "C:\path\to\Silver Palace".'
}

try {
    if (-not (Test-Admin)) { throw 'Please run this script from an elevated PowerShell (Run as Administrator).' }
    if (Get-Process -Name 'SilverPalaceClient-Win64-Shipping','SilverPalaceClient' -ErrorAction SilentlyContinue) {
        throw 'Close Silver Palace before uninstalling the proxy.'
    }

    $root = Find-GameRoot $GameRoot
    $win64 = Join-Path $root 'SilverPalace\Binaries\Win64'
    foreach ($name in @('dsound.dll', 'dsound_orig.dll')) {
        $target = Join-Path $win64 $name
        if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Force }
    }

    $engineIni = Join-Path $root 'SilverPalace\Saved\Config\WindowsClient\Engine.ini'
    if (Test-Path -LiteralPath $engineIni) {
        $text = [IO.File]::ReadAllText($engineIni)
        $text = [regex]::Replace($text, '(?im)^\s*SP\.KeyIcon\.ForceDeviceSet\s*=\s*2\s*\r?\n?', '')
        [IO.File]::WriteAllText($engineIni, $text, (New-Object Text.UTF8Encoding($false)))
    }

    $logPath = Join-Path $env:TEMP 'SilverPalaceDualSense.log'
    if (Test-Path -LiteralPath $logPath) { Remove-Item -LiteralPath $logPath -Force }
    Write-Output 'Removed the proxy files and PS5-icon override. Engine.ini was left in place.'
    exit 0
}
catch {
    Write-Output "ERROR: $($_.Exception.Message)"
    exit 1
}
