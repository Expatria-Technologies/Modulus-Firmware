# Shared ESP-IDF / Zig environment setup for the Modulus build scripts.
# Dot-source this file, then call Enter-ModulusIdf (and Resolve-ModulusZig).
#
# Enter-ModulusIdf finds the pinned ESP-IDF release (6.0.1) without any
# hand-set environment variables. It understands:
#   - the ESP-IDF Installation Manager (EIM) layout, read from eim_idf.json
#     (IDF in e.g. D:\esp\v6.0.1\esp-idf, tools in D:\Espressif\tools,
#     venv in <tools>\python\v6.0.1\venv);
#   - the classic installer layout (C:\Espressif\frameworks\esp-idf-v6.0.1,
#     tools and python_env under C:\Espressif or ~\.espressif).
# A shell whose IDF_PATH points at another release (say 6.1.1) is fine: the
# scripts switch to 6.0.1 for this build instead of using the wrong IDF.

function Get-IdfVersionFromPath {
    param([string]$IdfPath)
    $cmake = Join-Path $IdfPath "tools\cmake\version.cmake"
    if (-not (Test-Path -LiteralPath $cmake)) { return $null }
    $text = Get-Content -LiteralPath $cmake -Raw
    $parts = foreach ($k in "MAJOR", "MINOR", "PATCH") {
        if ($text -match "IDF_VERSION_$k\s+(\d+)") { $Matches[1] } else { return $null }
    }
    return ($parts -join ".")
}

function Get-NormPath {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return "" }
    return ([IO.Path]::GetFullPath(($Path -replace '/', '\'))).TrimEnd('\', '/')
}

function Test-IdfTree {
    param([string]$IdfPath)
    return (-not [string]::IsNullOrWhiteSpace($IdfPath)) -and
        (Test-Path -LiteralPath (Join-Path $IdfPath "export.ps1")) -and
        (Test-Path -LiteralPath (Join-Path $IdfPath "tools\idf.py"))
}

function Get-DriveRoots {
    Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue |
        Where-Object { $_.Root -match '^[A-Za-z]:\\$' } |
        ForEach-Object { $_.Root }
}

function Get-EimJsonCandidates {
    $c = @()
    if ($env:MODULUS_EIM_JSON) { $c += $env:MODULUS_EIM_JSON }
    if ($env:IDF_TOOLS_PATH) { $c += (Join-Path $env:IDF_TOOLS_PATH "eim_idf.json") }
    foreach ($root in Get-DriveRoots) {
        $c += (Join-Path $root "Espressif\tools\eim_idf.json")
        $c += (Join-Path $root "Espressif\eim_idf.json")
    }
    if ($env:USERPROFILE) {
        $c += (Join-Path $env:USERPROFILE ".espressif\tools\eim_idf.json")
        $c += (Join-Path $env:USERPROFILE ".espressif\eim_idf.json")
    }
    $c | Select-Object -Unique | Where-Object { Test-Path -LiteralPath $_ }
}

# Venv directory from a ...\venv\Scripts\python.exe path.
function Get-VenvFromPython {
    param([string]$PythonExe)
    if ([string]::IsNullOrWhiteSpace($PythonExe)) { return $null }
    $p = $PythonExe -replace '/', '\'
    if ($p -match '^(.*)\\Scripts\\python(\.exe)?$') { return $Matches[1] }
    return $null
}

function Find-EimIdf {
    param([string]$Version)
    foreach ($json in Get-EimJsonCandidates) {
        try {
            $data = Get-Content -LiteralPath $json -Raw | ConvertFrom-Json
        } catch {
            Write-Warning "Could not read $json : $_"
            continue
        }
        foreach ($e in @($data.idfInstalled)) {
            if (-not $e) { continue }
            $idf = ($e.path -replace '/', '\')
            if (-not (Test-IdfTree $idf)) { continue }
            if ((Get-IdfVersionFromPath $idf) -ne $Version) { continue }
            return [pscustomobject]@{
                IdfPath   = $idf
                ToolsPath = ($e.idfToolsPath -replace '/', '\')
                PythonEnv = (Get-VenvFromPython $e.python)
                Source    = $json
            }
        }
    }
    return $null
}

function Find-ClassicIdf {
    param([string]$Version)
    $c = @()
    foreach ($root in Get-DriveRoots) {
        $c += (Join-Path $root "esp\v$Version\esp-idf")
        $c += (Join-Path $root "Espressif\v$Version\esp-idf")
        $c += (Join-Path $root "Espressif\frameworks\esp-idf-v$Version")
        $c += (Join-Path $root "esp\esp-idf-v$Version")
    }
    if ($env:USERPROFILE) {
        $c += (Join-Path $env:USERPROFILE "esp\esp-idf-v$Version")
        $c += (Join-Path $env:USERPROFILE "esp\v$Version\esp-idf")
        $c += (Join-Path $env:USERPROFILE ".espressif\v$Version\esp-idf")
    }
    foreach ($idf in ($c | Select-Object -Unique)) {
        if ((Test-IdfTree $idf) -and (Get-IdfVersionFromPath $idf) -eq $Version) {
            return [pscustomobject]@{ IdfPath = $idf; ToolsPath = $null; PythonEnv = $null; Source = "directory scan" }
        }
    }
    return $null
}

# Pick a tools directory (IDF_TOOLS_PATH) that actually holds installed tools.
# EIM keeps them directly under it (<tools>\esp-rom-elfs); the classic
# installer keeps them under <IDF_TOOLS_PATH>\tools\esp-rom-elfs.
function Find-IdfToolsPath {
    param([string]$IdfPath, [string]$Version)
    $c = @()
    if ($env:IDF_TOOLS_PATH) { $c += $env:IDF_TOOLS_PATH }
    $drive = [IO.Path]::GetPathRoot($IdfPath)
    if ($drive) {
        $c += (Join-Path $drive "Espressif\tools")
        $c += (Join-Path $drive "Espressif")
    }
    $c += (Join-Path (Split-Path -Parent (Split-Path -Parent $IdfPath)) "tools")
    foreach ($root in Get-DriveRoots) {
        $c += (Join-Path $root "Espressif\tools")
        $c += (Join-Path $root "Espressif")
    }
    if ($env:USERPROFILE) {
        $c += (Join-Path $env:USERPROFILE ".espressif\tools")
        $c += (Join-Path $env:USERPROFILE ".espressif")
    }
    $withTools = @($c | Select-Object -Unique | Where-Object {
        (Test-Path -LiteralPath (Join-Path $_ "esp-rom-elfs")) -or
        (Test-Path -LiteralPath (Join-Path $_ "tools\esp-rom-elfs"))
    })
    # Prefer the folder that also holds a venv for this IDF release, so a
    # classic install.ps1 tree (~\.espressif) wins over EIM's shared tools.
    if ($Version) {
        foreach ($t in $withTools) {
            if (Find-IdfPythonEnv -ToolsPath $t -Version $Version) { return $t }
        }
    }
    if ($withTools.Count -gt 0) { return $withTools[0] }
    return $null
}

# Python venv built for this IDF release under a tools directory.
function Find-IdfPythonEnv {
    param([string]$ToolsPath, [string]$Version)
    if (-not $ToolsPath) { return $null }
    $mm = ($Version -split '\.')[0..1] -join '.'
    $c = @(
        (Join-Path $ToolsPath "python\v$Version\venv"),
        (Join-Path $ToolsPath "python_env\v$Version\venv")
    )
    foreach ($dir in @("python_env", "tools\python_env")) {
        $base = Join-Path $ToolsPath $dir
        if (Test-Path -LiteralPath $base) {
            $c += Get-ChildItem -LiteralPath $base -Directory -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match "^idf$([regex]::Escape($mm))_py3\.(9|10|11|12|13|14)_env$" } |
                Sort-Object LastWriteTime -Descending |
                ForEach-Object { $_.FullName }
        }
    }
    foreach ($v in $c) {
        if (Test-Path -LiteralPath (Join-Path $v "Scripts\python.exe")) { return $v }
    }
    return $null
}

function Write-IdfInstallHelp {
    param([string]$Version)
    Write-Host ""
    Write-Host "ESP-IDF $Version is not installed (the Tab5 build is pinned to it)." -ForegroundColor Yellow
    Write-Host "Install it next to your other IDF with the ESP-IDF Installation Manager:"
    Write-Host "  EIM: 'Install new version' -> v$Version, or CLI: eim install -i v$Version"
    Write-Host "If EIM does not offer v$Version, install it with ESP-IDF's own installer:"
    Write-Host "  git clone -b v$Version --recursive --depth 1 --shallow-submodules https://github.com/espressif/esp-idf.git D:\esp\v$Version\esp-idf"
    Write-Host "  `$env:IDF_TOOLS_PATH = `"`$env:USERPROFILE\.espressif`"; D:\esp\v$Version\esp-idf\install.ps1 esp32p4,esp32c6,esp32s3"
    Write-Host "Or pass the IDF folder explicitly: -IdfPath D:\esp\v$Version\esp-idf"
    Write-Host ""
}

# Locate the pinned IDF, point IDF_PATH / IDF_TOOLS_PATH / IDF_PYTHON_ENV_PATH
# at it and run its export.ps1. Leaves idf.py usable in the caller.
function Enter-ModulusIdf {
    param(
        [string]$IdfPath = "",
        [string]$Version = "6.0.1"
    )
    $env:PYTHONUTF8 = "1"
    $env:PYTHONIOENCODING = "utf-8"

    $found = $null
    if ($IdfPath) {
        if (-not (Test-IdfTree $IdfPath)) { throw "Not an ESP-IDF folder (no export.ps1 / tools\idf.py): $IdfPath" }
        $v = Get-IdfVersionFromPath $IdfPath
        if ($v -ne $Version) {
            Write-Warning "-IdfPath is ESP-IDF $v, but this firmware is pinned to $Version. Continuing as asked; expect build errors."
        }
        $found = Find-EimIdf -Version $v
        if (-not $found -or (Get-NormPath $found.IdfPath) -ne (Get-NormPath $IdfPath)) {
            $found = [pscustomobject]@{ IdfPath = $IdfPath; ToolsPath = $null; PythonEnv = $null; Source = "-IdfPath" }
        }
        $Version = $v
    } else {
        if ($env:IDF_PATH -and (Test-IdfTree $env:IDF_PATH)) {
            $cur = Get-IdfVersionFromPath $env:IDF_PATH
            if ($cur -eq $Version) {
                $found = Find-EimIdf -Version $Version
                if (-not $found -or (Get-NormPath $found.IdfPath) -ne (Get-NormPath $env:IDF_PATH)) {
                    $found = [pscustomobject]@{ IdfPath = $env:IDF_PATH; ToolsPath = $null; PythonEnv = $null; Source = "IDF_PATH" }
                }
            } else {
                Write-Host "==> Shell IDF_PATH is ESP-IDF $cur; looking for $Version instead"
            }
        }
        if (-not $found) { $found = Find-EimIdf -Version $Version }
        if (-not $found) { $found = Find-ClassicIdf -Version $Version }
        if (-not $found) {
            Write-IdfInstallHelp -Version $Version
            throw "ESP-IDF $Version not found"
        }
    }

    $tools = $found.ToolsPath
    if (-not $tools -or -not (Test-Path -LiteralPath $tools)) { $tools = Find-IdfToolsPath -IdfPath $found.IdfPath -Version $Version }
    $venv = $found.PythonEnv
    if (-not $venv -or -not (Test-Path -LiteralPath (Join-Path $venv "Scripts\python.exe"))) {
        $venv = Find-IdfPythonEnv -ToolsPath $tools -Version $Version
    }

    $env:IDF_PATH = $found.IdfPath
    if ($tools) { $env:IDF_TOOLS_PATH = $tools } else {
        Write-Warning "No ESP-IDF tools folder found (looked for esp-rom-elfs); export.ps1 will use its default."
        Remove-Item Env:IDF_TOOLS_PATH -ErrorAction SilentlyContinue
    }
    if ($venv) {
        # Always override: a shell set up for another IDF has its venv here.
        $env:IDF_PYTHON_ENV_PATH = $venv
        # export.ps1 runs activate.py with whatever `python` is first on PATH.
        $env:PATH = (Join-Path $venv "Scripts") + [IO.Path]::PathSeparator + $env:PATH
    } else {
        Write-Warning "No Python venv for ESP-IDF $Version found under $tools; export.ps1 will pick one."
        Remove-Item Env:IDF_PYTHON_ENV_PATH -ErrorAction SilentlyContinue
    }

    Write-Host "==> ESP-IDF $Version ($($found.Source))"
    Write-Host "    IDF_PATH=$env:IDF_PATH"
    Write-Host "    IDF_TOOLS_PATH=$env:IDF_TOOLS_PATH"
    Write-Host "    IDF_PYTHON_ENV_PATH=$env:IDF_PYTHON_ENV_PATH"

    $export = Join-Path $env:IDF_PATH "export.ps1"
    . $export | Out-Null
    if ([string]::IsNullOrWhiteSpace($env:IDF_PATH)) { throw "ESP-IDF export.ps1 failed for $($found.IdfPath)" }
    # export.ps1 defines idf.py as a script-scoped function; make it global so
    # the calling build script (and nested scripts) can use it.
    $global:ModulusIdfPython = Join-Path $env:IDF_PATH "tools\idf.py"
    function global:idf.py { & python $global:ModulusIdfPython @args }
}

# Back-compat for older callers.
function Set-IdfPythonEnv {
    $env:PYTHONUTF8 = "1"
    $env:PYTHONIOENCODING = "utf-8"
}

# Find zig (PATH, or %USERPROFILE%\.local\zig\<ver>), put it on PATH for
# CMake's find_program(zig), and set ZIG_EXE / ZIG_LIB_DIR. Returns the exe.
function Resolve-ModulusZig {
    $exe = $null
    if ($env:ZIG_EXE -and (Test-Path -LiteralPath $env:ZIG_EXE)) { $exe = $env:ZIG_EXE }
    if (-not $exe) {
        $cmd = Get-Command zig -ErrorAction SilentlyContinue
        if ($cmd) { $exe = $cmd.Source }
    }
    if (-not $exe -and $env:USERPROFILE) {
        $pin = "0.16.0"
        $pinFile = Join-Path (Split-Path -Parent $PSScriptRoot) ".github\zig-version"
        if (Test-Path -LiteralPath $pinFile) { $pin = (Get-Content -LiteralPath $pinFile -Raw).Trim() }
        $c = @(Join-Path $env:USERPROFILE ".local\zig\$pin\zig.exe")
        $c += Get-ChildItem -Path (Join-Path $env:USERPROFILE ".local\zig") -Filter zig.exe -Recurse -Depth 2 -ErrorAction SilentlyContinue |
            ForEach-Object { $_.FullName }
        $exe = $c | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    }
    if (-not $exe) { throw "zig not found - install Zig 0.16 on PATH or under ~\.local\zig\0.16.0" }

    $dir = Split-Path -Parent $exe
    $sep = [IO.Path]::PathSeparator
    if (-not (($env:PATH -split [regex]::Escape($sep)) -contains $dir)) {
        $env:PATH = $dir + $sep + $env:PATH
    }
    $env:ZIG_EXE = $exe
    $zigEnvText = & $exe env 2>&1 | Out-String
    if ($zigEnvText -match 'lib_dir = "(.+)"') { $env:ZIG_LIB_DIR = $Matches[1] }
    elseif ($zigEnvText -match '"lib_dir"\s*:\s*"(.+?)"') { $env:ZIG_LIB_DIR = ($Matches[1] -replace '\\\\', '\') }
    return $exe
}
