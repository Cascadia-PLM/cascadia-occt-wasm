# Builds the WebAssembly artifacts for Windows.
#
#   ./scripts/build-windows.ps1               # importer (default)
#   ./scripts/build-windows.ps1 -Converter    # STEP/IGES -> GLB converter
#   ./scripts/build-windows.ps1 -Converter -Jobs 16
#
# Installs Emscripten 3.1.69 into ./emsdk on first use, fetches OCCT at the pinned
# commit, builds, copies the artifacts into ./dist and refreshes dist/SHA256SUMS.
[CmdletBinding()]
param(
    [switch]$Converter,
    [int]$Jobs = [Environment]::ProcessorCount,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$Root = Resolve-Path (Join-Path $PSScriptRoot '..')
$Emsdk = Join-Path $Root 'emsdk'
$Occt = Join-Path $Root 'occt'
$BuildDir = Join-Path $Root ($(if ($Converter) { 'build\wasm-convert' } else { 'build\wasm' }))
$Variant = $(if ($Converter) { 'converter' } else { 'importer' })
$BaseName = $(if ($Converter) { 'occt-convert' } else { 'occt-import-js' })
$EmsdkVersion = '3.1.69'

function Get-Occt {
    if (-not (Test-Path (Join-Path $Occt 'src'))) {
        & (Join-Path $PSScriptRoot 'fetch-occt.ps1')
        if ($LASTEXITCODE -ne 0) { throw 'fetch-occt.ps1 failed' }
    }
}

function Get-Emsdk {
    if (-not (Test-Path (Join-Path $Emsdk 'upstream\emscripten\emcc.bat'))) {
        Write-Host "Installing Emscripten SDK $EmsdkVersion into $Emsdk ..."
        if (-not (Test-Path (Join-Path $Emsdk 'emsdk.bat'))) {
            & git clone --depth 1 https://github.com/emscripten-core/emsdk.git $Emsdk
            if ($LASTEXITCODE -ne 0) { throw 'emsdk clone failed' }
        }
        Push-Location $Emsdk
        try {
            & cmd /c "emsdk.bat install $EmsdkVersion" | Out-Host
            & cmd /c "emsdk.bat activate $EmsdkVersion" | Out-Host
            & cmd /c "emsdk.bat install mingw-7.1.0-64bit" | Out-Host
            & cmd /c "emsdk.bat activate mingw-7.1.0-64bit" | Out-Host
        } finally {
            Pop-Location
        }
    }
    return @{
        Emcmake = Join-Path $Emsdk 'upstream\emscripten\emcmake.bat'
        Make    = Join-Path $Emsdk 'mingw\7.1.0_64bit\bin\mingw32-make.exe'
        Config  = Join-Path $Emsdk '.emscripten'
        EmPath  = Join-Path $Emsdk 'upstream\emscripten'
        MingwPath = Join-Path $Emsdk 'mingw\7.1.0_64bit\bin'
    }
}

Get-Occt
$tool = Get-Emsdk
if (-not (Test-Path $tool.Make)) { throw "mingw32-make not found at $($tool.Make)" }

# Emscripten needs a writable TEMP and its own config; redirect TEMP inside the project.
$Tmp = Join-Path $Root 'build\tmp'
New-Item -ItemType Directory -Force -Path $Tmp | Out-Null
$env:TEMP = $Tmp
$env:TMP = $Tmp
$env:EM_CONFIG = $tool.Config
$env:PATH = "$($tool.EmPath);$($tool.MingwPath);$env:PATH"

if ($Clean -and (Test-Path $BuildDir)) { Remove-Item $BuildDir -Recurse -Force }

$cmakeArgs = @(
    '-B', "`"$BuildDir`"", '-G', '"Unix Makefiles"',
    '-DEMSCRIPTEN=1',
    "-DCMAKE_MAKE_PROGRAM=`"$($tool.Make)`"",
    '-DCMAKE_BUILD_TYPE=Release'
)
if ($Converter) { $cmakeArgs += '-DOCCT_BUILD_CONVERTER=ON' }

Write-Host "Configuring $Variant build ..."
& cmd /c "`"$($tool.Emcmake)`" cmake $($cmakeArgs -join ' ') ."
if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }

Write-Host "Compiling $Variant ($Jobs jobs) ..."
& $tool.Make -C $BuildDir "-j$Jobs"
if ($LASTEXITCODE -ne 0) { throw 'build failed' }

$outDir = Join-Path $BuildDir 'Release'
$dist = Join-Path $Root 'dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null
foreach ($ext in @('js', 'wasm')) {
    $from = Join-Path $outDir "$BaseName.$ext"
    if (-not (Test-Path $from)) { throw "missing build output $from" }
    Copy-Item $from (Join-Path $dist "$BaseName.$ext") -Force
    $hash = (Get-FileHash (Join-Path $dist "$BaseName.$ext") -Algorithm SHA256).Hash.ToLower()
    Write-Host ("dist/{0}.{1}  {2}  {3} bytes" -f $BaseName, $ext, $hash, (Get-Item $from).Length)
}

# refresh SHA256SUMS over dist/ (sorted, stable format)
$lines = Get-ChildItem $dist -File |
    Where-Object { $_.Name -ne 'SHA256SUMS' } |
    Sort-Object Name |
    ForEach-Object { '{0}  {1}' -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name }
Set-Content -Path (Join-Path $dist 'SHA256SUMS') -Value $lines -Encoding ascii
Write-Host "wrote dist/SHA256SUMS"
