# Build Modulus Tab5 ESP32-C6 ESP-Hosted slave (separate from P4 host image)
param(
    [switch]$Flash,
    [string]$Port = "COM6",
    [switch]$Monitor,
    [string]$IdfPath = ""
)

$ErrorActionPreference = "Stop"
# Keep ESP-IDF component resolution offline and reproducible for this process.
$env:IDF_COMPONENT_CHECK_NEW_VERSION = "0"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$C6Dir = Join-Path $RepoRoot "firmware\tab5-c6"

function Ensure-IdfEnv {
    param([string]$PathOverride)
    # Finds ESP-IDF 6.0.1 (EIM or classic layout) and runs its export.ps1.
    . "$PSScriptRoot\_idf_env.ps1"
    Enter-ModulusIdf -IdfPath $PathOverride
}

if (-not (Test-Path $C6Dir)) {
    Write-Error "Missing $C6Dir - copy from Modulus Firmware C6/slave reference first"
}

Ensure-IdfEnv -PathOverride $IdfPath
Push-Location $C6Dir
try {
    Write-Host "==> idf.py set-target esp32c6"
    idf.py set-target esp32c6
    Write-Host "==> idf.py build"
    idf.py build
    if ($Flash) {
        Write-Host "==> idf.py -p $Port flash"
        idf.py -p $Port flash
    }
    if ($Monitor) {
        Write-Host "==> idf.py -p $Port monitor"
        idf.py -p $Port monitor
    }
}
finally {
    Pop-Location
}
