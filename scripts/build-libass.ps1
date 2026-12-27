# Build libass for OHOS, one architecture at a time.
#
# ## Why this needs the other three built first
#
# libass depends on FreeType (glyph rasterisation), HarfBuzz (shaping) and FriBidi (bidirectional
# text).  There is no pkg-config and no system installation for any of them here, so the three
# archives and their include directories are handed to CMake directly.
#
# ## What is deliberately not a dependency
#
# **fontconfig**, which is the interesting omission.  On a desktop libass finds fonts through it;
# on OHOS there is none, and the port supplies fonts through libass's own custom-provider API
# instead -- locating font files itself and handing over their bytes.  With `CONFIG_FONTCONFIG`
# undefined, `libass/ass_fontselect.c` compiles the generic provider path that this port uses.
#
# libunibreak and libpng are also absent, and both are refinements rather than requirements: the
# first is optional line breaking, the second only reads PNG images embedded in scripts.

[CmdletBinding()]
param(
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Arch = 'x86_64',

    [string]$SdkPath = '',
    [string]$Version = '0.17.5'
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$thirdParty = Join-Path $root 'native\third_party'
$sourceDir = Join-Path $thirdParty "libass-$Version"
$projectDir = Join-Path $thirdParty 'libass-build'

function Find-Sdk([string]$explicit) {
    if ($explicit) {
        $candidate = Join-Path $explicit 'native'
        if (Test-Path (Join-Path $candidate 'build\cmake\ohos.toolchain.cmake')) { return $candidate }
        throw "no OHOS native toolchain under $explicit"
    }
    $candidates = @(
        'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native',
        "$env:LOCALAPPDATA\Huawei\Sdk\openharmony\native",
        "$env:LOCALAPPDATA\Huawei\HarmonyOS-SDK\openharmony\native"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c 'build\cmake\ohos.toolchain.cmake')) { return $c }
    }
    throw 'Could not find the OHOS native SDK; pass -SdkPath explicitly.'
}

if (-not (Test-Path $sourceDir)) {
    $archive = Join-Path $thirdParty "libass-$Version.tar.xz"
    if (-not (Test-Path $archive)) {
        $url = "https://github.com/libass/libass/releases/download/$Version/libass-$Version.tar.xz"
        Write-Host "downloading $url"
        $previous = $ProgressPreference
        $ProgressPreference = 'SilentlyContinue'
        try { Invoke-WebRequest -Uri $url -OutFile $archive -UseBasicParsing -TimeoutSec 600 }
        finally { $ProgressPreference = $previous }
    }
    Write-Host 'extracting'
    & tar -xf $archive -C $thirdParty
    if (-not (Test-Path (Join-Path $sourceDir 'libass\ass_render.c'))) {
        throw "extraction did not produce $sourceDir"
    }
}

# ---------------------------------------------------------------------------
# The three dependencies, which must already be built for this architecture
# ---------------------------------------------------------------------------
$freetypeRoot = Join-Path $thirdParty 'freetype-VER-2-14-3'
$deps = @{
    freetype = @{ lib = Join-Path $thirdParty "build\freetype\$Arch\libfreetype.a";
                  inc = Join-Path $freetypeRoot 'include' }
    harfbuzz = @{ lib = Join-Path $thirdParty "build\harfbuzz\$Arch\libharfbuzz.a";
                  inc = Join-Path $thirdParty 'harfbuzz-14.5.1\src' }
    fribidi  = @{ lib = Join-Path $thirdParty "build\fribidi\$Arch\libfribidi.a";
                  inc = Join-Path $thirdParty 'fribidi-1.0.17\lib' }
}

foreach ($name in $deps.Keys) {
    if (-not (Test-Path $deps[$name].lib)) {
        throw @"
$name is not built for $Arch (looked for $($deps[$name].lib)).

libass needs all three.  Build them with:
  powershell -File scripts/build-freetype.ps1 -Arch $Arch
  powershell -File scripts/build-harfbuzz.ps1 -Arch $Arch
  powershell -File scripts/build-fribidi.ps1  -Arch $Arch
"@
    }
}

$sdk = Find-Sdk $SdkPath
$toolchain = Join-Path $sdk 'build\cmake\ohos.toolchain.cmake'
$cmake = Join-Path $sdk 'build-tools\cmake\bin\cmake.exe'
$ninja = Join-Path $sdk 'build-tools\cmake\bin\ninja.exe'
if (-not (Test-Path $cmake)) { $cmake = (Get-Command cmake).Source }
if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja).Source }

Write-Host "OHOS SDK    : $sdk"
Write-Host "architecture: $Arch"

$buildDir = Join-Path $thirdParty "build\libass\$Arch"
if (Test-Path $buildDir) { Remove-Item $buildDir -Recurse -Force }

$depLibraries = @($deps.freetype.lib, $deps.harfbuzz.lib, $deps.fribidi.lib) -join ';'
$depIncludes = @($deps.freetype.inc, $deps.harfbuzz.inc, $deps.fribidi.inc) -join ';'

& $cmake -S $projectDir -B $buildDir -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    "-DOHOS_ARCH=$Arch" `
    -DCMAKE_BUILD_TYPE=Release `
    "-DLIBASS_DEP_LIBRARIES=$depLibraries" `
    "-DLIBASS_DEP_INCLUDE_DIRS=$depIncludes"
if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }

& $cmake --build $buildDir --parallel
if ($LASTEXITCODE -ne 0) { throw 'cmake build failed' }

$library = Join-Path $buildDir 'libass.a'
if (-not (Test-Path $library)) {
    $found = Get-ChildItem $buildDir -Filter '*.a' -ErrorAction SilentlyContinue |
        ForEach-Object { $_.Name }
    throw "no library at $library; found: $($found -join ', ')"
}

Write-Host ''
Write-Host "library : $library"
Write-Host ("size    : {0:N0} bytes" -f (Get-Item $library).Length)
Write-Host "headers : $(Join-Path $sourceDir 'libass')"
