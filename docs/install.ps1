# Install or update the latest nightly build of bro for Windows (x64).
#
# Usage:
#   irm https://wlejon.github.io/bro/install.ps1 | iex
#
# Environment overrides:
#   $env:BRO_INSTALL_DIR  target directory (default: $env:LOCALAPPDATA\Programs\bro)

$ErrorActionPreference = 'Stop'

if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'X64') {
    Write-Error "bro Windows nightly builds target x64."
    exit 1
}

$Asset = "bro-win-x64.zip"
$Url = "https://github.com/wlejon/bro/releases/latest/download/$Asset"
$InstallDir = if ($env:BRO_INSTALL_DIR) { $env:BRO_INSTALL_DIR } else { Join-Path $env:LOCALAPPDATA "Programs\bro" }

$TmpDir = Join-Path ([System.IO.Path]::GetTempPath()) ("bro-install-" + [System.Guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Path $TmpDir -Force | Out-Null

try {
    $ZipPath = Join-Path $TmpDir $Asset
    Write-Host "Downloading $Url ..."
    Invoke-WebRequest -Uri $Url -OutFile $ZipPath -UseBasicParsing

    $ExtractDir = Join-Path $TmpDir "extract"
    Write-Host "Extracting..."
    Expand-Archive -Path $ZipPath -DestinationPath $ExtractDir -Force

    $TopDir = Get-ChildItem -Path $ExtractDir -Directory | Select-Object -First 1
    if (-not $TopDir) {
        throw "Unexpected archive layout in $Asset."
    }

    $Parent = Split-Path -Parent $InstallDir
    if ($Parent -and -not (Test-Path $Parent)) {
        New-Item -ItemType Directory -Path $Parent -Force | Out-Null
    }
    if (Test-Path $InstallDir) {
        Remove-Item -Path $InstallDir -Recurse -Force
    }
    Move-Item -Path $TopDir.FullName -Destination $InstallDir

    # Add install dir to the user's PATH if not already present.
    $UserPath = [Environment]::GetEnvironmentVariable("Path", "User")
    $Parts = if ($UserPath) { $UserPath -split ';' | Where-Object { $_ -ne '' } } else { @() }
    $NormTarget = $InstallDir.TrimEnd('\').ToLowerInvariant()
    $HasPath = $false
    foreach ($p in $Parts) {
        if ($p.TrimEnd('\').ToLowerInvariant() -eq $NormTarget) { $HasPath = $true; break }
    }
    if (-not $HasPath) {
        $NewUserPath = (($Parts + $InstallDir) -join ';')
        [Environment]::SetEnvironmentVariable("Path", $NewUserPath, "User")
        Write-Host "Added $InstallDir to your user PATH."
    }
    if (($env:Path -split ';') -notcontains $InstallDir) {
        $env:Path = "$InstallDir;$env:Path"
    }

    Write-Host ""
    Write-Host "Installed bro to: $InstallDir"
    Write-Host ""
    Write-Host "Try it now:"
    Write-Host "  bro                                   # open the project manager"
    if (Test-Path (Join-Path $InstallDir "workshop")) {
        Write-Host "  bro `"$InstallDir\workshop`"          # browse 90+ games, tools & demos"
    }
    Write-Host "  bro --init hello; bro hello           # create and run your first app"
    Write-Host "  bro --list-templates                  # see all starter templates"
    Write-Host ""
    Write-Host "Offline API docs & agent guide: $InstallDir\docs\  ($InstallDir\AGENTS.md)"
}
finally {
    if (Test-Path $TmpDir) {
        Remove-Item -Path $TmpDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
