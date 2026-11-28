# Windows installation script for bro runtime and desktop environment
[CmdletBinding()]
param (
    [string]$InstallDir = "$Env:ProgramFiles\bro",
    [string]$BuildDir = "",
    [switch]$Uninstall
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrEmpty($BuildDir)) {
    if (Test-Path "..\build\bro.exe") {
        $BuildDir = "..\build"
    } else {
        $BuildDir = "..\build\Release"
    }
}

if ($Uninstall) {
    Write-Host ">>> Uninstalling bro from $InstallDir..."
    if (Test-Path $InstallDir) {
        Remove-Item -Recurse -Force $InstallDir
    }
    Write-Host ">>> bro uninstallation complete."
    exit 0
}

Write-Host ">>> Installing bro desktop to $InstallDir..."

if (-not (Test-Path $InstallDir)) {
    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
}

$SystemDir = Join-Path $InstallDir "system"
$AppsDir = Join-Path $InstallDir "apps"

if (-not (Test-Path $SystemDir)) {
    New-Item -ItemType Directory -Path $SystemDir -Force | Out-Null
}
if (-not (Test-Path $AppsDir)) {
    New-Item -ItemType Directory -Path $AppsDir -Force | Out-Null
}

# Copy binaries and runtime DLLs from top-level build/output directory only
$WantedBins = @("bro.exe", "bro-headless.exe", "bro-server.exe", "bro-app-stub.exe", "bro-ctl.exe", "bromux.exe")
foreach ($exe in $WantedBins) {
    $src = Join-Path $BuildDir $exe
    if (Test-Path $src) {
        Copy-Item $src -Destination $InstallDir -Force
        Write-Host "  Installed $exe"
    }
}
Get-ChildItem -Path $BuildDir -Filter "*.dll" -File | ForEach-Object {
    Copy-Item $_.FullName -Destination $InstallDir -Force
    Write-Host "  Installed $($_.Name)"
}

# Copy system UI panels and resources
$RepoRoot = Resolve-Path "$PSScriptRoot\..\.."
$SystemSrc = Join-Path $RepoRoot "system"
if (Test-Path $SystemSrc) {
    Copy-Item -Path "$SystemSrc\*" -Destination $SystemDir -Recurse -Force
    Write-Host "  Installed system UI resources to $SystemDir"
}

Write-Host ""
Write-Host ">>> bro desktop installation successfully finished."
Write-Host "    Trusted shell applications directory: $AppsDir"
