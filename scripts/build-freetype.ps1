# Build FreeType for OHOS, one architecture at a time.
#
# ## Why FreeType is built rather than found
#
# OHOS ships no public FreeType: the sysroot has headers for `native_drawing` (which wraps Skia
# internally) but no `libfreetype.so` to link against, and the libraries under `/system/lib64`
# are not part of the NDK.  So the subtitle-preview stack has to bring its own text rasteriser,
# and that means cross-compiling it.
#
# ## Why this is a separate script
#
# The main build (`build-native.ps1`) has to be able to fail loudly when this has not been run:
# see the `FATAL_ERROR` in native/CMakeLists.txt.  Making FreeType part of that script would mean
# the main build could silently rebuild a dependency, which is how "it works on my machine"
# starts.
#
# ## What is deliberately switched off
#
# HarfBuzz, Brotli, bzip2, PNG and zlib are all optional for FreeType and all absent here.
# HarfBuzz in particular is *not* needed inside FreeType: libass does its own shaping via
# HarfBuzz and hands FreeType a single glyph index, so FreeType's own auto-shaping would be a
# second, unused mechanism.

[CmdletBinding()]
param(
    [ValidateSet('arm64-v8a', 'x86_64')]
    [string]$Arch = 'x86_64',

    [string]$SdkPath = '',

    # 2.14.3 is what Aegisub 3.5.0's own Meson wrap pins (subprojects/freetype2.wrap, tag
    # VER-2-14-3), so the port builds the same version the desktop does.
    [string]$Version = '2.14.3',
    [string]$WrapTag = 'VER-2-14-3'
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$thirdParty = Join-Path $root 'native\third_party'

# ---------------------------------------------------------------------------
# Locate the SDK and its tools
# ---------------------------------------------------------------------------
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

$sdk = Find-Sdk $SdkPath
$toolchain = Join-Path $sdk 'build\cmake\ohos.toolchain.cmake'
$cmake = Join-Path $sdk 'build-tools\cmake\bin\cmake.exe'
$ninja = Join-Path $sdk 'build-tools\cmake\bin\ninja.exe'
if (-not (Test-Path $cmake)) { $cmake = (Get-Command cmake).Source }
if (-not (Test-Path $ninja)) { $ninja = (Get-Command ninja).Source }

Write-Host "OHOS SDK   : $sdk"
Write-Host "architecture: $Arch"

# ---------------------------------------------------------------------------
# Fetch the source, once
# ---------------------------------------------------------------------------
$sourceDir = Join-Path $thirdParty "freetype-$WrapTag"
if (-not (Test-Path (Join-Path $sourceDir 'CMakeLists.txt'))) {
    $archive = Join-Path $thirdParty "freetype-$Version.tar.gz"
    if (-not (Test-Path $archive)) {
        $url = "https://github.com/freetype/freetype/archive/refs/tags/$WrapTag.tar.gz"
        Write-Host "downloading $url"
        $previous = $ProgressPreference
        $ProgressPreference = 'SilentlyContinue'
        try { Invoke-WebRequest -Uri $url -OutFile $archive -UseBasicParsing -TimeoutSec 300 }
        finally { $ProgressPreference = $previous }
    }
    New-Item -ItemType Directory -Force -Path $thirdParty | Out-Null
    Write-Host "extracting"
    & tar -xzf $archive -C $thirdParty
    if ($LASTEXITCODE -ne 0) { throw "tar failed on $archive" }
}

# ---------------------------------------------------------------------------
# Configure and build
# ---------------------------------------------------------------------------
$buildDir = Join-Path $thirdParty "build\freetype\$Arch"
Write-Host "configuring into $buildDir"

& $cmake -S $sourceDir -B $buildDir -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    "-DOHOS_ARCH=$Arch" `
    -DCMAKE_BUILD_TYPE=Release `
    -DBUILD_SHARED_LIBS=OFF `
    -DFT_DISABLE_HARFBUZZ=TRUE `
    -DFT_DISABLE_BROTLI=TRUE `
    -DFT_DISABLE_BZIP2=TRUE `
    -DFT_DISABLE_PNG=TRUE `
    -DFT_DISABLE_ZLIB=TRUE
if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }

Write-Host 'building'
& $cmake --build $buildDir --parallel
if ($LASTEXITCODE -ne 0) { throw 'cmake build failed' }

$library = Join-Path $buildDir 'libfreetype.a'
if (-not (Test-Path $library)) { throw "no library at $library" }

# The header the rest of the build includes lives beside the source, so there is nothing to
# install; reporting the paths is what makes a failure traceable to the right tree.
Write-Host ''
Write-Host "library : $library"
Write-Host ("size    : {0:N0} bytes" -f (Get-Item $library).Length)
Write-Host "headers : $(Join-Path $sourceDir 'include')"
